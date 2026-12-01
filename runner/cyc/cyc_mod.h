/*
 * cyc_mod.h - what a game's trusted mod code can do with the machine on the
 * cycle backend.
 *
 * A mod is game code linked into the program (nesrecomp_add_cycle_game ...
 * HOST_EXTRAS, registered through runner/include/mod_runtime.h) that runs at
 * hook sites (cyc_hooks.h), at the end of each frame (cyc_host_extras.h
 * frame_end) and when the window presents a picture (cyc_render.h). Everything
 * below acts at an instruction boundary; none of it is guest time.
 *
 * Memory. cyc_mod_peek reads what a CPU read would return from RAM or ROM
 * without the read's side effects (I/O and open bus read 0 and return false
 * through cyc_mod_peek_ok). cyc_mod_poke stores to CPU RAM (any mirror), the
 * FDS's PRG RAM ($6000-$DFFF) or a cartridge's work RAM at $6000-$7FFF as
 * mapped now, through the compiled-code write watch, exactly as a CPU store
 * would change them; anything else is refused. Outside an isolated call these
 * change the running machine.
 *
 * Registers. cyc_mod_regs / cyc_mod_set_regs read and write A, X, Y, S and P
 * at the boundary (a hook site's callback sees the registers the program
 * entered the routine with). The PC is the scheduler's: a hook changes control
 * flow only by handling the routine (cyc_hooks.h).
 *
 * Isolated calls. Between cyc_mod_isolate_begin() and cyc_mod_isolate_end()
 * the machine is a scratch copy: the mod may poke RAM and call the program's
 * own routines with cyc_mod_call(), which JSRs to a routine with the given
 * registers and runs recompiled code, RAM views or the interpreter - whatever
 * would run there - until that routine returns. No clock runs meanwhile: no
 * PPU dot, APU or mapper clock, DMA, interrupt or disk activity, so a routine
 * that computes from memory (a level decoder, an object's movement) runs as it
 * would in the game, while one that waits for the hardware runs out of its
 * cycle budget and fails. cyc_mod_isolate_end() then restores everything the
 * calls and pokes changed - CPU, RAM, PRG/work RAM, CHR RAM, PPU, APU, mapper
 * and FDS drive state, compiled-view validity - bit for bit, so the game's
 * time line is exactly as if nothing ran. Hook sites do not fire and device
 * events are not recorded inside (the ring keeps a MOD_CALL summary per
 * routine per frame, and a MOD_FAIL event for a call that did not return).
 * Scopes do not nest.
 *
 * Committed calls. cyc_mod_call_commit() (outside a scope) runs a routine the
 * same way and then makes its memory effects real: every byte of CPU RAM and
 * PRG / work RAM it changed is stored into the running machine (through the
 * write watch, as its own stores would have been), and the registers it
 * returned with become the CPU's. It takes no guest time - the routine is
 * replaced by its result - so it is only for a hook site the mod handles
 * (cyc_hooks.h) whose original work the mod still wants done: the routine
 * must talk to memory only, and a call that stores to a device register is
 * refused (nothing committed), since its device effects would be lost.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint8_t cyc_mod_peek(uint16_t addr);
bool    cyc_mod_peek_ok(uint16_t addr, uint8_t *value);
bool    cyc_mod_poke(uint16_t addr, uint8_t value);

/* ---- ROM read substitution (Game Genie / code-patching cheats) ----
 *
 * A Game Genie code changes the VALUE the CPU reads at an address, which is how
 * it patches a game's own code without rewriting the image. Both CPU read paths
 * consult this: hw_bus_read() for a byte the recompiler left computed at run
 * time, and hw_read_rom() for one it folded to a constant, so one override
 * applies whichever way the address happens to be read.
 *
 * This substitutes on the value the bus delivers, and cannot reach what the
 * recompiler already turned into C: an opcode is a goto and an address operand
 * is a compile-time constant (recompiler/src/cyc_codegen.c). Immediates and
 * data operands are read at run time, so those are what it can change.
 *
 * Host policy, not machine state: overrides are not serialized, and the host
 * tears them down with cyc_mod_clear_rom_read_overrides(). Empty (NULL) unless
 * a game sets one, so every other title pays a load and a branch per ROM read. */
