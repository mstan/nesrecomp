/* Authored backgrounds follow the scroll each line started with.
 * ROM-free literal controls cover page, split, alternative and reset semantics. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#define NESRECOMP_GAME_NO_HDPACK 1
#define NESRECOMP_CYCLE_HDPACK 1
#define NESRECOMP_CYCLE_HDPACK_MODS 1
#ifndef HDPACK_SCROLL_SOURCE
#define HDPACK_SCROLL_SOURCE "../../src/hdpack.c"
#endif
#include HDPACK_SCROLL_SOURCE

HwMachine hw;
CycLine hw_frame_lines[240];
uint32_t cyc_ring_frame;
/* Unrelated exported services are never exercised by this fixture. PE linkers
 * retain their references: fail immediately if a tested path reaches one. */
HwCart hw_cart;
HwPpu ppu;
uint32_t hw_palette_argb[512];
unsigned char *stbi_load(const char *p,int *w,int *h,int *c,int n) {
    (void)p;(void)w;(void)h;(void)c;(void)n;abort();
}
void stbi_image_free(void *p) { (void)p;abort(); }
const char *stbi_failure_reason(void) { abort(); }
void hdpack_audio_reset(void) { abort(); }
int hdpack_audio_define(int m,unsigned a,unsigned t,const char *d,const char *f) {
    (void)m;(void)a;(void)t;(void)d;(void)f;abort();
}
int hdpack_audio_validate_sources(void) { abort(); }
uint32_t hw_cart_mmc5_chr_index(uint16_t a) { (void)a;abort(); }
uint16_t hw_cart_nt_a10(uint16_t a) { (void)a;abort(); }
uint8_t cyc_mod_peek(uint16_t a) { return (uint8_t)(a>>8); }
int cyc_video_width(void) { abort(); }
const uint32_t *cyc_frame_argb(void) { abort(); }
const CycLine *cyc_frame_lines(void) { return hw_frame_lines; }

static int failures;
#define CHECK(value, name) do { if (!(value)) { \
    fprintf(stderr, "FAIL: %s\n", name); ++failures; } } while (0)

