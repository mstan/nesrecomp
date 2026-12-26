/* Compare the production plan with the retained independent pixel compositor.
 * No assets or game ROM required. Assertions stay active in release builds. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#define NESRECOMP_GAME_NO_HDPACK 1
#define NESRECOMP_HDPACK_LAYER_PLANS 1
#include "../../src/hdpack.c"

#ifdef NESRECOMP_HDPACK_GPU_PROBE
extern void hdpack_gpu_probe_check(const HdJobFrame *, unsigned,
                                   const uint32_t *, size_t);
#endif

#ifdef NESRECOMP_HDPACK_CACHE_PROBE
#include "../cyc_hd_gpu_cache.h"
static void check_page_cache(void)
{
    /* The cache never reads or owns source pixels; synthetic large source
     * extents exercise metadata/ROI admission without allocating that image. */
    uint32_t source=0xff123456;
    HdJobImage images[3]={{&source,8,8,255},{&source,8,8,255},{&source,8,8,255}};
    HdJobPixel pixels[4]={{0}};HdJobSprite sprites[2]={{0}};
    HdJobOffset rows[2]={{0,0},{0,0}};
    HdJobBackground bg={2,255,0,rows};
    HdJobFrame f={0};f.pack_generation=1;f.width=f.height=f.source_scale=1;
    f.image_count=3;f.images=images;f.pixels=pixels;f.backgrounds=&bg;f.sprites=sprites;f.sprite_count=2;
    pixels[0].flags=HD_JOB_IMAGE;pixels[0].bg_image=0;pixels[0].sp_front=1;
    sprites[0].flags=HD_JOB_IMAGE;sprites[0].image=1;
    HdGpuPageCache c={0};uint32_t slot;bool upload;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.page_count==3 && c.needed_count==2);
    assert(cyc_hd_gpu_cache_reserve(&c,0,&slot,&upload) && upload && slot==0);
    assert(cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload) && upload && slot==1);
    assert(cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload) && !upload && slot==1);
    pixels[0].flags=HD_JOB_IMAGE;pixels[0].bg_image=2;pixels[0].sp_front=0;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(cyc_hd_gpu_cache_reserve(&c,2,&slot,&upload) && upload && slot==0);
    assert(c.page_slots[0]==HD_GPU_PAGE_ABSENT && c.page_slots[1]==1);
    /* Page1 is older than page2, but the entire new needed set protects it
     * before page0 is reserved (page0 is deliberately first in needed_ids). */
    pixels[0].flags=HD_JOB_IMAGE;pixels[0].bg_image=0;pixels[0].sp_behind=1;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.needed_ids[0]==0 && c.needed_ids[1]==1);
    assert(cyc_hd_gpu_cache_reserve(&c,0,&slot,&upload) && upload && slot==0);
    assert(cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload) && !upload && slot==1);
    uint32_t old_slots[2],old_pages[3];uint64_t old_tick=c.tick;
    memcpy(old_slots,c.slot_pages,sizeof old_slots);memcpy(old_pages,c.page_slots,sizeof old_pages);
    f.background_count=f.under_end=f.mid_end=1;
    assert(!cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(!memcmp(old_slots,c.slot_pages,sizeof old_slots));
    assert(!memcmp(old_pages,c.page_slots,sizeof old_pages));
    assert(c.tick==old_tick && c.needed_count==0);
    assert(!cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload));
    f.background_count=f.under_end=f.mid_end=0;++f.pack_generation;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    for(unsigned i=0;i<3;++i)assert(c.page_slots[i]==HD_GPU_PAGE_ABSENT);
    assert(cyc_hd_gpu_cache_reserve(&c,0,&slot,&upload) && upload);
    assert(cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload) && upload);
    c.tick=UINT64_MAX;
    assert(cyc_hd_gpu_cache_reserve(&c,1,&slot,&upload) && !upload);
    assert(c.tick>c.slot_count && c.tick<UINT64_MAX);
    assert(!cyc_hd_gpu_cache_prepare(&c,&f,2049,1000000));
    assert(!cyc_hd_gpu_cache_prepare(&c,&f,2,11));
    /* A pixel's sprite run must lie inside the frame's list, at most four long. */
    f.background_count=f.under_end=f.mid_end=0;
    pixels[0].sp_first=2;assert(!cyc_hd_gpu_cache_prepare(&c,&f,3,1000000));
    pixels[0].sp_first=0;pixels[0].sp_behind=UINT32_MAX;assert(!cyc_hd_gpu_cache_prepare(&c,&f,3,1000000));
    pixels[0].sp_behind=3;pixels[0].sp_front=2;assert(!cyc_hd_gpu_cache_prepare(&c,&f,3,1000000));
    pixels[0].sp_behind=pixels[0].sp_front=1;sprites[1].flags=HD_JOB_NATIVE;
    assert(!cyc_hd_gpu_cache_prepare(&c,&f,3,1000000));
    sprites[1].flags=0;assert(cyc_hd_gpu_cache_prepare(&c,&f,3,1000000));
    cyc_hd_gpu_cache_destroy(&c);
    assert(!c.image_meta && !c.page_slots && !c.slot_pages && !c.needed_count);

    images[0]=(HdJobImage){&source,9216,3072,255};
    images[1]=(HdJobImage){&source,512,512,255};
    memset(pixels,0,sizeof pixels);f.image_count=2;f.width=f.height=1;f.source_scale=64;
    sprites[0]=(HdJobSprite){1,2u<<8,0,HD_JOB_IMAGE|HD_JOB_HMIRROR|HD_JOB_VMIRROR};
    pixels[0].sp_front=1;
    bg=(HdJobBackground){0,255,0,rows};rows[0]=(HdJobOffset){2,3};f.background_count=f.under_end=f.mid_end=1;
    ++f.pack_generation;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.page_count==72*24+16 && c.needed_count==2);
    assert(c.needed[73] && c.needed[72*24+7]);
    sprites[0].flags&=~(uint32_t)HD_JOB_VMIRROR;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.needed_count==2 && c.needed[72*24+7]);
    /* Signed clipping and the HUD exclusion affect only under-backgrounds. */
    memset(pixels,0,sizeof pixels);f.width=f.height=2;f.hud_rows=1;
    rows[0]=rows[1]=(HdJobOffset){-1,-1};
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.needed_count==1 && c.needed[0]);
    f.hud_rows=2;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000) && !c.needed_count);
    f.under_end=0;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.needed_count==1 && c.needed[0]);
    /* Rows with their own scroll need their own pages, and no others. */
    rows[0]=(HdJobOffset){2,0};rows[1]=(HdJobOffset){4,3};
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.needed_count==2 && c.needed[1] && c.needed[2*72+2]);
    rows[0]=rows[1]=(HdJobOffset){INT32_MAX,INT32_MIN};
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000) && !c.needed_count);
    bg.row_offsets=NULL;assert(!cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));bg.row_offsets=rows;
    cyc_hd_gpu_cache_destroy(&c);

    /* A source cell crossing a page corner needs four pages, not its whole
     * 8x8-cell image. Output scale is intentionally absent from the API. */
    images[0]=(HdJobImage){&source,504,504,255};f.image_count=1;
    f.width=f.height=1;f.source_scale=63;f.hud_rows=0;
    f.background_count=f.under_end=f.mid_end=0;
    pixels[0].flags=HD_JOB_IMAGE;pixels[0].bg_image=0;pixels[0].bg_uv=2|(2u<<8);
    ++f.pack_generation;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,4,1000000));
    assert(c.page_count==16 && c.needed_count==4);
    assert(c.needed[0] && c.needed[1] && c.needed[4] && c.needed[5]);
    cyc_hd_gpu_cache_destroy(&c);

    images[0]=(HdJobImage){&source,129,1,255};f.source_scale=1;f.width=2;f.height=1;
    memset(pixels,0,sizeof pixels);bg=(HdJobBackground){0,255,0,rows};rows[0]=(HdJobOffset){127,0};
    f.background_count=f.under_end=f.mid_end=1;++f.pack_generation;
    assert(cyc_hd_gpu_cache_prepare(&c,&f,2,1000000));
    assert(c.page_count==2 && c.needed_count==2 && c.needed[0] && c.needed[1]);
    uint64_t generation=c.pack_generation;
    images[0].width=128*1025;images[0].height=128*1024;++f.pack_generation;
    assert(!cyc_hd_gpu_cache_prepare(&c,&f,2,UINT64_MAX));
    assert(c.pack_generation==generation);
    cyc_hd_gpu_cache_destroy(&c);
    cyc_hd_gpu_cache_destroy(&c);
}
#endif

