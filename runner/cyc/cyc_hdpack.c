#include "cyc_hdpack.h"
#ifndef NESRECOMP_CYCLE_HDPACK_MODS
#include "cyc_presentation.h"
#endif
#include "cyc_core.h"
#include "cyc_render.h"
#include "cyc_mod.h"
#include "hw_internal.h"
#include "hdpack.h"
#include "hdpack_audio.h"
#include "mod_runtime.h"
#include "mod_savestate.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "cyc_hdpack_state.inc"
static uint32_t *upscaled;
static size_t upscaled_capacity;
static uint64_t presented_generation;
static const HdJobFrame *prepared_jobs;
static uint64_t jobs_generation,jobs_epoch,thumbnail_serial;
static uint32_t thumbnail[256*240];
static void release_jobs(void) {
    hdpack_jobs_release(prepared_jobs);prepared_jobs=NULL;
    thumbnail_serial=UINT64_MAX;
}
#ifndef NESRECOMP_CYCLE_HDPACK_MODS
static bool configured;

void cyc_hdpack_config(int enabled,const char *directory) {
    configured=true;g_nes_config.hdpack_enabled=enabled!=0;
    snprintf(g_nes_config.hdpack_dir,sizeof g_nes_config.hdpack_dir,"%s",directory?directory:"");
}
void cyc_hdpack_power_on(void) {
    presentation_valid=false;++presentation_epoch;release_jobs();
    memset(&pipeline,0,sizeof pipeline);memset(recorded,0,sizeof recorded);
    if(!configured)cyc_hdpack_config(1,"");
    hdpack_load_from_config(hw_cart.chr_ram!=0,256);
}
#else
/* The pack itself is loaded before power-on (cyc_hdpack_mod_prepare reads the
 * committed nes_mod_hd_pack()). Online play runs it too: peers agree on the
 * committed mod set, the pack's content included (nes_netplay "mods" key). */
