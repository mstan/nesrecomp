#include "cyc_interpolation.h"
#include "cyc_render.h"
#include "cyc_video.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifdef CYC_WITH_SDL
#include <SDL.h>
#endif
#if NESRECOMP_ENABLE_MODS && CYC_ENGINE_INTERPOLATION
#include "mod_runtime.h"
#endif

enum { HEIGHT=240, VIEWS=2, SPRITES=1024 };
typedef struct {
    uint64_t source;
    int root_x,root_y,x,y;
    unsigned flags;
    uint32_t pixels[64];
} Sprite;
typedef struct {
    int x,width,camera,count,painter;
    size_t capacity;
    uint32_t *background,*overlay,*before;
    uint8_t *opaque;
    Sprite sprites[SPRITES];
} View;
typedef struct {
    uint64_t scene;
    int width,views,valid,failed;
    size_t capacity;
    uint32_t *fallback;
    View view[VIEWS];
} Frame;
static Frame s_frames[3];
static int s_old=0,s_new=1,s_work=2,s_enabled,s_rate=120;
static int s_match_display;
static uint64_t s_captures,s_fractional;
static CycHostExtras *s_host;
static const uint32_t *(*s_original_present)(void *,int *,int *);
static void *s_original_ctx;
static double s_phase;
static uint32_t *s_output;
static uint8_t *s_claim;
static size_t s_output_capacity;
#ifdef CYC_WITH_SDL
static SDL_mutex *s_lock;
static void lock(void) { if(s_lock)SDL_LockMutex(s_lock); }
static void unlock(void) { if(s_lock)SDL_UnlockMutex(s_lock); }
#else
static void lock(void) {}
static void unlock(void) {}
#endif

