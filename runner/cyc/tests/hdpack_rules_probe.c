/* HD pack rules as Mesen applies them, from manifest text to picture. Each case
 * states its literal expected colors and runs through the direct compositor,
 * the layered plan and the published jobs. No ROM, pack or image file. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#define NESRECOMP_GAME_NO_HDPACK 1
#define NESRECOMP_HDPACK_LAYER_PLANS 1
#define NESRECOMP_HDPACK_JOBS_REFERENCE 1 /* hdpack_upscale stays independent of the jobs */
#include "../../src/hdpack.c"

uint8_t g_ram[0x800];
uint64_t g_frame_count;

/* Images by name: a sheet of 8x8 cells of one color each, or a full layer. */
#define RED 0xffff0000u
#define GREEN 0xff00ff00u
#define BLUE 0xff0000ffu
#define WHITE 0xffffffffu
#define BACKDROP 0xff101010u
#define BG_NATIVE 0xff202020u
#define SP_NATIVE 0xff303030u
#define NATIVE 0xff404040u
#define RAMP(x,y) (0xff800000u|(uint32_t)(y)<<9|(uint32_t)(x))  /* its own coordinates */
unsigned char *stbi_load(const char *p,int *w,int *h,int *c,int n) {
    (void)c;(void)n;
    const char *name=strrchr(p,'/')+1;
    static const uint32_t cells[]={RED,GREEN,BLUE,0,WHITE};
    int layer=!strncmp(name,"layer",5),ramp=!strcmp(name,"ramp.png");
    if(!layer && !ramp && strcmp(name,"cells.png"))return NULL;
    *w=ramp?512:layer?256:40;*h=ramp?700:layer?240:8;
    unsigned char *out=malloc((size_t)*w**h*4);assert(out);
    for(int y=0;y<*h;y++)for(int x=0;x<*w;x++) {
        uint32_t color=ramp?RAMP(x,y):layer?(0xff000000u|(uint32_t)atoi(name+5)):cells[x/8];
        unsigned char *q=out+(y**w+x)*4;q[0]=color>>16&255;q[1]=color>>8&255;q[2]=color&255;q[3]=color>>24;
    }
    return out;
}
void stbi_image_free(void *p) { free(p); }
const char *stbi_failure_reason(void) { return "not in this fixture"; }

#define TILE_A "000102030405060708090A0B0C0D0E0F"
#define TILE_B "101112131415161718191A1B1C1D1E1F"
#define TILE_C "202122232425262728292A2B2C2D2E2F"
static uint8_t bytes[3][16];
static uint32_t native[256*240],direct[256*240],planned[256*240],rendered[256*240];

static int chr_rom;
static void load(const char *rules) {
    hdpack_unload();
    snprintf(s_dir,sizeof s_dir,"pack");s_is_chr_ram=!chr_rom;
    register_builtin_conds();
    char text[4096];snprintf(text,sizeof text,"<ver>108\n<scale>1\n<img>cells.png\n%s",rules);
    for(char *line=strtok(text,"\n");line;line=strtok(NULL,"\n")) {
        char one[512];snprintf(one,sizeof one,"%s",line);parse_line(one);
    }
    finalize_backgrounds();build_key_groups();
    s_native_w=256;s_pixels=calloc(256*240,sizeof *s_pixels);
    s_sprites=sprite_pool(256);assert(s_pixels&&s_sprites);
    hdpack_loaded=1;s_opt_debug=s_opt_hide_orig=0;
    for(int i=0;i<256*240;i++){native[i]=NATIVE;s_pixels[i].backdrop=BACKDROP;}
}
static HdPixel *background(int x,int y,int tile,int opaque) {
    HdPixel *p=&s_pixels[y*256+x];p->bg_has=1;p->bg_opaque=(uint8_t)opaque;p->bg_index=-1;p->bg_t16=bytes[tile];
    p->bg_p0=0x0f;p->bg_p1=1;p->bg_p2=2;p->bg_p3=3;p->bg_argb=opaque?BG_NATIVE:BACKDROP;return p;
}
static uint32_t sprites_used;
static HdSprite *sprite(int x,int y,int tile,int opaque,int behind) {
    HdPixel *p=&s_pixels[y*256+x];
    if(!p->sp_count)p->sp_first=sprites_used;
    assert(p->sp_first+p->sp_count==sprites_used);
    HdSprite *sp=&s_sprites[sprites_used++];p->sp_count++;memset(sp,0,sizeof *sp);
    sp->index=-1;sp->t16=bytes[tile];sp->p1=0x11;sp->p2=0x12;sp->p3=0x13;sp->argb=SP_NATIVE;
    sp->opaque=(uint8_t)opaque;sp->behind=(uint8_t)behind;return sp;
}
static int failures;
static void expect(int x,int y,uint32_t color,const char *what) {
    int at=y*256+x;
    if(direct[at]!=color || planned[at]!=color || rendered[at]!=color) {
        fprintf(stderr,"FAIL %s: direct %08x planned %08x jobs %08x expected %08x\n",
                what,(unsigned)direct[at],(unsigned)planned[at],(unsigned)rendered[at],(unsigned)color);++failures;
    }
}
static void render(void) {
    hdpack_invalidate_conditions();
    s_use_render_plan=0;hdpack_upscale(native,256,direct);
    s_use_render_plan=1;hdpack_upscale(native,256,planned);
    const HdJobFrame *f=hdpack_prepare_jobs(native,256);assert(f);
    assert(!hdpack_render_jobs(f,1,rendered,256));hdpack_jobs_release(f);
    sprites_used=0;
}
#define T(cell,tile,palette,cond) cond "<tile>0," tile "," palette "," #cell ",0,1,N\n"
#define BG "0F010203"
#define SP "FF111213"