static void activate_hd_pack(void) {
    const NESModHdPack *pack=nes_mod_hd_pack();
    fprintf(stderr,"[Mods] HD pack plugin active: %s\n",pack&&pack->directory?pack->directory:"(no pack committed)");
}
NES_MOD_CONSTRUCTOR(register_hd_pack_plugin) {
    nes_mod_register_activation_plugin("nesrecomp.hd-pack",activate_hd_pack);
}
bool cyc_hdpack_mod_prepare(void) {
    presentation_valid=false;++presentation_epoch;release_jobs();
    const NESModHdPack *pack=nes_mod_hd_pack();
    memset(&pipeline,0,sizeof pipeline);memset(recorded,0,sizeof recorded);
    memset(fingerprint,0,sizeof fingerprint);hdpack_unload();
    if(pack) {
        if(hdpack_load(pack->directory,hw_cart.chr_ram!=0,256)) {
            fprintf(stderr,"[Mods] Selected HD pack could not be loaded\n");return false;
        }
        if(pack->patched_payload &&
           !cyc_mod_apply_cart_payload_guarded(pack->original_payload,
                                             pack->patched_payload,pack->payload_size)) {
            hdpack_unload();
            fprintf(stderr,"[Mods] HD overlay conflicts with the loaded cartridge\n");
            return false;
        }
        memcpy(fingerprint,pack->fingerprint,sizeof fingerprint);
    }
    nes_mod_lock_hd_pack();
    return true;
}
const uint32_t *cyc_hdpack_mod_present(int *width,int *height) {
    if(!hdpack_active())return NULL;
    return cyc_hdpack_present(cyc_frame_argb(),width,height);
}
#endif
static void fetch_tile(HdFetchedTile *tile,uint16_t address,uint8_t value,bool high) {
    unsigned row=address&7;
    if(!high) {
        memset(tile,0,sizeof(*tile));tile->valid=1;tile->row=(uint8_t)row;
        uint16_t base=address&0x1ff0;
        tile->index=hw_cart.chr_ram?-1:(int32_t)(hw_cart_chr_index(base)/16);
        for(unsigned j=0;j<16;j++)tile->bytes[j]=cyc_render_chr((uint16_t)(base+j));
    }
    /* Preserve the two bytes actually latched even if CHR changed between
     * pattern fetches. Other tile rows are a content key, not guest reads. */
    tile->bytes[row+(high?8:0)]=value;
}
void cyc_hdpack_bg_fetch(uint16_t address,uint8_t value,bool high) {
    if(hdpack_recording())fetch_tile(&pipeline.bg_fetch,address,value,high);
}
void cyc_hdpack_bg_reload(void) {
    if(!hdpack_recording())return;
    for(unsigned i=0;i<8;i++){pipeline.bg[i]=pipeline.bg_fetch;pipeline.bg[i].x=(uint8_t)(7-i);}
}
void cyc_hdpack_bg_shift(void) {
    if(!hdpack_recording())return;
    for(unsigned i=15;i;i--)pipeline.bg[i]=pipeline.bg[i-1];
    memset(&pipeline.bg[0],0,sizeof pipeline.bg[0]);
}
void cyc_hdpack_sprite_fetch(unsigned slot,uint16_t address,uint8_t value,bool high) {
    if(!hdpack_recording())return;
    fetch_tile(&pipeline.sprite[slot],address,value,high);
    if(!high)pipeline.sprite_x[slot]=0;
}
void cyc_hdpack_sprite_row(unsigned slot,uint16_t address,uint8_t lo,uint8_t hi,unsigned attr,unsigned x) {
    if(!hdpack_recording())return;
    HdFetchedTile *tile=&pipeline.sprite[slot];
    fetch_tile(tile,address,lo,false);fetch_tile(tile,address+8,hi,true);
    tile->attr=(uint8_t)attr;tile->x=(uint8_t)x;
}
void cyc_hdpack_sprite_shift(unsigned slot) {
    if(hdpack_recording() && pipeline.sprite_x[slot]<8)pipeline.sprite_x[slot]++;
}
void cyc_hdpack_clock(void) {
    if(!hdpack_recording())return;
    pipeline.color[3]=pipeline.color[2];pipeline.color[2]=pipeline.color[1];pipeline.color[1]=pipeline.color[0];
}
static void pixel(unsigned bg_color,unsigned bg_palette,int sprite,unsigned sprite_color,unsigned sx,unsigned attr) {
    if(!hdpack_recording())return;
    HdRecordedPixel *p=&pipeline.color[0];memset(p,0,sizeof(*p));
    p->bg_index=p->sp_index=-1;p->bg_pal[0]=ppu.palette[0];
    const HdFetchedTile *bg=&pipeline.bg[15-ppu.fine_x];
    if(ppu.show_bg && (ppu.dot>8 || ppu.show_bg8) && bg->valid) {
        p->flags=1;p->bg_index=bg->index;memcpy(p->bg_tile,bg->bytes,16);
        p->bg_x=bg->x;p->bg_y=bg->row;p->bg_color=(uint8_t)bg_color;
        for(unsigned j=1;j<4;j++)p->bg_pal[j]=ppu.palette[bg_palette*4+j];
    }
    if(sprite>=0 && pipeline.sprite[sprite].valid && sx<8) {
        const HdFetchedTile *sp=&pipeline.sprite[sprite];
        p->flags|=(uint8_t)(2|((attr&0x40)?4:0)|((attr&0x80)?8:0));
        p->sp_index=sp->index;memcpy(p->sp_tile,sp->bytes,16);
        /* The shared sampler expects the fetched row (already vertically
         * flipped by the PPU); vm flips only pixels within its HD block. */
        p->sp_x=(uint8_t)sx;p->sp_y=sp->row;
        p->sp_color=(uint8_t)sprite_color;
        for(unsigned j=0;j<3;j++)p->sp_pal[j]=ppu.palette[16+(attr&3)*4+j+1];
    }
}
void cyc_hdpack_pixel(unsigned bg_color,unsigned bg_palette,int sprite,unsigned sprite_color) {
    if(!hdpack_recording())return;
    pixel(bg_color,bg_palette,sprite,sprite_color,sprite>=0?pipeline.sprite_x[sprite]:0,sprite>=0?ppu.spr_attr[sprite]:0);
}
void cyc_hdpack_row_pixel(unsigned bg_color,unsigned bg_palette,int sprite,unsigned sprite_color) {
    if(!hdpack_recording())return;
    const HdFetchedTile *sp=sprite>=0?&pipeline.sprite[sprite]:NULL;
    pixel(bg_color,bg_palette,sprite,sprite_color,sp?ppu.dot-1-sp->x:0,sp?sp->attr:0);
}
void cyc_hdpack_blank(uint8_t backdrop) {
    if(!hdpack_recording())return;
    memset(&pipeline.color[0],0,sizeof pipeline.color[0]);pipeline.color[0].bg_pal[0]=backdrop;
}
void cyc_hdpack_output(int x,int y) {
    if(!hdpack_recording())return;
    HdRecordedPixel *p=&recorded[y*256+x];*p=pipeline.color[3];
    unsigned emphasis=ppu.emphasis;
    if(hw_pal())emphasis=(emphasis&4)|((emphasis&1)<<1)|((emphasis&2)>>1);
    p->mask=(uint8_t)(ppu.greyscale|(emphasis<<5));
}

/* Derived row storage is rebuilt after every PPU restore. Owned tile bytes
 * in recorded[] and the retained bg[] prefix already participate in ordinary
 * current-build HD snapshots; no pointer into mutable CHR survives a write. */