uint8_t g_ram[0x800];
uint64_t g_frame_count;
unsigned char *stbi_load(const char *p,int *w,int *h,int *c,int n) {
    (void)p;(void)w;(void)h;(void)c;(void)n;return NULL;
}
void stbi_image_free(void *p) { free(p); }
const char *stbi_failure_reason(void) { return "no file I/O in this fixture"; }

static uint32_t premul(uint32_t v) {
    uint32_t a=v>>24,f=a==255?256:a+1;
    return a<<24|(((v>>16&255)*f)>>8)<<16|(((v>>8&255)*f)>>8)<<8|((v&255)*f)>>8;
}
static uint8_t patterns[3][16];
static HdCond *condition(HdCondType type, int cached) {
    HdCond *c=calloc(1,sizeof(*c));assert(c);
    c->type=type;c->use_cache=cached;c->cached_frame=UINT64_MAX;c->mask=0xff;
    s_cond_all=realloc(s_cond_all,(s_cond_count+1)*sizeof(*s_cond_all));assert(s_cond_all);
    s_cond_all[s_cond_count++]=c;return c;
}
static void tile(int key,int palette,int variant,int def,HdCond *a,HdCond *b,int neg) {
    HdTile *t=calloc(1,sizeof(*t));assert(t);
    t->key.is_chr_ram=s_is_chr_ram;t->key.tile_index=key+4;t->key.palette=palette;
    memcpy(t->key.tile16,patterns[key],16);
    uint32_t *data;
    t->w=t->h=8*s_scale;t->brightness=variant%3==0?350:variant%3==1?100:255;
    data=malloc((size_t)t->w*t->h*4);assert(data);
    for(int y=0;y<t->h;y++)for(int x=0;x<t->w;x++) {
        unsigned alpha=(x+y+variant)%5==0?0:(x^y^variant)&1?128:255;
        data[y*t->w+x]=premul((alpha<<24)|((unsigned)(variant*31+x*7)&255)<<16|
            ((unsigned)(variant*17+y*11)&255)<<8|((unsigned)(variant*41+x+y)&255));
        if(alpha!=255)t->has_transparent=1;
    }
    t->fully_transparent=variant==9;
    t->ncond=(a!=NULL)+(b!=NULL);
    if(t->ncond) {
        t->conds=calloc(t->ncond,sizeof(*t->conds));t->neg=calloc(t->ncond,sizeof(*t->neg));
        assert(t->conds&&t->neg);t->conds[0]=a;t->neg[0]=neg;
        if(b)t->conds[1]=b;
    }
    t->job_image=(uint32_t)art_add(data,t->w,t->h,t->brightness);t->data=s_arts[t->job_image].data;
    register_tile(t,def);
}

