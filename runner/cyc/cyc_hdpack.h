/* Optional HD texture presentation. Observes the real PPU's fetch and pixel
 * pipeline; never reads the PPU bus or advances the guest machine. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "hdpack_jobs.h"
void cyc_hdpack_config(int enabled,const char *directory);
void cyc_hdpack_power_on(void);
void cyc_hdpack_bg_fetch(uint16_t address,uint8_t value,bool high);
void cyc_hdpack_bg_reload(void);
void cyc_hdpack_bg_shift(void);
/* Sprite pattern fetches of the reference dot machine; in_range is false for a
 * slot evaluation left empty. */
void cyc_hdpack_sprite_fetch(unsigned slot,uint16_t address,uint8_t value,bool high,unsigned attr,bool in_range);
/* A composed sprite row: begin, then each selected sprite. */
void cyc_hdpack_sprite_rows_begin(void);
void cyc_hdpack_sprite_row(unsigned slot,uint16_t address,uint8_t lo,uint8_t hi,unsigned attr,unsigned x);
void cyc_hdpack_sprite_shift(unsigned slot);
void cyc_hdpack_clock(void);
/* Visible line y begins (dot 1): the scroll its background layers follow. */
void cyc_hdpack_line(unsigned y);
/* The pixel at ppu.scanline/ppu.dot: its background tile and every sprite whose
 * cell covers it. The row form reads the composed row; sprites is false where
 * the PPU shows none. */
void cyc_hdpack_pixel(unsigned bg_color,unsigned bg_palette);
void cyc_hdpack_row_pixel(unsigned bg_color,unsigned bg_palette,bool sprites);
void cyc_hdpack_blank(uint8_t backdrop);
void cyc_hdpack_output(int x,int y);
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
