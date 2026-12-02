# NESRecomp Framework

**What this is**: a static 6502 recompiler framework: NES ROM -> C -> native code.
The recompiler emits CPU-cycle execution of the ROM; the runtime in `runner/cyc`
supplies NESRecomp's own CPU, PPU, APU, DMAs and mappers, the host window,
launcher (recomp-ui), mods and netplay. It is not an emulator: ROM code is
compiled, and a counted interpreter fallback (generated from the same
templates) covers code the compiler did not reach.

**Game repos** consume this engine as a git submodule (disk titles through
`fdsrecomp`, which carries this engine as its own submodule). A title's top
`CMakeLists.txt` is one `nesrecomp_add_cycle_game` (or `fdsrecomp_add_game`)
call plus its own data and hook bodies; see `runner/cyc/PROJECTS.md` and
`docs/GETTING_STARTED.md`. `tools/title_done.py` checks a title against the
definition of done.

---

## RULE 0 (amended 2026-09-25): Ghidra is a tool, not a gate

The former "NO GHIDRA = NO ACTION" rule is retired (see `AGENTS.md`).

- Ground truth is the ROM, a pinned disassembly, and an independent oracle.
  Ghidra (the configured headless MCP) is one way to read the ROM and may be
  used autonomously. Its absence is not a blocker.
- Never launch a Ghidra GUI and never kill another Ghidra process.
- Do not guess 6502 behavior: verify against the ROM or the disassembly before
  acting, and validate a tool's first output by hand.

See `docs/EXTRACTION.md` for bank extraction procedures.

---

## RULE 1: ALWAYS FIX THE TOOL, NEVER THE OUTPUT

Generated code (`<build>/cycle-<target>/generated/*_cyc*.c`) is a build
artifact. It is produced at configure time by `tools/cyc/prepare_project.py`
in the build tree and is never committed: configuration stops if a title's
source tree tracks it (`cmake/NesGeneratedCodePolicy.cmake`).

- Wrong generated code: fix `recompiler/src/cyc_codegen.c` and reconfigure.
- Wrong hardware or host behavior: fix `runner/cyc/*.c`.
- A title-specific need: a hook, data or a mod in the title repository, through
  an engine extension point. Mechanism that several titles share belongs here.

---

## The loop

```
1. CONFIGURE the title   cmake -S <title> -B <build> -DNESRECOMP_ROM=<rom>
                         (builds the host recompiler, generates code)
2. BUILD                 cmake --build <build>   (quick profile by default)
3. RUN hidden            <exe> <rom> --hidden with SDL_VIDEODRIVER=dummy, --tcp PORT
4. OBSERVE               TCP: screenshot, read_ram, ring_dump (docs/TCP.md)
5. FIX the tool          cyc_codegen.c / runner/cyc, then back to 1 or 2
```

Build settings are engine properties (a title never sets them):
`NESRECOMP_BUILD_PROFILE` quick (default) or release (every packaging path builds
release and refuses a quick tree; `runner/cyc/PROJECTS.md#release-commands`); `NESRECOMP_ENGINE_PATH`
hle (default, the native path) or lle (the one named reference build).

---

## Key files

| File | Purpose |
|------|---------|
| `recompiler/src/cyc_codegen.c` | 6502 -> cycle C emitter and the generated fallback interpreter |
| `recompiler/src/main_nes.c`, `game_config.c` | Recompiler entry point and `game.toml` parser |
| `tools/cyc/prepare_project.py` | Configure-time generation for a title's build tree |
| `runner/cyc/project.cmake`, `cyc.cmake` | `nesrecomp_add_cycle_game` and the runtime source list |
| `runner/cyc/hw_*.c` | CPU bus, PPU, APU, mappers |
| `runner/cyc/cyc_host.c`, `cyc_sdl.c`, `cyc_ui_*.c` | Host loop, window, launcher and menu |
| `runner/cyc/cyc_tcp.c` | TCP debug server (`docs/TCP.md`) |
| `runner/src/mod_runtime.cpp` | Mod packages, trusted plugins, Mods page |
| `runner/src/netplay/` | Rollback netplay over recomp-net |
| `tools/title_done.py` | Per-title definition-of-done census |

---

## Log file rule

Every .c file implementing hardware behavior gets a sibling .log
(`hw_ppu.c` -> `hw_ppu.log`):

```
[function_name or NES address]
Ghidra: <what the decompiler/disassembler showed>
Rationale: <why implemented this way>
```

---

## What not to do

- Do not edit or commit generated code; do not read it whole for "context".
- Do not add per-title switches for what is an engine property.
- Do not guess what a routine does: read the ROM or the disassembly.
- Do not arm a trace and hope to catch an event: query the rings (debug builds).
