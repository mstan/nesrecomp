# Rollback netplay in nesrecomp — what is built, what is measured, what is not

> **Added 2026-09-25, branch `feat/rollback-netplay`.** The episode driver is
> recomp-net's (`include/recomp_net/rb_driver.h`); nesrecomp binds it. The
> doctrine is `recomp-ai-rules/NETPLAY.md`. Target title: Super Mario Bros.,
> 2-4 player simultaneous co-op. **What has been run: 2-4 processes on one
> Linux machine over UDP loopback (directly, through recomp-net's LAN hub, and
> through a local recomp-net-server's lobby and input relay), headless (SDL
> dummy video/audio). Nothing here has been played across the internet,
> between two machines, on Windows/macOS, or by a person holding a
> controller.** Screenshots in the evidence were read by the agent; the
> gameplay verdict belongs to Alex.

## 1. The pieces

The SMB2 cycle integration now uses recomp-net's connected waiting-room ICE
agents with the native launcher callbacks. It adopts either a host hub or the
server's two-player ICE pair, retains the lobby connection during play, and
rebuilds the waiting-room links after a match. Bundled local parties use
HOST_FIRST session slots and retain the lobby-seat map for agent handover.
Game options and viewport geometry must be prepared before publishing the
configuration reference; the complete configuration and input ownership map
are still sealed before frame zero.

Windows and Linux checks cover four single-player peers, two parties of two,
native selection and personal views, forced rollback, matching settled digests,
and two headless native lobby matches followed by an exact fresh offline restart.
These checks use a private current-server instance and loopback game links;
they do not establish WAN or NAT coverage. The older SMB qualification records
below describe their recorded builds, including their historical UDP relay.

### Mixed local and online seats

A trusted title can opt into input v3 with
`nes_netplay_enable_local_seats(1)`. Each physical peer contributes one
32-bit digital row containing up to three local humans (10 bits each: NES
pad plus L/R). No analog filtering applies to this codec. Other titles keep
the input v2 single-human row and its existing mapping.

`NESCAP3` declares each peer's local count once. Before frame zero the host
seals those counts in the `seats` session key, assigns consecutive logical
seats in physical-peer order, and checks the title's required total. The final
map participates in the full simulation identity and rollback mod-set check.
Only after that settlement does the rollback driver start. At least two
physical peers are required; total logical humans cannot exceed the build's
seat capacity (at most four). Counts and bindings remain fixed for the match.

The SDL host samples consecutive physical binding rows starting at the
selected input player, then publishes only network-resolved logical inputs
to the game. An unavailable row or an oversized party is refused before
admission. `nes_netplay_local_seat_mask()` lets the title present its local
humans' views without changing world state. A local count of zero in the
launch configuration resolves the saved choice after Mods initialization.
`NES_NET_LOCAL_PLAYERS` can override it for isolated tests. `--mods-root`
also applies to windowed launches, allowing tests to keep their catalog and
saved choices separate from the installed build.

SMB2's Windows loopback checks exercise saved 2+2, 1+3 and 2+1+1 layouts,
3+1 with host-party adoption, original one-human-per-peer parties, forced
rollback, matching tick digests and coordinated drain. These checks do not
establish physical controller ownership, internet play or cross-build
compatibility.

The cycle runtime seals `cycle-lle-c2` or `cycle-hle-c2` before admission.
These profiles disable the per-bus diagnostic trace and clear its history at
boot. The trace previously prevented native clock intervals; desync checks
still hash the complete frame-boundary machine image. The profile stays fixed
for the match, and exact-build compatibility remains required.

A Windows two-peer SMB3 world-map check with latency, jitter, packet loss and
forced mispredictions completed nine rollback episodes without a desync.
Both peers produced identical confirmed-tick pictures and serialized states,
and each executed over eight million native interval cycles. On that host,
live-frame median CPU cost was about 4.14 ms and replay-frame median cost was
4.18–4.20 ms. These are session costs, not a measured before/after speedup.