static void setup(int ram,int version,int scale) {
    hdpack_loaded=1;s_is_chr_ram=ram;s_version=version;s_scale=scale;s_native_w=17;
    s_pixels=calloc(17*240,sizeof(*s_pixels));assert(s_pixels);
    s_sprites=calloc(17*240*HD_PIXEL_SPRITES,sizeof(*s_sprites));assert(s_sprites);
    HdCond *mem=condition(CT_MEM_CHECK_CONST,1);mem->operandA=0x20;mem->operandB=3;
    HdCond *pos=condition(CT_POS_X,0);pos->op=OP_GT;pos->operandA=7;
    HdCond *origin=condition(CT_ORIGIN_Y,0);origin->op=OP_GE;origin->operandA=32;
    HdCond *near=condition(CT_TILE_NEARBY,0);near->x=-1;near->y=1;
    near->ignore_palette=1;near->tile_index=ram?-1:4;memcpy(near->tile16,patterns[0],16);
    HdCond *flip=condition(CT_HMIRROR,0);
    HdCond *at=condition(CT_TILE_AT_POS,1);at->x=5;at->y=10;
    at->ignore_palette=1;at->tile_index=ram?-1:5;memcpy(at->tile16,patterns[1],16);
    for(int k=0;k<2;k++) {
        int pal=version<100?0x010203:0x0f010203;
        tile(k,pal,1,0,NULL,NULL,0);tile(k,pal,2,0,pos,NULL,0);
        tile(k,pal,3,0,mem,NULL,0);tile(k,pal,4,0,origin,mem,0);
        tile(k,pal,5,0,near,at,0);tile(k,pal,6,0,pos,mem,1);
        int sp=version<100?0x111213:(int)0xff111213u;
        tile(k,sp,7,0,flip,NULL,0);tile(k,sp,8,0,NULL,NULL,0);
        tile(k,sp,9,0,pos,mem,0);
    }
    HdCond *behind=condition(CT_BG_PRIORITY,0),*palette=condition(CT_SPRITE_PALETTE,0);palette->operandA=2;
    HdCond *spnear=condition(CT_SPRITE_NEARBY,0);spnear->x=2;spnear->y=-1;
    spnear->ignore_palette=1;spnear->tile_index=ram?-1:4;memcpy(spnear->tile16,patterns[0],16);
    for(int k=0;k<2;k++) {
        int sp=version<100?0x212223:(int)0xff212223u;
        tile(k,sp,11,0,behind,NULL,0);tile(k,sp,12,0,palette,behind,1);tile(k,sp,13,0,spnear,NULL,0);
    }
    /* A key without rules of its own uses the wildcard's, under their gates. */
    tile(0,0x12345678,10,1,mem,NULL,1);
    static const int priorities[]={0,19,20,29,30,39,5};
    s_bg_count=7;s_bgs=calloc(7,sizeof(*s_bgs));
    s_bgimg_count=3;s_bgimgs=calloc(3,sizeof(*s_bgimgs));
    assert(s_bgs&&s_bgimgs);
    for(int i=0;i<3;i++) {
        HdBgImg *im=calloc(1,sizeof(*im));assert(im);s_bgimgs[i]=im;
        im->w=(17+9)*scale;im->h=(32+i*109)*scale;
        uint8_t *rgba=malloc((size_t)im->w*im->h*4),*at=rgba;assert(rgba);
        for(int y=0;y<im->h;y++)for(int x=0;x<im->w;x++) {
            unsigned a=(x+y+i)%7==0?0:((x^y)&1)?64:255;
            /* The last one repeats, so that some of its pages are shared. */
            *at++=(uint8_t)(i==2?x%128:x*9+i*51);*at++=(uint8_t)(i==2?y%128:y*7+i*31);*at++=(uint8_t)(x%128+y%128*3);
            *at++=(uint8_t)a;
        }
        im->image=hdpack_image_from_rgba(rgba,(uint32_t)im->w,(uint32_t)im->h);assert(im->image);free(rgba);
        for(int y=0;y<im->h;y++)for(int x=0;x<im->w;x++) {
            HdJobImage view={0};view.pages=&im->image->pages;view.width=(uint32_t)im->w;view.height=(uint32_t)im->h;
            uint32_t run;const uint32_t *p=hdpack_image_run(&view,(uint32_t)x,(uint32_t)y,&run);
            assert(run && (p?*p:0)==hdpack_page_pixel(&im->image->pages,(uint32_t)x,(uint32_t)y));
        }
    }
    for(int i=0;i<7;i++) {
        HdBg *b=&s_bgs[i];b->img=s_bgimgs[i%3];
        b->priority=priorities[i];b->brightness=i%3==0?350:i%3==1?100:255;
        b->blend=i%3;b->left=i-3;b->top=i==5?0:i*7-15;
        b->hscroll=(i-2)*0.5f;b->vscroll=(i-3)*0.25f;
        if(i==5){b->img=s_bgimgs[0];b->hscroll=b->vscroll=0;}
        if(i==3) {
            b->ncond=1;b->conds=malloc(sizeof(*b->conds));b->neg=calloc(1,sizeof(*b->neg));
            assert(b->conds&&b->neg);b->conds[0]=mem;
        }
    }
    finalize_backgrounds();
    s_use_render_plan=1;build_key_groups();
}