typedef struct {
    uint16_t addr;   /* $8000-$FFFF */
    uint8_t  value;
    uint8_t  compare, qualified;
    uint32_t prg_offset;
} CycModReadOverride;
extern const CycModReadOverride *cyc_mod_rom_read_overrides;
unsigned cyc_mod_rom_read_override_count(void);
/* Adds or replaces the override for addr. False when addr is not ROM, or the
 * table is full (count tells you how full; CYC_MOD_READ_OVERRIDES_MAX). */
bool cyc_mod_set_rom_read_override(uint16_t addr, uint8_t value);
/* Match the mapped physical PRG offset AND original value. Bank switching
 * cannot accidentally apply the cheat to another bank at the same address.
 * May be registered before loading a ROM (launcher activation); when a ROM is
 * already loaded, an out-of-range or mismatching request is refused. */
bool cyc_mod_set_prg_read_override(uint32_t offset, uint8_t compare, uint8_t value);
/* Drop one qualified override (a mod whose policy applies only while a state lasts removes it when
 * the state ends, so the table - and the ROM-read slow path - is empty again). False if absent. */
bool cyc_mod_remove_prg_read_override(uint32_t offset);
void cyc_mod_clear_rom_read_overrides(void);

/* Optional trusted content tools. An escaped writable PRG pointer prevents
 * guarded native ROM admission until another image is loaded. A missing
 * native view is reported before interpreting modified ROM. Qualified
 * SNROM SRAM views remain eligible because they validate physical RAM bytes
 * and never fold external ROM data. Image files on disk are never changed. */
uint8_t *cyc_mod_prg_data_rw(size_t *size);
/* Replace a geometry-preserving PRG+CHR-ROM payload atomically after its
 * package verification. CHR RAM is retained. Native PRG guards admit
 * exact-byte validated chunks; escaped writable pointers remain excluded.
 * Refused for FDS, incomplete payloads and isolated calls. */
bool cyc_mod_apply_cart_payload(const uint8_t *payload, size_t size);
/* Validate the complete current image before replacing any byte. A different
 * earlier overlay is a conflict, not permission to overwrite its changes. */
bool cyc_mod_apply_cart_payload_guarded(const uint8_t *expected,
                                      const uint8_t *payload, size_t size);
/* Data-only variant: transactionally refuses any changed PRG opcode or operand
 * used by ANY generated view. Accepted changes retain native dispatch; folded
 * ROM reads then fetch the mapped image. Does not undo prior writable-PRG use. */
bool cyc_mod_apply_cart_data_payload(const uint8_t *payload, size_t size);
/* Copy the loaded physical PRG + CHR-ROM without changing dispatch policy.
 * Returns the required size; copies only when capacity is sufficient. */
size_t cyc_mod_copy_cart_payload(uint8_t *out, size_t capacity);
/* Mapped CHR RAM only; for a finished tile transfer, outside isolated calls. */
bool cyc_mod_chr_poke(uint16_t ppu_addr, uint8_t value);
/* Audio-only channel mute (bit 0 pulse 1, 1 pulse 2, 2 triangle, 3 noise, 4 DMC): the mix drops those channels, the
 * APU's state, timing and the machine hashes are untouched.  A mod that plays a sound of its own on a channel takes it
 * for the sound's duration and passes 0 to give it back.  Host policy: not saved in states. */
void cyc_mod_set_apu_audio_mute(uint8_t mask);
/* Trusted physical CIRAM upload, for a native room handoff completed outside
 * guest time. Offset is into cyc_ppu_ciram(), NOT a mirrored PPU address.
 * Caller owns mirroring/nametable layout. Refused in isolation, on NULL input
 * or outside physical CIRAM. Atomic validation; no clock or register effects. */
bool cyc_mod_ciram_upload(size_t offset, const uint8_t *bytes, size_t size);
/* CPU writes to $2006 (completed address) and $2007 (address/value before the
 * write). Optional content-tool callback; suppressed during isolated calls.
 * The hook is host policy and is not serialized as machine state. */
typedef void (*CycModPpuWriteHook)(unsigned reg, uint16_t addr, uint8_t value, unsigned increment);
void cyc_mod_set_ppu_write_hook(CycModPpuWriteHook hook);

typedef struct {
    uint8_t  a, x, y, s, p;     /* p: N V - B D I Z C as pushed (B and bit 5 ignored on set) */
    uint16_t pc;                /* read only */
} CycModRegs;
void cyc_mod_regs(CycModRegs *out);
void cyc_mod_set_regs(const CycModRegs *in);

bool cyc_mod_isolate_begin(void);
bool cyc_mod_isolated(void);

