#ifndef NESRECOMP_PPU_IMPLEMENTATION_H
#define NESRECOMP_PPU_IMPLEMENTATION_H

/* Fixed by the build, never by an environment variable or player setting.
 * With nothing configured the native picture service is selected (its
 * counted fallback is the HLE dot machine); defining NESRECOMP_PPU_HLE or
 * NESRECOMP_PPU_FRAME selects a dot machine instead. */
#ifndef NESRECOMP_PPU_NATIVE
#if defined(NESRECOMP_PPU_HLE) || defined(NESRECOMP_PPU_FRAME)
#define NESRECOMP_PPU_NATIVE 0
#else
#define NESRECOMP_PPU_NATIVE 1
#endif
#endif
#ifndef NESRECOMP_PPU_HLE
#define NESRECOMP_PPU_HLE 1
#endif
#if NESRECOMP_PPU_HLE != 0 && NESRECOMP_PPU_HLE != 1
#error "NESRECOMP_PPU_HLE must be 0 (LLE) or 1 (HLE)"
#endif
/* FRAME owns picture production and mapper deadlines. It is a separate,
 * experimental build profile, never a player setting or per-match switch. */
#ifndef NESRECOMP_PPU_FRAME
#define NESRECOMP_PPU_FRAME 0
#endif
#if NESRECOMP_PPU_FRAME != 0 && NESRECOMP_PPU_FRAME != 1
#error "NESRECOMP_PPU_FRAME must be 0 or 1"
#endif
/* NATIVE is the native picture service (hw_ppu_native.inc): no per-dot clock;
 * CPU-visible PPU behavior comes from timestamps and the picture from spans
 * rasterized at catch-up points. The HLE dot machine stays compiled as the
 * counted fallback for cartridges or modes the service does not serve. */
#if NESRECOMP_PPU_NATIVE != 0 && NESRECOMP_PPU_NATIVE != 1
#error "NESRECOMP_PPU_NATIVE must be 0 or 1"
#endif
#if NESRECOMP_PPU_NATIVE && NESRECOMP_PPU_FRAME
#error "NESRECOMP_PPU_NATIVE and NESRECOMP_PPU_FRAME are separate build selections"
#endif
/* ppu_hle_kernel.h selects SSE2 only for the x86-64 ABI and supplies the
 * same scalar interface elsewhere. HLE must not reject a portable host. */
#endif