int cyc_interpolation_enabled(void) { return s_enabled; }
static void host_mode(void) {
    if(s_host) {
        s_host->present_rate=s_enabled?(unsigned)s_rate:0;
        s_host->present_from_snapshot=s_enabled!=0;
    }
}
void cyc_interpolation_reset(void) {
    lock();
    for(int i=0;i<3;i++)s_frames[i].valid=0;
    s_phase=0;
    unlock();
}
bool cyc_interpolation_option(const char *value) {
    if(!value)return false;
    int rate=0;
    if(!strcmp(value,"display")) {
        rate=120;
#ifdef CYC_WITH_SDL
        SDL_DisplayMode mode;
        if(SDL_GetCurrentDisplayMode(0,&mode)==0 && mode.refresh_rate>0)rate=mode.refresh_rate;
#endif
        if(rate<60)rate=60;if(rate>360)rate=360;
    } else if(strcmp(value,"off")) {
        char *end;long n=strtol(value,&end,10);
        if(*end || n<60 || n>360)return false;
        rate=(int)n;
    }
    s_match_display=!strcmp(value,"display");
    s_enabled=rate!=0;s_rate=rate;cyc_interpolation_reset();host_mode();return true;
}
void cyc_interpolation_window(void *window) {
#ifdef CYC_WITH_SDL
    if(s_enabled && s_match_display && window) {
        int display=SDL_GetWindowDisplayIndex((SDL_Window *)window);SDL_DisplayMode mode;
        if(display>=0 && SDL_GetCurrentDisplayMode(display,&mode)==0 && mode.refresh_rate>0) {
            int rate=mode.refresh_rate;if(rate<60)rate=60;if(rate>360)rate=360;
            if(rate!=s_rate){s_rate=rate;host_mode();}
        }
    }
#else
    (void)window;
#endif
}
int cyc_interpolation_json(char *out,int capacity) {
    const Frame *f=&s_frames[s_new];
    return snprintf(out,capacity,"\"enabled\":%s,\"target_fps\":%d,\"snapshots\":%llu,\"fractional_presents\":%llu,\"views\":%d,\"scene_ready\":%s",
        s_enabled?"true":"false",s_rate,(unsigned long long)s_captures,(unsigned long long)s_fractional,f->views,f->valid?"true":"false");
}
void cyc_interpolation_frame_begin(void) {
    Frame *f=&s_frames[s_work];
    f->views=f->valid=f->failed=0;f->scene=0;
    for(int i=0;i<VIEWS;i++)f->view[i].count=0;
}
void cyc_interpolation_scene(uint64_t identity) {
    if(!s_enabled)return;
    Frame *f=&s_frames[s_work];f->scene=identity;f->views=f->failed=0;
    for(int i=0;i<VIEWS;i++)f->view[i].count=0;
}
int cyc_interpolation_view(int index,int canvas_x,int width,int camera,bool painter) {
    if(!s_enabled || index<0 || index>=VIEWS || width<1 || width>CYC_VIDEO_MAX_WIDTH ||
       canvas_x<0 || canvas_x>CYC_VIDEO_MAX_WIDTH-width)return -1;
    View *v=&s_frames[s_work].view[index];
    size_t n=(size_t)(width+2*CYC_INTERPOLATION_MARGIN)*HEIGHT;
    if(n>v->capacity) {
        /* Allocate as one transaction: a failed optional capture never leaves
         * a partly resized snapshot available to the presentation thread. */
        uint32_t *bg=calloc(n,sizeof *bg),*ov=calloc(n,sizeof *ov),*before=calloc(n,sizeof *before);
        uint8_t *op=calloc(n,1);
        if(!bg || !ov || !before || !op) {free(bg);free(ov);free(before);free(op);s_frames[s_work].failed=1;return -1;}
        free(v->background);free(v->overlay);free(v->before);free(v->opaque);
        v->background=bg;v->overlay=ov;v->before=before;v->opaque=op;v->capacity=n;
    }
    v->x=canvas_x;v->width=width;v->camera=camera;v->count=0;v->painter=painter;
    memset(v->overlay,0,(size_t)width*HEIGHT*sizeof *v->overlay);
    if(index+1>s_frames[s_work].views)s_frames[s_work].views=index+1;
    return index;
}
uint32_t *cyc_interpolation_background(int view,uint8_t **opaque,int *stride) {
    if(view<0 || view>=s_frames[s_work].views)return NULL;
    View *v=&s_frames[s_work].view[view];*opaque=v->opaque;
    *stride=v->width+2*CYC_INTERPOLATION_MARGIN;return v->background;
}
void cyc_interpolation_sprite(int view,uint64_t source,int rx,int ry,int x,int y,const uint32_t pixels[64],unsigned flags) {
    if(view<0 || view>=s_frames[s_work].views)return;
    View *v=&s_frames[s_work].view[view];
    if(v->count>=SPRITES) {s_frames[s_work].failed=1;return;}
    Sprite *p=&v->sprites[v->count++];p->source=source;p->root_x=rx;p->root_y=ry;
    p->x=x;p->y=y;p->flags=flags;memcpy(p->pixels,pixels,sizeof p->pixels);
}
void cyc_interpolation_overlay_begin(int view,const uint32_t *pixels) {
    if(view>=0 && view<s_frames[s_work].views) {
        View *v=&s_frames[s_work].view[view];memcpy(v->before,pixels,(size_t)v->width*HEIGHT*sizeof *pixels);
    }
}
void cyc_interpolation_overlay_end(int view,const uint32_t *pixels) {
    if(view>=0 && view<s_frames[s_work].views) {
        View *v=&s_frames[s_work].view[view];
        for(size_t i=0;i<(size_t)v->width*HEIGHT;i++)if(v->before[i]!=pixels[i])v->overlay[i]=pixels[i];
    }
}
void cyc_interpolation_complete(const uint32_t *pixels,int width,int height) {
    if(!s_enabled || !pixels || height!=HEIGHT || width<1 || width>CYC_VIDEO_MAX_WIDTH)return;
    Frame *f=&s_frames[s_work];size_t n=(size_t)width*height;
    if(n>f->capacity) {
        uint32_t *next=realloc(f->fallback,n*sizeof *next);if(!next)return;
        f->fallback=next;f->capacity=n;
    }
    memcpy(f->fallback,pixels,n*sizeof *pixels);f->width=width;f->valid=f->views>0 && !f->failed;
    for(int i=0;i<f->views;i++)if(f->view[i].x+f->view[i].width>width)f->valid=0;
    s_captures++;
    /* The producer writes only the third slot. Publishing waits for the old
     * pair's reader; no slot can be recycled during an in-between draw. */
    lock();int released=s_old;s_old=s_new;s_new=s_work;s_work=released;s_phase=0;unlock();
}
static int lerp(int a,int b,double phase) { double v=a+(b-a)*phase;return (int)(v<0?v-0.5:v+0.5); }
static const Sprite *previous_root(const View *v,uint64_t id) {
    if(!id)return NULL;
    const Sprite *found=NULL;
    for(int i=0;i<v->count;i++)if(v->sprites[i].source==id) {
        const Sprite *p=&v->sprites[i];
        if(found && (found->root_x!=p->root_x || found->root_y!=p->root_y))return NULL;
        found=p;
    }
    return found;
}
static const uint32_t *present(void *ctx,int *width,int *height) {
    (void)ctx;
    if(!s_enabled)return s_original_present?s_original_present(s_original_ctx,width,height):cyc_render_present(width,height);
    static uint32_t black[256*HEIGHT];
    lock();
    const Frame *b=&s_frames[s_new],*a=&s_frames[s_old];
    *width=b->width?b->width:256;*height=HEIGHT;
    const uint32_t *result=b->fallback?b->fallback:black;
    size_t n=(size_t)*width*HEIGHT;
    if(n>s_output_capacity) {
        uint32_t *out=malloc(n*sizeof *out);uint8_t *claim=malloc(n);
        if(!out || !claim) {free(out);free(claim);unlock();return result;}
        free(s_output);free(s_claim);s_output=out;s_claim=claim;s_output_capacity=n;
    }
    int pair=a->valid && b->valid && a->width==b->width && a->scene==b->scene && a->views==b->views;
    for(int i=0;pair && i<b->views;i++) {
        const View *p=&a->view[i],*q=&b->view[i];
        if(p->x!=q->x || p->width!=q->width || abs(p->camera-q->camera)>48)pair=0;
    }
    if(pair) {
        if(s_phase>0 && s_phase<1)s_fractional++;
        memcpy(s_output,b->fallback,n*sizeof *s_output);memset(s_claim,0,n);
        for(int i=0;i<b->views;i++) {
            const View *q=&b->view[i],*p=&a->view[i];
            int camera=lerp(p->camera,q->camera,s_phase),stride=q->width+2*CYC_INTERPOLATION_MARGIN;
            int offset=CYC_INTERPOLATION_MARGIN+camera-q->camera;
            for(int y=0;y<HEIGHT;y++)memcpy(s_output+y*b->width+q->x,q->background+y*stride+offset,(size_t)q->width*sizeof(uint32_t));
            for(int k=0;k<q->count;k++) {
                const Sprite *s=&q->sprites[k],*old=previous_root(q,s->source)?previous_root(p,s->source):NULL;
                int x=s->x,y=s->y;
                if(s->source) {
                    x-=camera-q->camera;
                    if(old && abs(old->root_x-s->root_x)<=48 && abs(old->root_y-s->root_y)<=48) {
                        x+=lerp(old->root_x,s->root_x,s_phase)-s->root_x;
                        y+=lerp(old->root_y,s->root_y,s_phase)-s->root_y;
                    }
                }
                for(int yy=0;yy<8;yy++)for(int xx=0;xx<8;xx++) {
                    int dx=x+xx,dy=y+yy;uint32_t color=s->pixels[yy*8+xx];
                    if(!(color>>24) || dx<0 || dx>=q->width || dy<0 || dy>=HEIGHT)continue;
                    size_t at=(size_t)dy*b->width+q->x+dx;
                    if(!q->painter && s_claim[at])continue;
                    s_claim[at]=1;
                    if((s->flags&CYC_INTERPOLATION_BEHIND) && q->opaque[dy*stride+offset+dx])continue;
                    s_output[at]=color;
                }
            }
            for(int y=0;y<HEIGHT;y++)for(int x=0;x<q->width;x++) {
                uint32_t color=q->overlay[y*q->width+x];if(color>>24)s_output[y*b->width+q->x+x]=color;
            }
        }
        if(b->views==2)for(int y=0;y<HEIGHT;y++)s_output[y*b->width+b->width/2]=0xFF000000u;
        result=s_output;
    }
    unlock();return result;
}
static void phase(void *ctx,double value) { (void)ctx;lock();s_phase=value<0?0:value>1?1:value;unlock(); }
void cyc_interpolation_attach(CycHostExtras *host) {
    if(!host)return;
#ifdef CYC_WITH_SDL
    if(!s_lock)s_lock=SDL_CreateMutex();
    if(!s_lock) {s_enabled=0;return;}
#endif
    s_host=host;s_original_present=host->present;s_original_ctx=host->ctx;
    host->present=present;host->present_phase=phase;host_mode();
}
#if NESRECOMP_ENABLE_MODS && CYC_ENGINE_INTERPOLATION
static void reset_mod(void) {cyc_interpolation_option("off");}
static void activate_mod(void) {
    char mode[24]="display",rate[24]="120";
    nes_mod_option_value("nesrecomp.interpolation","interpolation","mode",mode,sizeof mode);
    nes_mod_option_value("nesrecomp.interpolation","interpolation","rate",rate,sizeof rate);
    if(!cyc_interpolation_option(!strcmp(mode,"custom")?rate:"display"))
        fprintf(stderr,"[Mods] Invalid interpolation rate\n");
}
NES_MOD_CONSTRUCTOR(register_engine_interpolation) {
    if(!nes_mod_register_reset_callback(reset_mod) || !nes_mod_register_activation_plugin("nesrecomp.interpolation",activate_mod))
        fprintf(stderr,"[Mods] Failed to register High Refresh Rate\n");
}
#endif