static void check_retained_jobs(const HdJobFrame *frame, const uint32_t *expected)
{
    size_t count=(size_t)frame->width*frame->height*frame->source_scale*frame->source_scale;
    uint32_t *out=malloc(count*4);assert(out);
    assert(!hdpack_render_jobs(frame,frame->source_scale,out,
                               (size_t)frame->width*frame->source_scale));
    assert(!memcmp(out,expected,count*4));free(out);
}

static void check_job_scales(const HdJobFrame *frame,const uint32_t *expected)
{
    static const unsigned scales[]={1,2,4,16,64};
    size_t source_pitch=(size_t)frame->width*frame->source_scale;
    for(unsigned i=0;i<sizeof(scales)/sizeof(scales[0]);++i) {
        unsigned scale=scales[i];size_t pitch=(size_t)frame->width*scale;
        size_t height=(size_t)frame->height*scale;
        uint32_t *out=malloc(pitch*height*4);assert(out);
        assert(!hdpack_render_jobs(frame,scale,out,pitch));
        for(size_t y=0;y<height;++y)for(size_t x=0;x<pitch;++x) {
            size_t sx=(x/scale)*frame->source_scale+(x%scale)*frame->source_scale/scale;
            size_t sy=(y/scale)*frame->source_scale+(y%scale)*frame->source_scale/scale;
            assert(out[y*pitch+x]==expected[sy*source_pitch+sx]);
        }
        free(out);
    }
    uint32_t untouched=0x12345678;
    assert(hdpack_render_jobs(frame,0,&untouched,1)<0 && untouched==0x12345678);
    assert(hdpack_render_jobs(frame,65,&untouched,1)<0 && untouched==0x12345678);
    assert(hdpack_render_jobs(frame,1,&untouched,0)<0 && untouched==0x12345678);
}