/* A trusted memory-only replacement inside an isolated call. Readiness closes
 * pending native work, verifies every code byte in driven CPU RAM or qualified
 * fixed SRAM, and refuses read/return observers, intervening hooks or an
 * insufficient call budget. The caller must make only write-watched RAM
 * changes until resume, on this thread, without another CPU/device operation.
 * cycles includes the final original driven read; resume publishes that read
 * through the ordinary bus and continues at an original instruction boundary.
 * A false readiness result leaves the original routine available. */
typedef struct {
    uint16_t addr;
    const uint8_t *bytes;
    size_t size;
} CycModCodeRegion;
bool cyc_mod_isolated_job_ready(const CycModCodeRegion *regions, size_t count,
                                uint64_t cycles);
void cyc_mod_isolated_job_resume(uint64_t cycles, uint16_t last_read,
                                 uint16_t resume_pc);
/* JSR `routine` with A, X, Y, S and P from *regs (S is where the return
 * address is pushed), run it until it returns, and give back the registers it
 * returned with. False when it did not return within the budget
 * (cyc_mod_set_call_budget, CPU cycles; default 2,000,000), jammed, or
 * returned past the caller's frame, or reached modified ROM without native
 * coverage. Ending the scope restores the scratch machine after failure.
 * Re-entry from an explicitly allowed hook shares the enclosing call's
 * remaining cycle budget; it cannot reset it. A fresh call after the
 * enclosing call returns has its own complete budget. */
bool cyc_mod_call(uint16_t routine, CycModRegs *regs);
void cyc_mod_isolate_end(void);
void cyc_mod_set_call_budget(uint64_t cycles);
/* Optional trusted routine observation. Defaults: no return observer and no
 * hooks in isolated scopes. Enable isolated hooks explicitly AFTER begin;
 * scope end resets the permission. The game's callbacks must keep their own
 * speculative presentation/simulation state separate from live state. */
void cyc_mod_set_return_hook(void (*hook)(void));
/* Pure observation of an isolated routine's 2A03 register writes. Cycle is
 * relative to the current outer call. No gameplay clocks run; scope end
 * clears the observer. Never mutate/reenter the machine from the callback. */
typedef void (*CycModApuWriteHook)(uint16_t addr,uint8_t value,uint64_t cycle);
extern CycModApuWriteHook cyc_mod_apu_write_hook;
bool cyc_mod_set_apu_write_hook(CycModApuWriteHook hook);
/* CPU adapter installed above: commits native device time before invoking
 * the trusted game callback. Other external RTS observers retain fallback. */
void cyc_mod_return_observer(void);
/* Pure, optional RAM operand verdict at the actual instruction PC. Physical
 * RAM, bus values and clocks are untouched. The callback must not mutate the
 * machine or reenter guest execution. NULL restores unmodified reads. */
void cyc_mod_set_ram_read_hook(uint8_t (*hook)(uint16_t pc, uint16_t addr, uint8_t value));
/* Paired trusted operand storage, including RMW reads and both writes. A true
 * writer handles the store in mod-owned state; physical RAM is unchanged.
 * Bus timing, open bus, instruction fetches and DMA remain physical. The mod
 * owns validation and serialization of its storage and isolated-call effects.
 * Install both callbacks or clear both. Refuses a partial pair without mutation.
 * Callbacks must not reenter guest execution. Legacy read-only hooks clear the
 * paired writer, retaining their original read-only/RMW-excluded contract. */
bool cyc_mod_set_ram_view(uint8_t (*read)(uint16_t,uint16_t,uint8_t),
                          bool (*write)(uint16_t,uint16_t,uint8_t));
/* Physical cartridge PRG offset for an ordinary ROM address, SIZE_MAX otherwise.
 * A pure mapping query; RAM/open mappings and FDS never impersonate ROM. */
size_t cyc_mod_prg_offset(uint16_t address);
void cyc_mod_allow_isolated_hooks(bool allow);
bool cyc_mod_call_commit_hooked(uint16_t routine, CycModRegs *regs);
bool cyc_mod_call_commit(uint16_t routine, CycModRegs *regs);

typedef struct {
    uint64_t scopes, calls, failures, cycles;
} CycModStats;
void cyc_mod_stats(CycModStats *out);

/* Host: end of frame (the ring's MOD_CALL summaries). */
void cyc_mod_frame_end(void);

#ifdef __cplusplus
}
#endif
