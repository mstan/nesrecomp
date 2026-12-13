"""Small owner-operated NES review selector using the runtime's TCP controls.

The manifest owns scenarios, isolated profiles and current-build states. This
tool records individual observations; it never decides that a case passed.
The first game launch always belongs to the owner's Play button.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import tkinter as tk
from tkinter import ttk, messagebox


def stamp():
    return datetime.now(timezone.utc).isoformat(timespec='seconds')


def write_json(path, value):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(value, indent=2), encoding='utf-8')
    temporary.replace(path)


class Review:
    def __init__(self, manifest):
        self.path = manifest
        self.root = manifest.parent
        self.data = json.loads(manifest.read_text(encoding='utf-8'))
        self.notes_path = self.root / 'observations.json'
        self.notes = json.loads(self.notes_path.read_text()) if self.notes_path.exists() else {'cases': {}}
        exe = Path(self.data['exe'])
        if hashlib.sha256(exe.read_bytes()).hexdigest() != self.data['binary_sha256']:
            raise RuntimeError('This review belongs to a different build. Refresh its manifest before launching.')
        self.process = self.connection = self.reader = self.log = None
        self.running_group = None
        self.case = self.data['cases'][0]
        self.request_id = 0
        self.paused = True
        self.pending = False
        self.prepared_id = None
        self.window = tk.Tk()
        self.window.title(self.data.get('title', 'Game review'))
        self.window.geometry('930x650')
        self.window.protocol('WM_DELETE_WINDOW', self.close)
        body = ttk.Frame(self.window, padding=12)
        body.pack(fill='both', expand=True)
        self.listing = tk.Listbox(body, height=10, exportselection=False)
        self.listing.pack(fill='x')
        for case in self.data['cases']:
            prior = self.notes['cases'].get(case['id'], {}).get('result', 'Pending')
            self.listing.insert('end', f"{case['title']}  —  {prior}")
        self.listing.selection_set(0)
        self.listing.bind('<<ListboxSelect>>', lambda event: self.select())
        self.instructions = tk.StringVar()
        ttk.Label(body, textvariable=self.instructions, wraplength=895, justify='left').pack(fill='x', pady=10)
        controls = ttk.Frame(body)
        controls.pack(fill='x')
        for name, callback in [('Play', self.play), ('Pause', self.pause), ('Restart', self.restart)]:
            ttk.Button(controls, text=name, command=lambda cb=callback: self.safe(cb)).pack(side='left', padx=3)
        self.status = tk.StringVar(value='Select a scenario. Play opens its launcher; choose your controls and press Play there.')
        ttk.Label(body, textvariable=self.status, wraplength=895).pack(fill='x', pady=8)
        ttk.Label(body, text='Notes for this individual scenario:').pack(anchor='w')
        self.text = tk.Text(body, height=6, wrap='word')
        self.text.pack(fill='both', expand=True)
        results = ttk.Frame(body)
        results.pack(fill='x', pady=(8, 0))
        for result in ('Pass', 'Bug found', 'Deferred'):
            ttk.Button(results, text=result, command=lambda r=result: self.safe(lambda: self.record(r))).pack(side='left', padx=3)
        self.show_case()

    def safe(self, callback):
        try:
            callback()
        except Exception as error:
            self.status.set(str(error))

    def save_draft(self):
        item = self.notes['cases'].setdefault(self.case['id'], {'observations': []})
        item['draft'] = self.text.get('1.0', 'end').strip()
        self.notes['binary_sha256'] = self.data['binary_sha256']
        write_json(self.notes_path, self.notes)

    def show_case(self):
        self.instructions.set(self.case['steps'] + '\n\nExpected: ' + self.case['expected'])
        self.text.delete('1.0', 'end')
        self.text.insert('1.0', self.notes['cases'].get(self.case['id'], {}).get('draft', ''))

    def select(self):
        if self.pending:
            index = self.data['cases'].index(self.case)
            self.listing.selection_clear(0, 'end')
            self.listing.selection_set(index)
            return
        if not self.listing.curselection():
            return
        self.save_draft()
        if self.connection:
            self.safe(self.pause)
        self.case = self.data['cases'][self.listing.curselection()[0]]
        self.show_case()
        self.status.set('Selected. Press Restart to prepare this scenario, then Play to try it.')

    def command(self, command, **fields):
        if not self.connection:
            raise RuntimeError('Finish the launcher and press its Play button first.')
        self.request_id += 1
        fields.update(cmd=command, id=self.request_id)
        self.connection.sendall((json.dumps(fields) + '\n').encode())
        reply = json.loads(self.reader.readline())
        if not reply.get('ok'):
            raise RuntimeError(reply.get('error', str(reply)))
        return reply

    def launch(self):
        self.save_draft()
        group = self.case.get('group', 'default')
        if self.process and self.process.poll() is None:
            if self.running_group == group and self.connection:
                self.prepare()
                return
            self.command('quit')
            self.status.set('Closing the previous test game. Press Play again after it closes.')
            return
        self.connection = self.reader = None
        if self.log:
            self.log.close()
        profile = self.data['profiles'][group]
        argv = [self.data['exe']]
        if not profile.get('omit_rom', False):
            argv.append(self.data['rom'])
        argv += ['--paused', '--tcp']
        with socket.socket() as reserve:
            reserve.bind(('127.0.0.1', 0))
            self.port = reserve.getsockname()[1]
        argv += [str(self.port), '--config', profile['config'], '--mods-root', profile['mods']]
        argv += profile.get('arguments', [])
        env = os.environ.copy()
        for key in ('LNG_SCRIPT', 'LNG_TEST_HIDDEN', 'NESRECOMP_NO_LAUNCHER', 'SDL_AUDIODRIVER', 'SDL_VIDEODRIVER'):
            env.pop(key, None)
        env.update(self.data.get('environment', {}))
        self.log = (self.root / 'review.log').open('a', encoding='utf-8')
        self.process = subprocess.Popen(argv, cwd=profile['cwd'], env=env, stdout=self.log,
            stderr=subprocess.STDOUT, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        self.running_group = group
        self.pending = True
        write_json(self.root / 'session.json', {'pid': self.process.pid, 'port': self.port, 'group': group, 'started': stamp()})
        self.status.set('Choose your controls in the launcher and press Play. The scenario will open paused, with normal audio.')
        self.window.after(300, self.connect)

    def connect(self):
        if not self.pending:
            return
        if self.process.poll() is not None:
            self.pending = False
            self.status.set('The game closed. Its review log is available beside this panel.')
            return
        try:
            self.connection = socket.create_connection(('127.0.0.1', self.port), timeout=0.1)
            self.connection.settimeout(30)
            self.reader = self.connection.makefile('rb')
            self.pending = False
            self.safe(self.prepare)
        except OSError:
            # No elapsed startup cutoff: the owner's launcher may stay open.
            self.window.after(300, self.connect)

    def prepare(self):
        self.command('pause')
        self.command('cheat', text='UNHOLD ALL')
        for request in self.case.get('before_load', []):
            fields = dict(request)
            name = fields.pop('cmd')
            self.command(name, **fields)
        state = self.case.get('state')
        if state:
            self.command('load_state', path=state)
        for request in self.case.get('prepare', []):
            fields = dict(request)
            name = fields.pop('cmd')
            self.command(name, **fields)
        self.paused = True
        self.prepared_id = self.case['id']
        self.status.set('Scenario prepared and paused. Press Play when ready.')

    def play(self):
        if self.connection and self.prepared_id != self.case['id']:
            self.launch()
            return
        if not self.process or self.process.poll() is not None or not self.connection:
            if not self.pending:
                self.launch()
            return
        self.command('resume')
        self.paused = False
        self.status.set('Playing. Pause before writing notes or switching scenarios.')

    def pause(self):
        self.command('pause')
        self.paused = True
        self.status.set('Paused.')

    def restart(self):
        if self.case.get('restart_process') and self.connection:
            self.command('quit')
            self.status.set('Test game closed. Press Play to check the next launch.')
            return
        if self.connection and self.running_group == self.case.get('group', 'default'):
            self.prepare()
        elif not self.pending:
            self.launch()

    def record(self, result):
        self.save_draft()
        item = self.notes['cases'][self.case['id']]
        if self.connection:
            self.pause()
            capture = self.root / f"{self.case['id']}-{len(item['observations']) + 1}.png"
            self.command('screenshot', layer='ui', path=str(capture))
        item['result'] = result
        item['observations'].append({'at': stamp(), 'result': result, 'notes': item['draft']})
        write_json(self.notes_path, self.notes)
        index = self.listing.curselection()[0]
        self.listing.delete(index)
        self.listing.insert(index, f"{self.case['title']}  —  {result}")
        self.listing.selection_set(index)
        self.status.set(f'{result} recorded for this scenario.')

    def close(self):
        self.save_draft()
        if self.process and self.process.poll() is None:
            try:
                self.command('quit')
            except Exception:
                messagebox.showinfo('Close the test game', 'Close this review game normally, then close the panel again.')
                return
        self.pending = False
        if self.connection:
            self.connection.close()
        if self.log:
            self.log.close()
        self.window.destroy()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('manifest', type=Path)
    Review(parser.parse_args().manifest).window.mainloop()