int main(void) {
#ifdef NESRECOMP_HDPACK_CACHE_PROBE
    check_page_cache();
#endif
    for(int k=0;k<3;k++)for(int i=0;i<16;i++)patterns[k][i]=(uint8_t)(k*71+i*29);
    const int scales[]={1,2,3,10};unsigned count=0;
    const HdJobFrame *retained=NULL;uint32_t *retained_pixels=NULL;
    for(int ram=0;ram<2;ram++)for(int ver=0;ver<2;ver++)for(unsigned si=0;si<4;si++) {
        setup(ram,ver?106:99,scales[si]);
        uint32_t native[17*240];size_t n=(size_t)17*240*s_scale*s_scale;
        uint32_t *out=malloc(n*4);assert(out);
        for(int q=0;q<12;q++) {
            g_frame_count=(unsigned)q/3;g_ram[0x20]=q%4;
            /* One scroll, a split, a row split, and a new scroll on every line. */
            for(int y=0;y<240;y++) {
                HdJobOffset *at=&hdpack_line_scroll()[y];
                at->x=q*17+(q&1?256:0);at->y=q*31+(q&2?240:0);
                if(q%4==1 && y>=64)at->x=(at->x+40)%512;
                if(q%4==2 && y>=64)at->y=(at->y+90)%480;
                if(q%4==3){at->x=(at->x+y)%512;at->y=(at->y+y*3)%480;}
            }
            s_disable_orig=q&1;s_opt_debug=q%5==0;s_opt_hide_orig=q%3==0;
            uint32_t used=0;
            for(int y=0;y<240;y++)for(int x=0;x<17;x++) {
                int i=y*17+x,k=(x/5+y/7+q)%3;HdPixel *p=&s_pixels[i];
                memset(p,0,sizeof(*p));native[i]=0xff402010u+(unsigned)i;
                p->bg_has=(x+y+q)%11!=0;p->bg_opaque=(x+2*y+q)%4!=0;
                p->bg_index=k+4;p->bg_t16=patterns[k];
                p->bg_p0=(q%4==2)?0x20:0x0f;p->bg_p1=1;p->bg_p2=2;p->bg_p3=3;
                p->bg_ox=x&7;p->bg_oy=y&7;
                p->backdrop=0xff112233;p->bg_argb=0xff678901;
                p->tint=(uint8_t)(q%3==1?(x/4+y/9+q)&HD_TINT_MASK:0);
                /* Zero to four sprites, both priorities, with and without a
                 * native color, matched and unmatched. */
                p->sp_first=used;p->sp_count=(uint8_t)((x*3+y+q)%5==0?1+(x+y/3+q)%4:0);
                for(int n=0;n<p->sp_count;n++) {
                    HdSprite *sp=&s_sprites[used++];int m=x+y*3+n*5+q;memset(sp,0,sizeof *sp);
                    sp->index=(k+n)%3+4;sp->t16=patterns[(k+n)%3];sp->argb=0xffabcdefu-(unsigned)n*0x1020u;
                    int base=m&2?0x10:0x20;sp->p1=(uint8_t)(base+1);sp->p2=(uint8_t)(base+2);sp->p3=(uint8_t)(base+3);
                    sp->ox=(uint8_t)((x+n)&7);sp->oy=(uint8_t)((y+n*2)&7);sp->palette=(uint8_t)(m/3&3);
                    sp->hm=(q+x+n)&1;sp->vm=(q+y)&1;sp->behind=m%3==0;sp->opaque=m%4!=0;
                }
            }
            hdpack_invalidate_conditions();
            s_groups_ready=q%7!=0; /* allocation-failure reference fallback */
            s_use_render_plan=q%4!=0; /* simple-pack compositor selection */
            if(q==10)s_plan_epoch=UINT64_MAX;
            hdpack_upscale(native,17,out);
#if !(defined(NESRECOMP_HDPACK_PLAN_REFERENCE) && NESRECOMP_HDPACK_PLAN_REFERENCE)
            if(q==0 || (ram==0 && ver==1 && si==2 && q==2)) {
                const HdJobFrame *jobs=hdpack_prepare_jobs(native,17);assert(jobs);
                assert(sizeof(HdJobPixel)==8*sizeof(uint32_t));
                /* The two patterns' tiles share their pictures. */
                assert(s_art_count*2<=s_all_count+1);
                assert(jobs->image_count==(uint32_t)s_art_count+3);
                assert(s_bgimgs[2]->job_image==(uint32_t)s_art_count+2);
                if(q==0 && retained && count!=0) {
                    assert(jobs->pack_generation!=retained->pack_generation);
                    check_retained_jobs(retained,retained_pixels);
                    hdpack_jobs_release(retained);retained=NULL;
                    free(retained_pixels);retained_pixels=NULL;
                }
                if(count==0) {
                    retained_pixels=malloc(n*4);assert(retained_pixels);
                    memcpy(retained_pixels,out,n*4);retained=jobs;
                    hdpack_jobs_retain(retained);
                }
                if(ram==0 && ver==1 && si==2 && q==2) check_job_scales(jobs,out);
                hdpack_jobs_release(jobs);
            }
            if(q==1 && retained) check_retained_jobs(retained,retained_pixels);
#endif
#ifdef NESRECOMP_HDPACK_GPU_PROBE
            const HdJobFrame *gpu_jobs=hdpack_prepare_jobs(native,17);assert(gpu_jobs);
            hdpack_gpu_probe_check(gpu_jobs,(unsigned)s_scale,out,(size_t)17*s_scale);
            hdpack_jobs_release(gpu_jobs);
            if (ram == 0 && ver == 1 && si == 2 && q == 2) {
                const HdNativeArea area = {3, 5, 9, 11};
                const unsigned scale = (unsigned)s_scale;
                const size_t pitch = 17 * scale;
                const HdJobFrame *protected_jobs = hdpack_prepare_jobs_with_native_area(native, 17, area);
                assert(protected_jobs);
                uint32_t *expected = malloc(n * sizeof(*expected));
                uint32_t *cpu = malloc(n * sizeof(*cpu));
                assert(expected && cpu);
                memcpy(expected, out, n * sizeof(*expected));
                for (unsigned y = area.y0 * scale; y < area.y1 * scale; ++y) {
                    for (unsigned x = area.x0 * scale; x < area.x1 * scale; ++x) {
                        expected[y * pitch + x] = native[(y / scale) * 17 + x / scale];
                    }
                }
                assert(memcmp(expected, out, n * sizeof(*expected)) != 0);
                assert(!hdpack_render_jobs(protected_jobs, scale, cpu, pitch));
                assert(!memcmp(expected, cpu, n * sizeof(*cpu)));
                hdpack_gpu_probe_check(protected_jobs, scale, expected, pitch);
                fprintf(stderr, "Native artwork area matches stock pixels on CPU and GPU\n");
                hdpack_jobs_release(protected_jobs);
                free(cpu);
                free(expected);
            }
#endif
            uint64_t hash=UINT64_C(1469598103934665603);
            for(size_t i=0;i<n;i++)for(int j=0;j<4;j++)hash=(hash^(uint8_t)(out[i]>>(j*8)))*UINT64_C(1099511628211);
            printf("case %u %016llx\n",count++,(unsigned long long)hash);
        }
        free(out);hdpack_unload();
        if(retained) check_retained_jobs(retained,retained_pixels);
    }
    assert(!retained && !retained_pixels);
    assert(count==192);return 0;
}
