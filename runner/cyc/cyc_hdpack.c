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
        if(pack->artwork_provider && pack->artwork_provider->tile_position)
            hdpack_map_tile_positions(pack->artwork_provider->tile_position);
        if(pack->patched_payload &&
           !cyc_mod_apply_cart_payload_guarded(pack->original_payload,
                                             pack->patched_payload,pack->payload_size)) {
            hdpack_unload();
            fprintf(stderr,"[Mods] HD overlay conflicts with the loaded cartridge\n");
            return false;
        }
        /* Only a cartridge made for the pack talks to its audio registers. */
        if(pack->patched_image)hdpack_audio_connect();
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
void cyc_hdpack_record_bg_fetch(uint16_t address,uint8_t value,bool high) {
    fetch_tile(&pipeline.bg_fetch,address,value,high);
}
void cyc_hdpack_record_bg_reload(void) {
    for(unsigned i=0;i<8;i++) {
        HdFetchedTile *tile=&pipeline.bg[(pipeline.bg_head+i)&15];
        *tile=pipeline.bg_fetch;tile->x=(uint8_t)(7-i);
    }
}
void cyc_hdpack_record_bg_shift(void) {
    pipeline.bg_head=(pipeline.bg_head+15)&15;
    memset(&pipeline.bg[pipeline.bg_head],0,sizeof pipeline.bg[0]);
}
void cyc_hdpack_record_sprite_fetch(unsigned slot,uint16_t address,uint8_t value,bool high,unsigned attr,bool in_range) {
    HdFetchedTile *tile=&pipeline.sprite[slot];
    fetch_tile(tile,address,value,high);
    /* An unused slot still fetches a tile; the sprite unit outputs nothing. */
    tile->attr=(uint8_t)attr;tile->valid=in_range;
    if(!high)pipeline.sprite_x[slot]=0;
}
void cyc_hdpack_record_sprites_past_limit(unsigned line) {
    if(!hdpack_unlimited_sprites())return;
    for(unsigned x=0;x<256;x++)pipeline.row_cover[x]&=0xff;
    for(unsigned i=0,slot=0,height=ppu.sprite16?16:8;i<64;i++) {
        const uint8_t *oam=&ppu.oam[i*4];
        unsigned row=line-1u-oam[0];
        if(row>=height || slot++<8)continue;
        if(oam[2]&0x80)row=height-1-row;
        uint16_t address=(uint16_t)(height==16?(oam[1]&1)<<12|(oam[1]&0xfe)<<4|(row&8)<<1|(row&7):
                                    ppu.sprite_table<<12|oam[1]<<4|row);
        cyc_hdpack_record_sprite_row(slot-1,address,cyc_render_chr(address),
                                     cyc_render_chr((uint16_t)(address+8)),oam[2],oam[3]);
    }
}
void cyc_hdpack_record_sprite_rows_begin(void) {
    memset(pipeline.sprite,0,sizeof pipeline.sprite);memset(pipeline.row_cover,0,sizeof pipeline.row_cover);
}
void cyc_hdpack_record_sprite_row(unsigned slot,uint16_t address,uint8_t lo,uint8_t hi,unsigned attr,unsigned x) {
    HdFetchedTile *tile=&pipeline.sprite[slot];
    fetch_tile(tile,address,lo,false);fetch_tile(tile,address+8,hi,true);
    tile->attr=(uint8_t)attr;tile->x=(uint8_t)x;
    for(unsigned i=x;i<x+8 && i<256;i++)pipeline.row_cover[i]|=UINT64_C(1)<<slot;
}
void cyc_hdpack_record_sprite_shift(unsigned slots) {
    uint64_t all;memcpy(&all,pipeline.sprite_x,8);
    if(all==UINT64_C(0x0808080808080808))return;    /* every sprite has passed */
    for(unsigned i=0;i<8;i++)pipeline.sprite_x[i]+=(uint8_t)(slots>>i&(pipeline.sprite_x[i]<8));
}
void cyc_hdpack_record_clock(void) {
    unsigned next=(pipeline.color_head+3)&3;
    pipeline.color[next]=pipeline.color[pipeline.color_head];pipeline.color_head=next;
}
void cyc_hdpack_record_line(unsigned y) {
    pipeline.line_scroll[y].t=ppu.t;pipeline.line_scroll[y].fine_x=ppu.fine_x;
}
static HdRecordedPixel *pixel(unsigned bg_color,unsigned bg_palette) {
    HdRecordedPixel *p=&pipeline.color[pipeline.color_head];memset(p,0,sizeof(*p));
    p->bg_index=-1;p->backdrop=ppu.palette[0];
    const HdFetchedTile *bg=&pipeline.bg[(pipeline.bg_head+15-ppu.fine_x)&15];
    if(ppu.show_bg && (ppu.dot>8 || ppu.show_bg8) && bg->valid) {
        p->bg_valid=1;p->bg_index=bg->index;memcpy(p->bg_tile,bg->bytes,16);
        p->bg_x=bg->x;p->bg_y=bg->row;p->bg_color=(uint8_t)bg_color;p->bg_pal[0]=ppu.palette[0];
        for(unsigned j=1;j<4;j++)p->bg_pal[j]=ppu.palette[bg_palette*4+j];
    }
    return p;
}
/* Sprites are recorded over their whole cell, whether or not the native pixel
 * is transparent there. The tiles belong to the line: every pixel refers to
 * them instead of repeating their bytes. */