| where | what |
|---|---|
| `lib/recomp-net` 588059c | the driver, LAN transport + hub, lobby client, link simulator (RetroPortingToolKit `feat/genesis-spectator-ready` = bdc58b6 + the gallery no longer re-arms ready on every lobby_update; bdc58b6 is `feat/nes-spectator` = `feat/rb-sparse-seats-and-ws-backlog` 03ee1b1 [main a9d20e2 + sparse-seat seal fix + WS backlog] + the observer fix, §5) |
| `lib/retcomm-rbengine` 2a03e73 | the snapshot ring and the monotonic clock |
| `runner/src/savestate.c` | ONE in-memory serializer; the V7 file is exactly its byte stream |
| `runner/src/rollback/nes_rb_state.c` | the rollback snapshot (V7 image + logical-input trailer) and the per-tick digest over the same bytes |
| `runner/src/rollback/nes_rb_probe.c` | `NES_RB_PROBE`, the determinism probe |
| `runner/src/rollback/nes_session_config.c` | the session configuration seal |
| `runner/src/main_runner.c` | the tick gate (top of the outermost frame callback), row application before the NMI, replay presentation suppression, the per-tick continuation restart |
| `runner/src/netplay/nes_netplay_rb.c` | `RNetRbHost` binding, INCREMENTAL replay |
| `runner/src/netplay/nes_netplay.c` | session: seats, transport, identity, SRAM barrier + sandbox, refusals, soft return |
| `runner/src/netplay/nes_host_lobby.c` | adapter over recomp-ui `recomp_netplay_host` (+ the headless room) |
| `tools/rb_loopback.sh`, `rb_sweep.sh`, `rb_lobby.sh` | the multi-process harness |

Removed: `nes_launcher_netplay.c` (no longer compiled against recomp-ui: its
`cb_create` lacked `max_slots`) and `lobby/nes_lobby_client.c` + a private
WebSocket copy (1.6k lines), both superseded by the shared backend.

## 2. The shape

**The tick.** A NES game's RESET routine never returns: generated code runs it
forever on the host C stack, and `nes_vblank_callback` (the NMI + one frame) is
called nested inside guest code whenever the CPU-cycle budget crosses a frame.
One rollback tick = one OUTERMOST callback (nested spin-wait callbacks are part
of it). The gate runs at the very top of that callback, before the NMI:
`finish_frame` for the tick that just ran, the local pad staged, `poll_admit`
until the driver admits a live or a replayed tick. The published rows are
applied right before the NMI -- after every local input source, so while a
session is active they are the only input any seat sees (NETPLAY.md §2).

