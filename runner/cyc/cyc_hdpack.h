/* Optional HD texture presentation. Observes the real PPU's fetch and pixel
 * pipeline; never reads the PPU bus or advances the guest machine. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hdpack.h"
void cyc_hdpack_config(int enabled,const char *directory);
void cyc_hdpack_power_on(void);
/* The recorder's hooks, called for every dot: nothing but a test without a pack. */
#define HD_HOOK(name, declared, passed) \
    void cyc_hdpack_record_##name declared; \
    static inline void cyc_hdpack_##name declared { if(hdpack_recording())cyc_hdpack_record_##name passed; }
HD_HOOK(bg_fetch,(uint16_t address,uint8_t value,bool high),(address,value,high))
HD_HOOK(bg_reload,(void),())
HD_HOOK(bg_shift,(void),())
/* Sprite pattern fetches of the reference dot machine; in_range is false for a
 * slot evaluation left empty. */
HD_HOOK(sprite_fetch,(unsigned slot,uint16_t address,uint8_t value,bool high,unsigned attr,bool in_range),
        (slot,address,value,high,attr,in_range))
/* A composed sprite row: begin, then each selected sprite. */
HD_HOOK(sprite_rows_begin,(void),())
HD_HOOK(sprite_row,(unsigned slot,uint16_t address,uint8_t lo,uint8_t hi,unsigned attr,unsigned x),
        (slot,address,lo,hi,attr,x))
/* The line's sprites are complete: a pack that lifts the PPU's limit adds the
 * others in range. They are drawn, never seen by the guest. */
HD_HOOK(sprites_past_limit,(unsigned line),(line))
HD_HOOK(sprite_shift,(unsigned slots),(slots))   /* one bit a unit */
HD_HOOK(clock,(void),())
/* Visible line y begins (dot 1): the scroll its background layers follow. */
HD_HOOK(line,(unsigned y),(y))
/* The pixel at ppu.scanline/ppu.dot: its background tile and every sprite whose
 * cell covers it. The row form reads the composed row; sprites is false where
 * the PPU shows none. */
HD_HOOK(pixel,(unsigned bg_color,unsigned bg_palette),(bg_color,bg_palette))
HD_HOOK(row_pixel,(unsigned bg_color,unsigned bg_palette,bool sprites),(bg_color,bg_palette,sprites))
HD_HOOK(blank,(uint8_t backdrop),(backdrop))
HD_HOOK(output,(int x,int y),(x,y))
#undef HD_HOOK
const uint32_t *cyc_hdpack_present(const uint32_t *native,int *width,int *height);
/* Borrowed immutable frame, held until the next preparation/reset. Does not
 * allocate or draw an enhanced framebuffer. */
const HdJobFrame *cyc_hdpack_jobs(const uint32_t *native);
/* Fixed native-size enhanced preview for state thumbnails, at any GPU scale. */
const uint32_t *cyc_hdpack_thumbnail(const uint32_t *native);
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
bool cyc_hdpack_mod_prepare(void);
const uint32_t *cyc_hdpack_mod_present(int *width,int *height);
#endif