static bool cover(HdRecordedPixel *p,unsigned *count,unsigned slot,unsigned x) {
    const HdFetchedTile *tile=&pipeline.sprite[slot];
    if(!tile->valid || x>7)return true;
    pipeline.line_sprite[ppu.scanline][slot]=*tile;
    p->sp[*count]=(uint16_t)(HD_SPRITE_REF|slot<<3|x);
    return ++*count<HD_PIXEL_SPRITES;
}
static void cover_slots(HdRecordedPixel *p,unsigned *count,uint64_t slots,unsigned x) {
    for(unsigned i=0;slots;i++,slots>>=1)
        if((slots&1) && !cover(p,count,i,x-pipeline.sprite[i].x))return;
}
static void sprite_palettes(HdRecordedPixel *p) {
    for(unsigned i=0;i<12;i++)p->sp_pal[i]=ppu.palette[17+i+i/3];
}
void cyc_hdpack_record_pixel(unsigned bg_color,unsigned bg_palette) {
    HdRecordedPixel *p=pixel(bg_color,bg_palette);
    if(ppu.scanline>=240 || !ppu.show_spr || (ppu.dot<=8 && !ppu.show_spr8))return;
    unsigned count=0;
    for(unsigned i=0;i<8;i++)
        if((ppu.spr_x[i]==0 || ppu.skipped_dot) && !cover(p,&count,i,pipeline.sprite_x[i]))break;
    uint64_t more=hdpack_unlimited_sprites()?pipeline.row_cover[ppu.dot-1]&~UINT64_C(0xff):0;
    if(count<HD_PIXEL_SPRITES)cover_slots(p,&count,more,ppu.dot-1);
    if(count)sprite_palettes(p);
}
void cyc_hdpack_record_row_pixel(unsigned bg_color,unsigned bg_palette,bool sprites) {
    HdRecordedPixel *p=pixel(bg_color,bg_palette);
    unsigned x=ppu.dot-1,count=0;
    if(sprites && x<256 && ppu.scanline<240)cover_slots(p,&count,pipeline.row_cover[x],x);
    if(count)sprite_palettes(p);
}
void cyc_hdpack_record_blank(uint8_t backdrop) {
    HdRecordedPixel *p=&pipeline.color[pipeline.color_head];
    memset(p,0,sizeof *p);p->bg_index=-1;p->backdrop=backdrop;
}
void cyc_hdpack_record_output(int x,int y) {
    HdRecordedPixel *p=&recorded[y*256+x],drawn=*p;*p=pipeline.color[(pipeline.color_head+3)&3];
    if(!p->bg_valid){memcpy(p->bg_tile,drawn.bg_tile,16);memcpy(p->bg_pal,drawn.bg_pal,4);}
    unsigned emphasis=ppu.emphasis;
    if(hw_pal())emphasis=(emphasis&4)|((emphasis&1)<<1)|((emphasis&2)>>1);
    p->mask=(uint8_t)(ppu.greyscale|(emphasis<<5));
}

#ifdef NESRECOMP_CYCLE_HDPACK_MODS
/* The background of the frame in which the pack began to hold its layers. For
 * the picture only: a loaded state starts a new hold. */