**Snapshot and digest over one domain.** A snapshot keyed T is taken at that
point (the state before T): the V7 save-state image (CPU, WRAM, SRAM, CHR,
OAM, palette, nametables, PPU registers/latches, mapper, the runtime timing
blob, the APU blob, controller ports and shift registers, render/zapper
sidecars, frame count, the interrupted guest continuation, every mod record --
SMB's `smb.coop` actors included) plus a trailer with the logical input seats.
The digest is a 64-bit hash over the SAME serialized bytes, partitioned
`cpu_wram` / `ppu` / `apu_io_mods`; the image is cached until guest code runs,
so the snapshot and the digest of a tick cannot disagree.

The cycle backend keeps its complete local save image, including the `AOUT`
sampler, filters and queued PCM. Its simulation digest excludes that presentation
chunk: the PCM read cursor advances with the host audio consumer and may differ
between peers at the same emulated tick. Hardware `APU ` state, DMC and controller
timing, logical inputs, CPU/PPU and mod state remain covered. Local save/load and
rollback retain the full audio continuation. Exact executable admission still
rejects different builds; this does not establish cross-build compatibility.

Both cycle hosts finish audio consumption and the audio-extra mixer before
publishing the completed network tick. An audio extra can retain synthesizer
state in its mod snapshot, as Mega Man's donor charge effects do. Taking the
historical snapshot before mixing but a fresh live-tip baseline after mixing
would compare different phases of the same tick. This ordering keeps those mod
records covered by the digest and preserves complete local audio continuation.

**Replay model: INCREMENTAL, with the continuation restarted every tick.**
The driver hands out one replayed tick per outer callback. A baseline load
happens at the top of a callback; the rest of that callback replays the load
tick; `finish_frame_callback` then discards the stale native stack
(`longjmp` to `run_guest_execution`) and resumes the guest at the
continuation the snapshot recorded -- `(resume PC, charged)`, run through
`nes_interp_resume`, which hands back to generated code at the first covered
target. Under rollback (netplay or the probe) that restart happens at the end
of EVERY outer callback, not only after a load, so a live tick and a replayed
tick run the identical host path by construction.

Why the restart every tick (measured, not assumed): with restarts only after
a load, the probe diverged on 40 of 40 windows at `runtime_blob` nes_cycles /
ops_count +-1 and the APU accumulators. SMB's idle loop is `JMP $8057`, which
the recompiler charges as 3+2 cycles in `func_RESET`'s body (loop-back goto
with a transfer charge) but 3 then 2 per iteration in `func_8057_b0` (the
idle-spin shape) -- and the interpreter charges 3. A resumed timeline
therefore landed the next VBlank one CPU cycle off the live one. Restarting
every tick makes the continuation a function of guest state only; with it the
probe runs 0 divergences (§5). The codegen inconsistency itself (a JMP is 3
cycles on hardware) is a real timing defect; fixing it changes netplay-off
output for every title and is filed as an open decision (§6), not fixed here.