static HdRecordedPixel native_row[256];
void cyc_hdpack_native_begin(void) {
    memset(native_row,0,sizeof native_row);
}
void cyc_hdpack_native_tile(uint16_t address,uint8_t lo,uint8_t hi,bool sprite) {
    HdFetchedTile *tile=sprite?&pipeline.sprite[0]:&pipeline.bg_fetch;
    fetch_tile(tile,address,lo,false);fetch_tile(tile,address+8,hi,true);
}
static void native_background(HdRecordedPixel *p,const HdFetchedTile *tile,
                              unsigned x,unsigned palette,unsigned color) {
    p->bg_index=p->sp_index=-1;p->bg_pal[0]=ppu.palette[0];
    if(tile->valid) {
        p->flags=1;p->bg_index=tile->index;memcpy(p->bg_tile,tile->bytes,16);
        p->bg_x=(uint8_t)x;p->bg_y=tile->row;p->bg_color=(uint8_t)color;
        for(unsigned j=1;j<4;++j)p->bg_pal[j]=ppu.palette[palette*4+j];
    }
}
void cyc_hdpack_native_background(unsigned x,unsigned tile_x,unsigned palette,unsigned color,uint8_t backdrop) {
    HdRecordedPixel *p=&native_row[x];
    if(ppu.show_bg && (x>=8 || ppu.show_bg8))
        native_background(p,&pipeline.bg_fetch,tile_x,palette,color);
    else {p->bg_index=p->sp_index=-1;p->bg_pal[0]=backdrop;}
}
void cyc_hdpack_native_sprite(unsigned x,unsigned tile_x,unsigned attr,unsigned color) {
    HdRecordedPixel *p=&native_row[x];const HdFetchedTile *tile=&pipeline.sprite[0];
    p->flags|=(uint8_t)(2|((attr&0x40)?4:0)|((attr&0x80)?8:0));
    p->sp_index=tile->index;memcpy(p->sp_tile,tile->bytes,16);
    p->sp_x=(uint8_t)tile_x;p->sp_y=tile->row;p->sp_color=(uint8_t)color;
    for(unsigned j=0;j<3;++j)p->sp_pal[j]=ppu.palette[16+(attr&3)*4+j+1];
}
void cyc_hdpack_native_hold(unsigned slot,unsigned tile_x) {
    pipeline.bg[slot]=pipeline.bg_fetch;pipeline.bg[slot].x=(uint8_t)tile_x;
}
void cyc_hdpack_native_shift(unsigned count) {
    if(count>=16)memset(pipeline.bg,0,sizeof pipeline.bg);
    else {
        memmove(pipeline.bg,pipeline.bg+count,(16-count)*sizeof pipeline.bg[0]);
        memset(pipeline.bg+16-count,0,count*sizeof pipeline.bg[0]);
    }
}
void cyc_hdpack_native_prefix(unsigned x,unsigned slot,unsigned palette,unsigned color) {
    HdRecordedPixel *p=&native_row[x];memset(p,0,sizeof *p);
    if(ppu.show_bg && (x>=8 || ppu.show_bg8))
        native_background(p,&pipeline.bg[slot],pipeline.bg[slot].x,palette,color);
    else {p->bg_index=p->sp_index=-1;p->bg_pal[0]=ppu.palette[0];}
}
void cyc_hdpack_native_output(unsigned first,unsigned end,unsigned line) {
    uint8_t mask=(uint8_t)(ppu.greyscale|(ppu.emphasis<<5));
    for(unsigned x=first;x<end;++x) {
        recorded[line*256+x]=native_row[x];recorded[line*256+x].mask=mask;
    }
}
static uint32_t color(uint8_t value,uint8_t mask) {
    return hw_palette_argb[((mask>>5)*64)+((mask&1)?(value&0x30):(value&0x3f))];
}
static void prepare_pixels(const uint32_t *native) {
    hdpack_invalidate_conditions();
    HdPixel *pixels=hdpack_pixels();
    for(unsigned i=0;i<256*240;i++) {
        const HdRecordedPixel *r=&recorded[i];HdPixel *p=&pixels[i];memset(p,0,sizeof(*p));
        p->bg_index=r->bg_index;p->sp_index=r->sp_index;
        p->bg_t16=r->bg_tile;p->sp_t16=r->sp_tile;
        p->bg_has=r->flags&1;p->sp_has=(r->flags>>1)&1;
        p->bg_p0=r->bg_pal[0];p->bg_p1=r->bg_pal[1];p->bg_p2=r->bg_pal[2];p->bg_p3=r->bg_pal[3];
        p->sp_p1=r->sp_pal[0];p->sp_p2=r->sp_pal[1];p->sp_p3=r->sp_pal[2];
        p->bg_ox=r->bg_x;p->bg_oy=r->bg_y;p->sp_ox=r->sp_x;p->sp_oy=r->sp_y;
        p->sp_hm=(r->flags>>2)&1;p->sp_vm=(r->flags>>3)&1;
        p->backdrop=color(r->bg_pal[0],r->mask);
        p->bg_argb=color(r->bg_pal[r->bg_color],r->mask);
        p->sp_argb=r->sp_color?color(r->sp_pal[r->sp_color-1],r->mask):native[i];
    }
}
const HdJobFrame *cyc_hdpack_jobs(const uint32_t *native) {
    if(!hdpack_active()){release_jobs();return NULL;}
    uint64_t generation=cyc_render_generation();
    if(prepared_jobs && generation==jobs_generation && jobs_epoch==presentation_epoch)return prepared_jobs;
    prepare_pixels(native);
    HdNativeArea area={0};
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    const NESModHdPack *pack=nes_mod_hd_pack();
    const NESModHdArtworkProvider *provider=pack?pack->artwork_provider:NULL;
    NESModHdNativeArea rect;
    if(provider && provider->native_area && provider->native_area(&rect))
        area=(HdNativeArea){rect.x0,rect.y0,rect.x1,rect.y1};
#endif
    const HdJobFrame *next=hdpack_prepare_jobs_with_native_area(native,256,area);
    release_jobs();prepared_jobs=next;jobs_generation=generation;jobs_epoch=presentation_epoch;
    return prepared_jobs;
}
const uint32_t *cyc_hdpack_thumbnail(const uint32_t *native) {
    const HdJobFrame *frame=cyc_hdpack_jobs(native);
    if(!frame)return native;
    if(thumbnail_serial!=frame->serial){
        if(hdpack_render_jobs(frame,1,thumbnail,256))return native;
        thumbnail_serial=frame->serial;
    }
    return thumbnail;
}
const uint32_t *cyc_hdpack_present(const uint32_t *native,int *width,int *height) {
    *width=256;*height=240;if(!hdpack_active())return native;
    uint64_t generation=cyc_render_generation();
    if(presentation_valid && generation==presented_generation) {
        *width=256*hdpack_scale();*height=240*hdpack_scale();return upscaled;
    }
    const HdJobFrame *frame=cyc_hdpack_jobs(native);
    size_t count=(size_t)256*240*hdpack_scale()*hdpack_scale();
    if(count>upscaled_capacity) {
        uint32_t *next=realloc(upscaled,count*sizeof(*next));if(!next)return native;
        upscaled=next;upscaled_capacity=count;
    }
    if(!frame || hdpack_render_jobs(frame,(unsigned)hdpack_scale(),upscaled,256*hdpack_scale()))
        hdpack_upscale(native,256,upscaled);
    presented_generation=generation;presentation_valid=true;
    *width=256*hdpack_scale();*height=240*hdpack_scale();return upscaled;
}

