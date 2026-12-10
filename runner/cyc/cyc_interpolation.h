/* Optional 2D presentation over completed, owned snapshots. The existing
 * CycHostExtras display scheduler owns time; none of this API runs the guest.
 * Capture calls belong to the frame owner, present/phase to the window owner.
 * A title declares INTERPOLATION only after supplying its scene capture. */
#pragma once
#include "cyc_host_extras.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CYC_INTERPOLATION_MARGIN 64
enum { CYC_INTERPOLATION_BEHIND = 1 };
void cyc_interpolation_attach(CycHostExtras *host);
int cyc_interpolation_enabled(void);
void cyc_interpolation_window(void *window);
int cyc_interpolation_json(char *out,int capacity);
bool cyc_interpolation_option(const char *value);
void cyc_interpolation_reset(void);
void cyc_interpolation_frame_begin(void);
void cyc_interpolation_scene(uint64_t identity);
/* Up to two independent views, each with its own world camera and clipping.
 * painter_order=true means successive sprites paint over previous ones;
 * false preserves NES front-to-back pixel claims, including hidden sprites. */
int cyc_interpolation_view(int index,int canvas_x,int width,int camera,bool painter_order);
uint32_t *cyc_interpolation_background(int view,uint8_t **opaque,int *stride);
void cyc_interpolation_sprite(int view,uint64_t source,int root_x,int root_y,
    int x,int y,const uint32_t pixels[64],unsigned flags);
/* Snapshot only the pixels an overlay changes; it stays fixed on screen. */
void cyc_interpolation_overlay_begin(int view,const uint32_t *pixels);
void cyc_interpolation_overlay_end(int view,const uint32_t *pixels);
void cyc_interpolation_complete(const uint32_t *pixels,int width,int height);
#ifdef __cplusplus
}
#endif