**Why not a fiber stack snapshot** (the Genesis track's choice): PRINCIPLES.md
"Control Flow Semantics" says host coroutine/fiber stacks are not save-state
data and a load must never depend on resuming an old host C stack. The restart
satisfies the doctrine's other half -- "a well-defined generated-code resume
boundary" -- and is measured exact; the fiber snapshot would be the forbidden
shape.

**The interpreter bridge, honestly** (PRINCIPLES.md "The interpreter may
bridge -- but only honestly"). The resume runs guest code in `interp.c` until
it re-enters generated code. For SMB that is exactly ONE instruction per tick:
every run logs `RB_BRIDGE restarts=N interp_instrs=N` (e.g. 8399 / 8399), 0
declines, 0 watchdog trips. Loud: counted per run and per entry PC (interp
hotspots, TCP `interpreter_stats`). Heals to static: the self-loop handoff
returns to native code on the first transfer. Not a miss bridge: no discovered
coverage is involved, so there is nothing to promote. Strict mode:
`NESRECOMP_INTERP_FALLBACK=off` disables the miss bridge, not the resume; a
build that must never interpret cannot roll back, and says so here rather than
pretending. A title whose main thread does real work when the NMI fires would
run that work interpreted until its next covered JSR -- measure `RB_BRIDGE`
before shipping such a title online.

**Presentation.** A replayed tick runs the same code as a live one (render,
sprite-0 prediction and zapper framebuffer are simulation inputs on some
titles) and skips only the SDL present, the wall-clock pacing and the audio
delivery; the APU output ring is rewound at resim end, so no tick is heard
twice. Turbo is refused online.

## 3. What a session settles

- **Seats**: 2-4, session slot == lobby seat == controller port (SEAT policy).
  Seats 0/1 are `$4016/$4017`, seats 2/3 are `g_logical_input` (SMB co-op
  Wario/Waluigi). More than two seats: seat 0 hubs the LAN session, or every
  seat dials the lobby server's UDP relay. Spectators on the relay.
- **Identity**: `game_version` = `git describe` + first 8 bytes of the exe's
  SHA-256; `content_fingerprint` = ROM SHA-256. Both reach the driver's IDENT.
- **Session configuration** (`nes_session_config.h`): keys a match may vary
  (engine: `widescreen`; SMB: `coop`). The host's offer comes from its
  offline selection, the lobby carries it in match caps (`nes_session`), every
  peer applies it before boot and never saves it, and the driver's mod-set
  handshake confirms every peer runs the identical text.
- **Mods** stay on online. The room carries the host's effective mod set
  (`RecompNetplayModHooks`, `nes_host_lobby.c`); a guest adopts it for the
  session without touching its saved selection and can fetch a package it
  lacks from the host. A netplay launch commits that selection without
  persisting it (`nes_mod_runtime_commit_netplay_c`), and the session key
  `mods` (SHA-256 of the committed set and the content of each package it
  names) refuses a peer whose mods still differ before frame 0.
  Features of plugins registered local-only
  (`nes_mod_register_local_only_plugin`) are left out of the session on every
  peer and logged (`[Mods] left out of this online session`); a mod never
  refuses a session.
- **Co-op seats** (opt-in, `nes_netplay_seat.h`): a title whose second
  player is a mod feature calls `nes_netplay_seat_point_enter(package,
  feature, players)` from its session key's apply and
  `nes_netplay_seat_point_leave()` from its restore. Online play then needs
  that feature in the committed plan, every peer plays `players` seats (one
  player per instance), the occupied-seat capability exchange is required,
  and the local binding row follows the feature's `online-input` choice
  (`seat`, or `device1`..`device4`). The Mega Man titles use it.
- **SRAM**: host-authoritative, transferred before any guest code runs
  (`nes_netplay_boot_barrier`; RNET_STATE_OP_SRAM); guests persist only to
  `saves/netplay/`.
- **Refused online**: input scripts, recording, `--loadstate`, `NES_RB_PROBE`,
  `--smoke/--benchmark`, quick states, turbo, and the TCP verbs write_ram /
  restore_frame / save_state / load_state / set_input / press / set_turbo /
  pause / continue / step / run_to_frame (registered, answering with the
  alternative).
- **Leaving**: Escape, a peer gone, a refusal or a drained match returns to the
  waiting room with `last_error`; a rematch is a cold boot in the same process.

## 4. Harness

`tools/rb_loopback.sh` (2-4 seats), `tools/rb_sweep.sh` (pre-flight + 19
cells), `tools/rb_lobby.sh` (online through a local recomp-net-server, or
LAN; rounds = rematches; spectators; forced boot fork; offline Play after
rematch vs a fresh process). Every peer runs from its own copy of the
executable. See each script's header.

## 5. Capability matrix

**Which screenshots compare.** `<role>.png` (rb_loopback / rb_lobby) is the
frame of one CONFIRMED tick (`NES_NET_SHOT_TICK`), rewritten by every replay
of it: those are equal across peers and are the evidence. `<role>.final.png`
is whatever a peer last rendered when it drained and exited; peers stop a few
ticks apart, so the final images are NOT tick-aligned and differ across peers
by design (e.g. sweep/4_seats_co_op_: initiator.final vs followers) -- they
are not divergence. `<role>.shot.state` is the snapshot image at the shot tick
(u32 length + V7 save-state; strip 4 bytes for a .sav).

Status legend as in the N64 import matrix: **measured** = a run exercised it
and counted it above zero; **bound** = wired, exercised indirectly;
**partial** / **open** = see the note; **n/a** = no analog. Runs: Linux,
`SuperMarioBrosRecomp` (SMB `feat/rollback-netplay`), headless, loopback,
nesrecomp 774ad3f + recomp-ui b9ef2f5. **Logs, screenshots and tables are
kept in `_gn-netplay/nes/evidence/`** (sweep.txt + sweep/, lobby-*.txt +
dirs, sram-sync/; executables pruned).

| Capability | Status | Evidence |
|---|---|---|
| **Libraries** | | |
| admission scheduler + gates | measured | bound through the driver; every sweep cell runs it (tip-hold 4.0-16.4 ticks mean) |
| input history / hash-confirm / RB_POST | measured | 19/19 sweep cells, 0 forks; chain stall 0 (1 in STRESS, non-gating) |
| link simulator | measured | RNET_SIM_* at 60/200/300 ms RTT, 2%/5% loss cells |
| snapshot ring | measured | rbengine ring, depth 16/40/240 cells PASS |
| lobby client + launcher callbacks | measured | recomp-ui `recomp_netplay_host` via `nes_host_lobby.c`; online create/join/launch 2 and 4 seats; identity `game_version`=`v1.11.0-1-g5d553c9+<12 hex of exe SHA-256>` (fits the lobby's 31 chars -- a longer one was refused `version_mismatch` on every join, fixed), `content_fingerprint`=ROM SHA-256 `0b3d9e1f...` |
| **Driver** | | |
| episode FSM | measured | sweep (evidence/sweep.txt): 118 episodes baseline ... 656 at 4 seats; ledger residual 0 in every cell |
| tip-hold / tip-extend | measured | tip-hold every cell; 53 tip-extends in STRESS |
| stage watchdogs | measured | 1 watchdog in the 4-seat 2% loss cell, explained, residual 0 |
| fork cap / lockstep_no_invent | lifted | recomp-net's; not separately driven here |
| boot-digest gate | measured | `NES_RB_FORCE_BOOT_FORK=1`: both peers `BOOT DIGEST MISMATCH`, refused `boot_digest_mismatch` at sim=1, 0 episodes; online lobby: both soft-return with `last_error="boot_digest_mismatch"` |
| rematch cold reset | measured | online 2 rounds (evidence/lobby-online-2p): sessions 2 then 3 (fresh), boot parts identical, both drained and back in the room; offline Play after the rematch `RUN_DONE frames=900 state=7361e53c fb_crc=d77c70bd` == a fresh process. Two carriers found and fixed: the lazy dot-clock init and a pending guest-resume request surviving `runtime_session_reset` |
| FRAME_COMMIT chain | advisory | as on SNES/N64; 0 chain stalls outside STRESS |
| N seats | measured | 3 seats 0 ms (336 ep), 200 ms (72), 2% loss (105); 4 seats 0 ms (656), 200 ms (358), 2% loss (624), organic 300 ms (157): 0 forks, ledger exact per pair, all drained, confirmed-frame digest + PNG identical on every peer. Screenshots: the frame showing all four characters is the confirmed tick 330 of a 4-seat run (evidence/loopback-4seat-tick330/*.png, identical on every peer). evidence/lobby-online-4p-spect/host.png (confirmed tick 900) shows three: its snapshot (host.shot.state, read with tests/coop_runtime.State) has Mario `life=1` (DYING, at a Goomba, screen x 227) and Luigi, Wario, Waluigi alive at screen x 220 / 9 / 235 -- all four on screen, one mid-death |
| replay ownership | incremental | INCREMENTAL, one replayed tick per outer callback; continuation restarted every tick (§2). Host cost per tick measured admit -> end of the frame's work, before present/vsync and pacing: live 0.8-1.0 ms p50 / 1.3-1.7 p99, replay 0.7-0.9 ms p50 / 0.8-2.5 p99 across the 19 cells (the first sweep's 9-16 ms live p50 included the vsync wait and is superseded) |
| **Engine** | | |
| snapshot fast path | measured | 167,018 B image (SMB incl. mod records): save 0.007 ms p50 / 0.014 p99, load 0.037-0.043 ms p50 / 0.058-0.068 p99 |
| partitioned per-tick digest | measured | over the snapshot bytes, `cpu_wram`/`ppu`/`apu_io_mods`; 0.057-0.069 ms p50; mutation test 8/8 (each flip changes exactly its partition, restore returns the digest); size guard `_Static_assert(sizeof(SaveStateData)==23720)` |
| digest does not perturb the guest | measured | `NES_RB_PROBE=digest`: 3000-frame and 1500-frame smoke hashes byte-identical to undigested |
| resync after restore | measured | symmetry check after every load: 0 failures; pads re-published before every tick; logical input + `smb.coop` record in the image |
| determinism probe | measured | `NES_RB_PROBE`: attract 40+30 probes, 1P 54, 4P co-op gameplay (deaths, team wipes) 54+54: 0 divergences, 0 symmetry failures. Named carrier: SMB's idle `JMP $8057` charged 3+2 vs 3,2,2.. vs 3 across code shapes -> fixed by the per-tick continuation restart |
| per-tick host loop, netplay off unchanged | measured | 3000-frame smoke, save-state files + load/resume, scripted 1P and 4P co-op runs: byte-identical to the pre-change build; SMB co-op suites and mod-off stock regression PASS |
| config seal | measured | session image `nes-session/1;coop=4:player;widescreen=0;` from the host's offline selection, applied on every peer, confirmed by the mod-set handshake ("peer confirmed the mod set"); refused online: scripts, recording, --loadstate, probe, TCP execution control, quick states, turbo (`coop_package.py --net-enabled`: scripts refused) |
| **Product** | | |
| recomp-ui lobby | measured | online create/join/launch/rematch (lobby-online-2p) and forced-fork soft return (lobby-bootfork); 4 players + 1 spectator x 2 rounds (lobby-online-4p-spect); **LAN rematch: 2 runs x 2 matches PASS, fresh host-allocated ids per START (135361498 -> 135361499, 810949062 -> 810949063), 0 forks** (lobby-lan-1/2) after the recomp-ui fix (§6); launcher screens NOT seen on a display |
| harness | measured | `rb_loopback.sh` 2-4 seats (fresh session id per run), `rb_sweep.sh` pre-flight + 19 cells SWEEP PASS (twice; latest in evidence/), `rb_lobby.sh` online/LAN/spectators/forced fork/offline-after |
| host-authoritative SRAM + sandbox | n/a for SMB; path measured | SMB has no battery (the barrier is skipped, `sram=none`). Forced with `NES_NET_SRAM_SYNC=1` (evidence/sram-sync): host sends 8192 B over RNET_STATE_OP_SRAM before boot, guest applies it and passes the barrier in 1-13 ms, 4/4 matches PASS. The run found a defect (the host never FINISHED the transfer, so it stopped sending input and both peers hit 'peer gone') -- fixed. Guest sandbox `saves/netplay/` is wired; no battery title has exercised it |
| spectators | measured | 4 seats + 1 spectator through the relay, 2 rounds (evidence/lobby-online-4p-spect): spectator launches `spectator=1`, LOCKSTEP pinned (observer), 0 invents, 0 episodes, ignores the players' 158 BEGINs, 0 forks, keeps up (sim 1207-1208 vs host 1204), same confirmed digest at tick 900 as all four players (2243ca7f), drained and back in the room after both matches. Fixed in recomp-net (bdc58b6, `rb_driver_test 4seat-observer-rtt60`, which fails on 03ee1b1) |
| ICE / internet | not built | refused (`ice_not_built`); online = lobby server UDP relay |

## 6. Open defects and decisions

- **Codegen JMP timing** (decision for Alex): a `JMP` is charged 3+2 cycles on
  loop-back/tail paths, 2 per iteration in idle spins, 3 in the interpreter;
  hardware is 3. Fixing it in `code_generator.c` changes netplay-off output for
  every title (all-title validation, human-approved sweep). Rollback does not
  depend on it (§2).
- **Fixed since the first report** (kept here so the claims above can be
  checked): LAN rematch -- the guest armed its launch on the host's ROOM
  refresh (sent before START, no session id) and launched session 1; recomp-ui
  `feat/nes-lan-rematch` b9ef2f5 arms only on START (test + HOST_NETPLAY.md).
  Spectators -- the driver ran an observer as a predicting player; recomp-net
  `feat/nes-spectator` bdc58b6. Harness -- every rb_loopback run reused session
  id 1, so a previous run's BYE could end the next match.
- **Pre-existing, not introduced**: nesrecomp `tests/coop_input` (FAIL line 60
  `initial==0`) and `tests/runtime_boundary` (ppumask assertion) fail
  identically at origin/master 1dbe574 -- recorded at the claim site,
  `tests/README.md`.
- The zapper-only `saved_ctr0` restore in `maybe_trigger_vblank` is skipped by
  the per-tick restart (zapper titles are not a netplay target; flagged).
- Mod save-state hooks of inactive SMB mods (Link, Samus, Sonic, Smash64) print
  a rejection / reseed on every load -- noise per episode; pre-existing.
- Not done: two machines, internet, Windows/macOS builds, a human playing.
  Gameplay verdict belongs to Alex.

## Cycle APU operation profile

`NESRECOMP_APU_OPERATION` is ON by default for every title and platform
(`-DNESRECOMP_APU_OPERATION=OFF` is the per-cycle reference APU build). Its NTSC
producer is eligible on every board that is not clocked per CPU cycle (no
expansion audio or CPU-cycle counter: `watch_cpu`/`clock_late`), only with
binary32/binary64, direct double evaluation and round-to-nearest at power-on.
Those boards, PAL, other floating point environments and builds retain the
portable cycle executor; the always-on `HR_apu_operation` counter line names
the decline reason. Eligibility is fixed by the ROM's board, so same-build
peers always agree on it.

The bootstrap offers the build's base PPU profile plus its eligible APU variant.
Bits16 and32 identify `cycle-lle-apu1-c2` and `cycle-hle-apu1-c2`. Bit8 is the
separate `cycle-frame-c1` picture profile; bit64 identifies its combined
`cycle-frame-apu1-c1` variant. The host selects an eligible APU
variant only when every occupied seat offers it, otherwise every peer uses
the common portable profile. The selected NESBOOT2 profile is checked against
every capability record before frame0. Exact executable and ROM checks remain
mandatory; this does not establish cross-build or cross-OS compatibility.

Deferred APU clocks materialize through the existing snapshot accessors;
pending work, eligibility and executor ownership are host policy, not extra
serialized machine state. Loading invalidates derived deadlines and mixer
cache. Executor selection stays fixed through a match, returning to the
build's offline policy only after shutdown.

`NESRECOMP_NATIVE_WAIT_LOOPS` is ON by default for every title; the
recompiler recognizes wait loops by shape and the runtime counts declined
candidates by reason (`HR_wait_*`). `-DNESRECOMP_NATIVE_WAIT_LOOPS=OFF` is the
reference build. Capability bit128 adds `wait1` to one fixed PPU/APU profile only when
every occupied seat offers it. Missing support retains ordinary instruction
execution for the whole match. The common selection is made once before
frame0; it is not a backend control or a continuously negotiated setting.
The bootstrap identity hashes both the canonical session and selected profile,
while exact executable/content checks and CPU-feature exchange remain mandatory.
Shutdown restores the build's offline wait policy. This adds no save-state
schema or cross-build compatibility promise.

A Windows SMB3 HLE/APU1 two-process test with a fresh in-level checkpoint,
48kHz synthesis, simulated latency/jitter/loss and nine rollback episodes
preserved the confirmed picture and full canonical state with zero desyncs.
A separate same-build Windows SMB3 FRAME/APU1 two-process test also preserved
the confirmed picture and complete state through nine rollback episodes and
state-changing corrections, with zero desyncs. These bounded qualifications
do not promote the build option or qualify another title, a physical LAN,
cross-build compatibility or another OS.