static HdRecordedPixel held[256*240];
static uint64_t held_epoch=UINT64_MAX;
static unsigned hold_background(const NESModHdArtworkProvider *provider) {
    unsigned row=0;
    if(!provider || !provider->held_background || !provider->held_background(&row) || row>=240) {
        held_epoch=UINT64_MAX;return 240;
    }
    if(held_epoch!=presentation_epoch){memcpy(held,recorded,sizeof held);held_epoch=presentation_epoch;}
    return row;
}
#endif
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
/* A room change. shown[] is the background as the change last displayed it, by
 * name-table tile: a game may overwrite a room's rows as soon as they leave the
 * picture. For the picture only, like held[]. */
static NESModHdRoomChange change;
static bool changing;
static uint64_t change_epoch=UINT64_MAX;
static struct ShownTile {uint8_t bytes[16],pal[4],valid;} shown[60][64];
static void picture_place(int x,int y,unsigned *map_x,unsigned *map_y) {
    unsigned v=hw_frame_lines[y].v;
    *map_x=(unsigned)(hdpack_line_scroll()[y].x+x)&511;
    *map_y=(v>>5&31)*8+(v>>12&7)+(v&0x800?240:0);
}
static uint8_t tile_room(int x,int y) {
    unsigned map_x,map_y;picture_place(x,y,&map_x,&map_y);
    return change.room(map_x,map_y);
}
static int outside_tile(int x,int y,int place_x,int place_y,HdPixel *p) {
    static uint8_t bytes[16];
    unsigned map_x,map_y;picture_place(x,y,&map_x,&map_y);
    map_x=(map_x+(unsigned)(place_x-x))&511;map_y=(map_y+480u+(unsigned)(place_y-y))%480;
    uint8_t tile,palette;
    memset(p,0,sizeof *p);p->bg_has=1;p->bg_t16=bytes;
    if(change.coming_tile && change.coming_tile(map_x,map_y,&tile,&palette)) {
        unsigned base=(hw_frame_lines[y].ctrl&0x10u)<<8|(unsigned)tile<<4;
        for(unsigned i=0;i<16;i++)bytes[i]=cyc_render_chr((uint16_t)(base+i));
        p->bg_index=hw_cart.chr_ram?-1:(int32_t)(hw_cart_chr_index((uint16_t)base)/16);
        const uint8_t *color=&ppu.palette[(palette&3)*4];
        p->bg_p0=ppu.palette[0];p->bg_p1=color[1];p->bg_p2=color[2];p->bg_p3=color[3];
        return 1;
    }
    const struct ShownTile *tile_shown=&shown[map_y/8][map_x/8];
    if(!tile_shown->valid)return 0;
    memcpy(bytes,tile_shown->bytes,16);p->bg_index=-1;
    p->bg_p0=tile_shown->pal[0];p->bg_p1=tile_shown->pal[1];p->bg_p2=tile_shown->pal[2];p->bg_p3=tile_shown->pal[3];
    return 1;
}
static void follow_room_change(const NESModHdArtworkProvider *provider) {
    memset(&change,0,sizeof change);
    bool now=provider && provider->room_change && provider->room_change(&change) &&
             change.room && change.first_row<240;
    if(!now){changing=false;hdpack_room_change(NULL);return;}
    if(!changing || change_epoch!=presentation_epoch)memset(shown,0,sizeof shown);
    changing=true;change_epoch=presentation_epoch;
    for(int y=(int)change.first_row;y<240;y++) {
        unsigned map_x,map_y;picture_place(0,y,&map_x,&map_y);
        if((map_y&7) && y!=(int)change.first_row)continue;
        for(int x=0;x<256;x+=8-(int)((map_x+(unsigned)x)&7)) {
            const HdRecordedPixel *r=&recorded[y*256+x];
            if(!r->bg_valid)continue;
            struct ShownTile *to=&shown[map_y/8%60][((map_x+(unsigned)x)&511)/8];
            memcpy(to->bytes,r->bg_tile,16);memcpy(to->pal,r->bg_pal,4);to->valid=1;
        }
    }
    const HdRoomChange rooms={(int)change.first_row,change.room_address,tile_room,outside_tile};
    hdpack_room_change(&rooms);
}
#endif
static uint32_t color(uint8_t value) { return hw_palette_argb[value&0x3f]; }
static void prepare_pixels(void) {
    hdpack_invalidate_conditions();
    HdPixel *pixels=hdpack_pixels();HdSprite *sprites=hdpack_sprites();
    uint32_t used=0;
    HdJobOffset *scroll=hdpack_line_scroll();
    for(unsigned y=0;y<240;y++) {
        unsigned t=pipeline.line_scroll[y].t;
        scroll[y].x=(int32_t)((t&0x400)>>2|(t&0x1f)<<3|pipeline.line_scroll[y].fine_x);
        scroll[y].y=(int32_t)(((t&0x3e0)>>2|t>>12)+(t&0x800?240:0));
    }
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
    const NESModHdPack *pack=nes_mod_hd_pack();
    const NESModHdArtworkProvider *provider=pack?pack->artwork_provider:NULL;
    const uint8_t *asked=NULL,*art=NULL,*sprite_asked=NULL,*sprite_art=NULL;
    const unsigned held_from=hold_background(provider)*256u;
    follow_room_change(provider);
#endif
    for(unsigned i=0;i<256*240;i++) {
        const HdRecordedPixel *r=&recorded[i];HdPixel *p=&pixels[i];memset(p,0,sizeof(*p));
        const HdRecordedPixel *b=r;
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
        if(i>=held_from)b=&held[i];
#endif
        p->bg_index=b->bg_index;p->bg_t16=b->bg_tile;p->bg_has=b->bg_valid;
        p->bg_p0=b->bg_pal[0];p->bg_p1=b->bg_pal[1];p->bg_p2=b->bg_pal[2];p->bg_p3=b->bg_pal[3];
        p->bg_ox=b->bg_x;p->bg_oy=b->bg_y;p->bg_opaque=b->bg_color!=0;
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
        if(provider && provider->art_pattern && b->bg_valid) {
            if(!asked || memcmp(asked,b->bg_tile,16)){asked=b->bg_tile;art=provider->art_pattern(asked);}
            if(art)p->bg_t16=art;
        }
#endif
        p->tint=(uint8_t)((r->mask&1)|r->mask>>5<<1);
        p->backdrop=color(b->backdrop);
        p->bg_argb=color(b->bg_color?b->bg_pal[b->bg_color]:b->backdrop);
        p->sp_first=used;
        for(unsigned j=0;j<HD_PIXEL_SPRITES && r->sp[j];j++) {
            const HdFetchedTile *tile=&pipeline.line_sprite[i>>8][r->sp[j]>>3&63];
            const uint8_t *palette=&r->sp_pal[(tile->attr&3)*3];
            HdSprite *sp=&sprites[used++];memset(sp,0,sizeof(*sp));p->sp_count++;
            sp->index=tile->index;sp->t16=tile->bytes;
#ifdef NESRECOMP_CYCLE_HDPACK_MODS
            if(provider && provider->art_pattern) {
                if(!sprite_asked || memcmp(sprite_asked,tile->bytes,16)){sprite_asked=tile->bytes;sprite_art=provider->art_pattern(sprite_asked);}
                if(sprite_art)sp->t16=sprite_art;
            }
#endif
            sp->p1=palette[0];sp->p2=palette[1];sp->p3=palette[2];sp->palette=tile->attr&3;
            /* The shared sampler expects the fetched row (already vertically
             * flipped by the PPU); vm flips only pixels within its HD block. */
            sp->ox=r->sp[j]&7;sp->oy=tile->row;
            sp->hm=tile->attr>>6&1;sp->vm=tile->attr>>7;sp->behind=tile->attr>>5&1;
            unsigned bit=sp->hm?sp->ox:7u-sp->ox;
            unsigned value=(tile->bytes[tile->row]>>bit&1u)|(tile->bytes[tile->row+8]>>bit&1u)<<1;
            sp->opaque=value!=0;
            if(value)sp->argb=color(palette[value-1]);
        }
    }
}
const HdJobFrame *cyc_hdpack_jobs(const uint32_t *native) {
    if(!hdpack_active()){release_jobs();return NULL;}
    uint64_t generation=cyc_render_generation();
    if(prepared_jobs && generation==jobs_generation && jobs_epoch==presentation_epoch)return prepared_jobs;
    prepare_pixels();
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
