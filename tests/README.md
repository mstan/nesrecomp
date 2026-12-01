# nesrecomp tests

Repository-level focused tests. The cycle runtime's own tests live beside it
(`runner/cyc/CMakeLists.txt`, `runner/cyc/tests/`, and the Python suites in
`tools/cyc/test_*.py`). The function/frame backend's tests (`codegen`,
`dedup`, `patterns`, `mod-hooks` vitest suites, `interp_selftest.c`,
`coop_input`, `input_script`, `mapper`, `render_audio`, `runtime_boundary`)
were removed with that backend.

| Directory | What it covers |
| --- | --- |
| `diagnostics/` | Startup diagnostics and crash-report collection |
| `foreign_controller/` | Foreign movement controllers (`runner/src/foreign_controller.c`) |
| `hd_audio/` | HD-pack audio decoding (`runner/src/hdpack_audio.c`) |
| `mod_runtime/` | Mod package runtime: external ROM gate, feature constraints and dependencies, HD packs, Mesen import |
| `ppu_hle/` | HLE PPU kernel and its contract with the reference dot machine |
| `tools/` | Shared engine tools (`verify_usa_rom.py`, `migrate_hints.py`, ...) |
| `test_recomp_json.py` | `tools/write_recomp_json.py` |

Each native directory is a standalone CMake project:

```sh
cmake -S tests/mod_runtime -B build/mod-runtime-tests
cmake --build build/mod-runtime-tests --config Release
ctest --test-dir build/mod-runtime-tests -C Release --output-on-failure
```

`external_rom_gate_selftest` generates synthetic 16 MiB fixtures at runtime;
it never requires or distributes a commercial ROM. It covers N64 z64/v64/n64
normalization, raw hashing, missing and wrong files, the PLAY-time rehash and
stale-plan clear, and package-scoped resource-ID uniqueness.