#define HD_STATE_PART(n) \
static int get##n(uint8_t *b,int c){return save_part(n,b,c);} \
static int set##n(const uint8_t *b,int l){return load_part(n,b,l);} \
static int check##n(const uint8_t *b,int l){return validate_part(n,b,l);}
HD_STATE_PART(0) HD_STATE_PART(1) HD_STATE_PART(2) HD_STATE_PART(3) HD_STATE_PART(4)
static int get_audio(uint8_t *b,int cap) {
    size_t n=hdpack_audio_state_size();
    return cap>=(int)n && hdpack_audio_state_save(b,n)?(int)n:-1;
}
static int check_audio(const uint8_t *b,int len) {
    return len>=0 && hdpack_audio_state_validate(b,(size_t)len);
}
static int set_audio(const uint8_t *b,int len) {
    return len>=0 && hdpack_audio_state_load(b,(size_t)len);
}
NES_MOD_CONSTRUCTOR(register_cycle_hd_state) {
    NESModSavestateGet gets[]={get0,get1,get2,get3,get4};
    NESModSavestateSet sets[]={set0,set1,set2,set3,set4};
    NESModSavestateValidate checks[]={check0,check1,check2,check3,check4};
    for(unsigned i=0;i<5;i++) {
        char id[40];snprintf(id,sizeof id,"cyc.hdpack.%u",i);
        if(!nes_mod_register_savestate_hook(id,gets[i],sets[i]) || !nes_mod_register_savestate_validator(id,checks[i]))
            fprintf(stderr,"[HD pack] Cannot register cycle save record %u\n",i);
    }
    if(!nes_mod_register_savestate_hook("cyc.hdpack.audio",get_audio,set_audio) ||
       !nes_mod_register_savestate_validator("cyc.hdpack.audio",check_audio))
        abort();
}