static void move_place(int *x,int *y) { if(*x==20 && *y==20)*y=28; }
/* The old room is 0x67, down to line 199. */
static uint8_t room_by_line(int x,int y) {(void)x;return y<200?0x67:0x77;}
static int rim_known=1;
static int rim_above(int x,int y,int place_x,int place_y,HdPixel *tile) {
    (void)x;(void)y;(void)place_x;
    if(!rim_known || place_y!=56)return 0;
    *tile=s_pixels[142*256+10];             /* the tile background(10,142,1,1) put there */
    return 1;
}
int main(void) {
    for(int k=0;k<3;k++)for(int i=0;i<16;i++)bytes[k][i]=(uint8_t)(k*16+i);

    load(T(0,TILE_A,SP,"") T(24,TILE_B,SP,"") T(8,TILE_A,BG,""));
    background(0,0,0,1);sprite(0,0,0,0,0);
    background(1,0,0,1);sprite(1,0,1,1,0);
    background(2,0,0,1);sprite(2,0,2,1,0);
    background(3,0,0,1);sprite(3,0,2,0,0);
    background(4,0,0,1);sprite(4,0,1,1,0);sprite(4,0,0,1,0);
    sprite(5,0,1,1,0);
    render();
    expect(0,0,RED,"art shows where the native sprite pixel is transparent");
    expect(1,0,GREEN,"fully transparent art removes the sprite");
    expect(2,0,SP_NATIVE,"a sprite without a rule keeps its original color");
    expect(3,0,GREEN,"a transparent sprite pixel without a rule draws nothing");
    expect(4,0,RED,"the next sprite shows through removed art");
    expect(5,0,BACKDROP,"removed sprite art does not leave the native pixel under it");
    expect(6,0,NATIVE,"an unrecorded pixel keeps the native picture");

    load(T(24,TILE_A,BG,"") T(0,TILE_A,SP,"") T(16,TILE_B,SP,"") T(8,TILE_B,BG,"")
         "<background>layer5.png,1,0,0,5\n");
    background(0,0,0,1);background(1,0,2,0);background(2,0,2,1);
    background(3,0,0,1);sprite(3,0,0,1,1);
    background(4,0,1,1);sprite(4,0,0,1,1);
    background(5,0,1,1);sprite(5,0,0,1,1);sprite(5,0,1,1,0);
    background(6,0,1,1);sprite(6,0,1,1,0);sprite(6,0,0,1,1);
    background(7,0,1,1);sprite(7,0,0,0,1);sprite(7,0,1,1,0);
    render();
    expect(0,0,0xff000005,"fully transparent background art shows the layer under it");
    expect(1,0,0xff000005,"an unmatched transparent background pixel shows the layer under it");
    expect(2,0,BG_NATIVE,"an unmatched opaque background pixel keeps its color");
    expect(3,0,RED,"a behind-background sprite covers priority 0-9 layers");
    expect(4,0,GREEN,"a behind-background sprite is under the background art");
    expect(5,0,GREEN,"an opaque behind-background sprite masks later front sprites");
    expect(6,0,BLUE,"an earlier front sprite is not masked");
    expect(7,0,BLUE,"a transparent behind-background pixel masks nothing");

    load(T(0,TILE_A,SP,"") T(24,TILE_A,BG,"")
         "<background>layer15.png,1,0,0,15\n");
    background(0,0,0,1);sprite(0,0,0,1,1);background(1,0,0,1);sprite(1,0,0,1,0);
    render();
    expect(0,0,0xff00000f,"priority 10-19 layers cover behind-background sprites");
    expect(1,0,RED,"front sprites cover priority 10-19 layers");

    load("<condition>yes,memoryCheckConstant,20,==,0\n<condition>no,memoryCheckConstant,20,==,1\n"
         T(0,TILE_A,BG,"[no]") T(8,TILE_A,BG,"") T(16,TILE_A,BG,"[yes]")
         T(0,TILE_B,BG,"[missing&no]") T(16,TILE_B,BG,"[missing&yes]")
         "<tile>0," TILE_C "," BG ",0,0,1,N\n<tile>0," TILE_C ",0F040506,8,0,1,Y\n[no]<tile>0," TILE_B ",0F040506,8,0,1,Y\n"
         T(0,TILE_C,"0F0A0B0C","[no]")
         "[missing&yes&hmirror]<background>layer25.png,1,0,0,25,0,239\n");
    s_disable_orig=1;
    background(0,1,0,1);background(1,1,1,1);
    background(2,1,2,1)->bg_p3=9;background(3,1,2,1);background(4,1,1,1)->bg_p3=9;
    HdPixel *own=background(5,1,2,1);own->bg_p1=10;own->bg_p2=11;own->bg_p3=12;
    render();
    expect(0,1,GREEN,"the first passing rule in manifest order wins");
    expect(1,1,BLUE,"an undefined condition name is ignored, not the rule");
    expect(2,1,GREEN,"a default tile covers other palettes");
    expect(3,1,RED,"a tile's own rule precedes the default tile");
    expect(4,1,BACKDROP,"a default tile keeps its conditions");
    expect(5,1,BACKDROP,"a tile with rules of its own never falls back to the default tile");
    expect(9,0,0xff000019,"a layer ignores undefined and per-tile conditions");

    load("<condition>left,originPositionCheckX,==,8\n<condition>top,originPositionCheckY,==,16\n"
         "<condition>near,spriteNearby,8,0," TILE_B "," SP "\n"
         T(0,TILE_A,SP,"[left&top]") T(8,TILE_A,SP,"[bgpriority]") T(16,TILE_A,SP,"[sppalette2]") T(32,TILE_A,SP,"")
         T(0,TILE_C,SP,"[near]"));
    HdSprite *sp=sprite(9,17,0,1,0);sp->ox=1;sp->oy=1;
    sp=sprite(10,17,0,1,0);sp->ox=5;sp->oy=6;sp->hm=sp->vm=1;
    sp=sprite(11,17,0,1,0);sp->ox=5;sp->oy=1;
    sprite(12,17,0,1,1);sprite(13,17,0,1,0)->palette=2;
    sprite(40,17,2,1,0);sprite(48,17,0,1,0);sprite(48,17,1,0,0);
    render();
    expect(9,17,RED,"a sprite's origin comes from its own offset");
    expect(10,17,RED,"a flipped sprite's origin counts from the other edge");
    expect(11,17,WHITE,"another origin does not match");
    expect(12,17,GREEN,"bgpriority");expect(13,17,BLUE,"sppalette2");
    expect(40,17,RED,"spriteNearby finds a sprite under another, transparent or not");

    load("<condition>room,tileAtPosition,20,20," TILE_A "," BG "\n[room]<background>layer7.png,1\n");
    background(20,20,0,1);render();
    expect(0,0,0xff000007,"tileAtPosition shows a layer");
    s_pixels[20*256+20].bg_has=0;render();
    expect(0,0,0xff000007,"with the background off it sees the tile last drawn there");
    s_pixels[20*256+20].bg_p1=9;render();
    expect(0,0,NATIVE,"in that tile's own colors");
    s_pixels[20*256+20].bg_p1=1;s_is_chr_ram=0;render();
    expect(0,0,NATIVE,"a CHR ROM tile is forgotten");

    /* Artwork over the original of a patched game: the same tile, another place. */
    load("<condition>room,tileAtPosition,20,20," TILE_A "," BG "\n<condition>near,tileNearby,8,0," TILE_A "," BG "\n"
         "[room]<background>layer7.png,1\n" T(0,TILE_B,BG,"[near]"));
    hdpack_map_tile_positions(move_place);
    background(20,20,0,1);background(12,20,1,1);render();
    expect(0,0,NATIVE,"a moved condition no longer looks at the pack's place");
    expect(12,20,RED,"conditions relative to a tile stay as they are");
    background(20,28,0,1);render();
    expect(0,0,0xff000007,"a moved condition looks where the original shows the tile");

    /* A room change: each background tile is judged in the room it belongs to. */
    load("<condition>room,memoryCheckConstant,EB,==,77\n<condition>rim,tileNearby,0,-8," TILE_B "," BG "\n"
         "[room]<background>layer7.png,1,0,0,5\n" T(0,TILE_A,BG,"[!room&rim]") T(8,TILE_A,BG,"[room]") T(16,TILE_A,BG,"")
         T(0,TILE_A,SP,"[room]") T(8,TILE_A,SP,""));
    g_ram[0xeb]=0x77;
    background(10,64,0,1);background(10,150,0,1);background(10,142,1,1);background(10,40,0,1);sprite(30,150,0,1,0);
    render();
    expect(10,150,GREEN,"one screen: the room in memory is every tile's");
    const HdRoomChange rooms={64,0xeb,room_by_line,rim_above};
    hdpack_room_change(&rooms);render();
    expect(10,150,RED,"a tile of the old room is judged by that room");
    expect(10,64,RED,"its neighbour behind the status bar is the room's");
    expect(10,40,GREEN,"the status bar keeps the room in memory");
    expect(30,150,RED,"so do sprites");expect(0,0,0xff000007,"and layers");
    background(10,200,0,1);render();
    expect(10,200,GREEN,"a tile of the new room is judged by that one");
    rim_known=0;render();
    expect(10,64,BLUE,"an unknown neighbour is what the screen shows there");
    rim_known=1;hdpack_room_change(NULL);render();
    expect(10,150,GREEN,"after the change the room in memory counts again");
    g_ram[0xeb]=0;

    /* A status bar over a room: the lines below the split scroll on their own.
     * Each layer row is the image row at top + line + that line's scroll. */
    load("<background>ramp.png,1,1,1,10,8,16\n<background>layer39.png,1,0,0,39,0,-239\n");
    for(int y=0;y<240;y++)hdpack_line_scroll()[y]=(HdJobOffset){0,0};
    for(int y=64;y<240;y++)hdpack_line_scroll()[y].x=100;
    render();
    expect(3,63,RAMP(3+8,63+16),"the lines above the split keep their scroll");
    expect(3,64,RAMP(3+8+100,64+16),"a horizontal split moves only the columns");
    expect(200,200,RAMP(200+8+100,200+16),"a horizontal split holds to the bottom");
    expect(3,239,0xff000027,"a fixed layer covers its own rows only");
    for(int y=64;y<240;y++)hdpack_line_scroll()[y]=(HdJobOffset){0,160};
    render();
    expect(3,64,RAMP(3+8,64+16+160),"a vertical split moves only the rows");
    for(int y=64;y<240;y++)hdpack_line_scroll()[y]=(HdJobOffset){y,240+y/2};
    render();
    expect(9,101,RAMP(9+8+101,101+16+240+50),"every line has its own scroll");
    expect(9,238,RAMP(9+8+238,238+16+240+119),"every line has its own scroll");
    for(int y=0;y<240;y++)hdpack_line_scroll()[y]=(HdJobOffset){0,0};

    /* Many alternatives: the first that holds, whatever condition it is filed under. */
    load("<condition>a,memoryCheckConstant,20,==,1\n<condition>b,memoryCheckConstant,21,==,1\n"
         "<condition>c,memoryCheckConstant,22,==,1\n"
         "[a&b]<background>layer1.png,1,0,0,30\n[b&c]<background>layer2.png,1,0,0,30\n"
         "[!a&c]<background>layer3.png,1,0,0,30\n[a]<background>layer4.png,1,0,0,30\n"
         "<background>layer6.png,1,0,0,30\n[c]<background>layer8.png,1,0,0,30\n");
    for(int m=0;m<8;m++) {
        static const uint32_t shown[8]={6,4,6,1,3,4,2,1};
        g_ram[0x20]=m&1;g_ram[0x21]=m>>1&1;g_ram[0x22]=m>>2&1;render();
        expect(0,0,0xff000000u|shown[m],"the first alternative whose conditions hold");
    }
    memset(g_ram,0,sizeof g_ram);

    /* Greyscale and emphasis act on the finished picture, art and layers included. */
    load(T(0,TILE_A,BG,"") T(32,TILE_A,SP,"") "<background>layer60.png,1,0,0,5\n");
    background(0,0,0,1)->tint=HD_TINT_GREY;background(1,0,2,1)->tint=HD_TINT_GREY;
    background(2,0,2,0)->tint=HD_TINT_GREY;background(3,0,0,1)->tint=HD_TINT_RED;
    background(4,0,2,1)->tint=HD_TINT_GREEN;background(5,0,0,1);sprite(5,0,0,1,0);s_pixels[5].tint=HD_TINT_BLUE;
    background(6,0,0,1)->tint=HD_TINT_GREY|HD_TINT_RED|HD_TINT_GREEN|HD_TINT_BLUE;background(7,0,0,1);
    s_pixels[8].tint=HD_TINT_GREY;
    render();
    expect(0,0,0xff555555,"greyscale takes the mean of the art's channels");
    expect(1,0,0xff202020,"greyscale of an original color");
    expect(2,0,0xff141414,"greyscale of a layer");
    expect(3,0,0xffff0000,"emphasis stops at full brightness");
    expect(4,0,0xff1c231c,"an emphasized color gains a tenth, the others lose one");
    expect(5,0,0xffe5e5ff,"emphasis of sprite art");
    expect(6,0,0xff4b4b4b,"greyscale comes before emphasis, and the three emphasis bits multiply");
    expect(7,0,RED,"a pixel without a mask keeps its colors");
    expect(8,0,0xff141414,"a pixel without tiles starts from its plain backdrop");

    /* CHR ROM: tiles are numbers, and a tile without rules may borrow another's. */
    chr_rom=1;
    load("<fallback>21,20\n<fallback>31,30\n<fallback>41,40\n"
         T(0,"20",BG,"") "<tile>0,30," BG ",8,0,1,Y\n" T(8,"31",BG,"[hmirror]")
         "<tile>0,40,0F040506,16,0,1,Y\n<tile>0,41,0F070809,8,0,1,Y\n");
    for(int i=0;i<4;i++)background(i,0,0,1)->bg_index=(int[]){0x21,0x31,0x41,0x20}[i];
    render();
    expect(0,0,RED,"a tile without rules uses its fallback's");
    expect(1,0,BG_NATIVE,"rules of its own that fail do not fall back");
    expect(2,0,BLUE,"the fallback's default tile precedes its own");
    expect(3,0,RED,"the fallback itself");

    load("<fallback>12,11\n" T(0,"50",SP,"") T(8,"51","FA111213","") T(16,"52",SP,"")
         "<addition>10,FF000000,2,1,50," SP ",Y\n<addition>11," SP ",3,0,51,FA111213\n"
         "<addition>20," BG ",0,2,52," SP "\n<addition>50," SP ",1,0,52," SP "\n");
    for(int again=0;again<2;again++) {
        sprite(100,100,2,1,0)->index=0x10;
        HdSprite *f=sprite(110,100,2,1,0);f->index=0x10;f->hm=1;f->vm=1;
        HdSprite *g=sprite(114,100,2,1,0);g->index=0x10;g->hm=1;
        sprite(120,100,2,1,0)->index=0x12;
        sprite(130,100,2,1,0)->index=0x10;sprite(132,101,2,1,0)->index=0x77;
        background(140,100,2,1)->bg_index=0x20;
        render();
        expect(100,100,SP_NATIVE,"the source of an addition is drawn as before");
        expect(102,101,RED,"an addition draws its tile beside the source");
        expect(103,101,BLUE,"an added tile may start another");
        expect(108,99,RED,"a flipped source mirrors the distance");
        expect(107,99,NATIVE,"pixels are read in order: one already passed starts none");
        expect(112,101,RED,"a tile flipped across only");
        expect(111,101,BLUE,"passes its flip on");
        expect(123,100,GREEN,"an addition through a fallback, with its own palette byte");
        expect(132,101,SP_NATIVE,"an addition goes behind the sprites already there");
        expect(140,102,BLUE,"a background tile may start one");
        assert(s_pixels[101*256+102].sp_count==0 && s_pixels[101*256+132].sp_count==1);
        memset(s_pixels,0,256*240*sizeof *s_pixels);
        for(int i=0;i<256*240;i++)s_pixels[i].backdrop=BACKDROP;
    }
    chr_rom=0;

    hdpack_unload();
    if(failures)return 1;
    puts("PASS: HD pack rules match Mesen in the direct, layered and published compositors");
    return 0;
}