static void scroll_from(int row,int x,int y) {
    for(;row<240;++row)hdpack_line_scroll()[row]=(HdJobOffset){x,y};
}
static HdBg backgrounds[4];
static HdBgImg image;
static uint8_t pixels[8*64*4];          /* RGBA, all transparent or all opaque */
/* As at the end of loading: the picture's pages, then the layers' order and lists. */
static void finalize(void) {
    hdpack_image_free(image.image);
    image.image=hdpack_image_from_rgba(pixels,(uint32_t)image.w,(uint32_t)image.h);assert(image.image);
    free(s_bg_sorted);free(s_actbg);free(s_bg_lists);free(s_bg_listed);s_bg_list_count=0;
    finalize_backgrounds();
}
static void setup(void) {
    memset(backgrounds,0,sizeof backgrounds);memset(hw_frame_lines,0,sizeof hw_frame_lines);
    memset(pixels,0,sizeof pixels);
    image.w=8;image.h=64;
    s_scale=1;s_native_w=8;s_bg_count=1;s_nact=0;
    s_bgs=backgrounds;
    s_hud_rows=0;s_band_mid=s_band_fg=0;
    for(int i=0;i<4;++i) {
        backgrounds[i].img=&image;
        backgrounds[i].priority=i*10;backgrounds[i].brightness=255;
    }
    backgrounds[0].hscroll=backgrounds[0].vscroll=1;
    finalize();
}
int main(void) {
    setup();scroll_from(0,300,277);
    eval_backgrounds_for_frame();
    CHECK(backgrounds[0].rows[0].x==300 && backgrounds[0].rows[239].x==300,"horizontal page retained");
    CHECK(backgrounds[0].rows[0].y==277 && backgrounds[0].rows[239].y==277,"vertical page retained");
    backgrounds[0].hscroll=0.5f;backgrounds[0].vscroll=0;backgrounds[0].left=7;backgrounds[0].top=-9;
    eval_backgrounds_for_frame();
    CHECK(backgrounds[0].rows[5].x==157 && backgrounds[0].rows[5].y==-9,"scroll ratios and the authored crop");
    backgrounds[0].hscroll=1e9f;eval_backgrounds_for_frame();
    CHECK(backgrounds[0].rows[5].x==1<<24,"an absurd ratio stays far outside the image");

    setup();s_bg_count=4;
    for(int i=0;i<3;++i)backgrounds[i].priority=12;
    backgrounds[3].priority=30;
    /* Failed first alternative must not hide the next authored match. */
    HdCond no={0};no.type=CT_MEM_CHECK_CONST;no.mask=255;no.operandA=0x20;
    no.operandB=1;no.op=OP_EQ;
    HdCond *conditions[]={&no};int neg[]={0};
    backgrounds[0].conds=conditions;backgrounds[0].neg=neg;backgrounds[0].ncond=1;
    s_cond_all=conditions;s_cond_count=1;finalize();
    eval_backgrounds_for_frame();
    CHECK(s_nact==2 && s_actbg[0]==&backgrounds[1] && s_actbg[1]==&backgrounds[3],
          "first matching alternative per priority, distinct priorities retained");
    /* Comparator has an explicit authored-order tie break, independent of qsort. */
    CHECK(bg_priority_cmp(&s_bg_sorted[0],&s_bg_sorted[1])<0,
          "equal-priority alternatives preserve manifest order");

    s_cond_count=0;setup();s_bg_count=2;backgrounds[1].priority=39;
    memset(pixels,0xff,sizeof pixels);finalize();
    /* A fixed status bar over a room that changes screens. */
    scroll_from(0,0,0);scroll_from(64,0,301);
    eval_backgrounds_for_frame();
    CHECK(s_hud_rows==64,"authored stationary HUD extent retained");
    CHECK(backgrounds[0].rows[63].y==0 && backgrounds[0].rows[64].y==301 && backgrounds[0].rows[239].y==301,
          "a vertical change scrolls the rows below the split");
    CHECK(backgrounds[1].rows[0].y==0 && backgrounds[1].rows[239].y==0,"stationary HUD remains stationary");
    scroll_from(64,148,0);eval_backgrounds_for_frame();
    CHECK(backgrounds[0].rows[63].x==0 && backgrounds[0].rows[64].x==148 && backgrounds[0].rows[64].y==0 &&
          backgrounds[0].rows[239].y==0,"a horizontal change moves the columns and never the rows");

    s_nact=3;s_band_mid=2;s_band_fg=3;s_hud_rows=64;free(s_actbg);s_actbg=NULL;
    eval_backgrounds_for_frame();
    CHECK(s_nact==0 && s_band_mid==0 && s_band_fg==0 && s_hud_rows==0,
          "empty active table clears stale bands and HUD");
    /* ppuMemoryCheck reads the picture memory; memoryCheck outside work RAM the
     * cartridge. */
    static uint8_t chr[8192];hw_cart.chr=chr;hw_cart.chr_ram=true;hw_cart.chr_len=sizeof chr;chr[0x123]=0x5a;
    hw_cart.mapper=0;ppu.ciram[0x10a]=0xc4;ppu.palette[0]=0x0f;ppu.palette[1]=0x21;ppu.palette[0x13]=0x33;
    HdCond ppu_check={0};ppu_check.type=CT_MEM_CHECK_CONST;ppu_check.mask=255;ppu_check.op=OP_EQ;ppu_check.is_ppu=1;
    const uint32_t cases[][2]={{0x210a,0xc4},{0x0123,0x5a},{0x3f01,0x21},{0x3f10,0x0f},{0x3f13,0x33}};
    for(int i=0;i<5;++i) {
        ppu_check.operandA=cases[i][0];ppu_check.operandB=cases[i][1];
        CHECK(cond_eval(&ppu_check,0,0,NULL)==1,"ppuMemoryCheckConstant reads PPU memory");
        ppu_check.operandB^=1;CHECK(cond_eval(&ppu_check,0,0,NULL)==0,"ppuMemoryCheckConstant compares");
    }
    ppu_check.is_ppu=0;ppu_check.operandA=0x6500;ppu_check.operandB=0x65;
    CHECK(cond_eval(&ppu_check,0,0,NULL)==1,"memoryCheck reads cartridge memory");
    if(failures)return 1;
    puts("PASS: native HD background pages, alternatives, split scrolling, empty-table reset and memory conditions");
    return 0;
}
