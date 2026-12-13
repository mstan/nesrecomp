# NESRecomp debug server protocol

The TCP debug server is the sanctioned debugging interface for NESRecomp game
projects. If a piece of state cannot be observed over TCP, **add a command**;
do not work around it with a side-channel log.

- Implementation: `runner/cyc/cyc_tcp.c` (binds the two shared pieces of
  recomp-diagnostics-core: `diagnostics_server.h`, the transport, and
  `recomp_diagnostics/json_command.h`, requests, replies, the command table and
  `help`), public API `runner/cyc/cyc_tcp.h` (`cyc_tcp_register`).
- Engine commands: registered by the window in `runner/cyc/cyc_sdl.c`.
- Game commands: a title registers its own from its host extras
  (`cyc_host_extras.h`, `tcp_setup`).
- Python client: `tools/dbg.py` (`--host`, `--port`, `--json`).

## Activation and port

Player programs compile the server out: `--tcp` reports that the build has no
TCP debug server, and neither `NESRECOMP_CYC_TCP` nor `debug.ini` can activate it.
`NESRECOMP_DEBUG_TCP=AUTO` follows the debug rings' build policy: enabled for
headless, developer-UI, LLE reference and Debug targets, disabled for the normal
windowed player program (including the quick profile's Release configuration).
Use `-DNESRECOMP_DEBUG_TCP=ON` for a deliberate development build with TCP;
`OFF` removes it even from a development target. Player packaging rejects `ON`.

In a build with TCP enabled, the server is off unless asked for:
`--tcp PORT`, `NESRECOMP_CYC_TCP=PORT`, or a
`debug.ini` beside the executable (port 4370). Run the window with `--hidden`
and `SDL_VIDEODRIVER=dummy` to keep it off the desktop; see
[runner/cyc/README.md](../runner/cyc/README.md), The window.

## Transport

- TCP over `127.0.0.1`, polled once per frame on the game side. Do not expect
  sub-frame latency. One client at a time.
- Line-based: send one command per line, terminated by `\n`; receive one JSON
  response per line.
- Requests: JSON (`{"cmd":"read_ram","addr":"0300","len":16,"id":7}`) or a bare
  command name (`ping`). Responses are single-line JSON, `{"ok":true,...}` or
  `{"ok":false,"err":"..."}`; `id` is echoed when supplied.

## Commands

`help` lists every registered command with its summary; that list is the source
of truth for a given build. The window registers, among others: `ping`, `state`,
`key` (an SDL key held through the bindings), `pad` (an SDL virtual game
controller's buttons), `action`, `disk` (press / choose / eject / insert), `menu`
(open, nav), `hle`, `screenshot` (`layer`: `picture` or `ui`), `read_ram`,
`ring_dump`, `zapper`, `mod_feature`, `save_state`, `quit`. Debug and development
builds keep the always-on rings; `ring_dump` queries them retroactively. Do not
pause the game to inspect one frame: read the ring for the window of interest.
The event ring has its own gate (`NESRECOMP_DEBUG_RINGS`,
`runner/cyc/cyc.cmake`); a TCP-enabled development build with rings disabled
does not register `ring_dump`.

## Adding a command

1. Write a handler `void handler(int id, const char *line)` that answers with
   one JSON line.
2. Register it with `cyc_tcp_register(name, summary, handler)`: in
   `cyc_sdl.c` for an engine command, from the title's host extras for a game
   command.
3. `help` picks it up; describe anything non-obvious in the summary.
