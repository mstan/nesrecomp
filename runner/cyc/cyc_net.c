#include "cyc_net.h"
#include "cyc_state.h"
#include "cyc_core.h"
#include "cyc_ring.h"
#include "cyc_session.h"
#include "cyc_trace.h"
#include "cyc_video.h"
#include "hw.h"
#include "nes_netplay_identity.h"
#include "nes_netplay_rb.h"
#include "nes_rb_state.h"
#include "logical_input.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef NESRECOMP_NET_TEST_BOOT
#include "retro_presentation/png.h"
#endif

static NesNetplayInput s_rows[4];
static bool s_replay,s_guest;
static int s_width=256,s_offline_mode=-1,s_offline_width;
static Uint64 s_tick_start;
static uint8_t *s_storage;
static int width_get(char *out,int cap){return snprintf(out,(size_t)cap,"%d",cyc_video_width());}
static int width_apply(const char *v) {
    char *end;long n=strtol(v,&end,10);
    if(end==v||*end||n<256||n>864||(n&1))return 0;
    if(s_offline_mode<0){s_offline_mode=cyc_video_mode();s_offline_width=cyc_video_width();}
    s_width=(int)n;cyc_video_request_width(s_width);cyc_video_apply_pending();return 1;
}
static void width_restore(void) {
    if(s_offline_mode<0)return;
    if(s_offline_mode==NES_VIDEO_STOCK)cyc_video_request_width(s_offline_width);else cyc_video_set_mode(s_offline_mode);
    cyc_video_apply_pending();s_offline_mode=-1;
}
static int timing_get(char *out,int cap){return snprintf(out,cap,"%d:%u",(int)cyc_region(),cyc_extra_scanlines());}
static int timing_apply(const char *v){int region;unsigned lines;char tail;if(sscanf(v,"%d:%u%c",&region,&lines,&tail)!=2||region!=(int)cyc_region()||lines>262)return 0;return cyc_set_extra_scanlines(lines);}
#ifdef NESRECOMP_NET_TEST_BOOT
/* Test target only: both peers independently verify one build-specific fixture.
 * The production target never reads this environment variable or registers it. */
static int fixture_get(char *out,int cap) {
    const char *path=getenv("NES_NET_TEST_BOOT");if(!path||!*path)return snprintf(out,cap,"-");
    FILE *f=fopen(path,"rb");if(!f)return snprintf(out,cap,"missing");
    fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
    if(n<=0||n>8*1024*1024){fclose(f);return snprintf(out,cap,"invalid");}
    uint8_t *p=malloc((size_t)n),d[32];if(!p){fclose(f);return 0;}
    int ok=fread(p,1,(size_t)n,f)==(size_t)n;fclose(f);if(!ok){free(p);return 0;}
    nes_sha256(p,(size_t)n,d);free(p);char h[65];for(int i=0;i<32;i++)snprintf(h+i*2,3,"%02x",d[i]);return snprintf(out,cap,"%s",h);
}
static int fixture_apply(const char *v){char mine[96];fixture_get(mine,sizeof mine);return !strcmp(v,mine)&&strcmp(v,"missing")&&strcmp(v,"invalid");}
#endif
void nes_runner_register_session_keys(void){
    nes_netplay_register_input_contract();
#ifdef NESRECOMP_NET_TEST_BOOT
    if(!nes_netplay_session_has("fixture"))nes_netplay_session_register("fixture",fixture_get,fixture_apply,NULL);
#endif
    if(!nes_netplay_session_has("timing"))nes_netplay_session_register("timing",timing_get,timing_apply,NULL);
    if(!nes_netplay_session_has("vw"))nes_netplay_session_register("vw",width_get,width_apply,width_restore);
}
static void publish(const NesNetplayInput *rows,int slots,int replay) {
    memset(s_rows,0,sizeof s_rows);if(slots>4)slots=4;if(slots>0)memcpy(s_rows,rows,(size_t)slots*sizeof *rows);
    s_replay=replay!=0;
    cyc_audio_output_unobserved(CYC_AUDIO_UNOBSERVED_REPLAY,s_replay&&!cyc_session_audio_consumers());
    cyc_picture_unobserved(CYC_PICTURE_UNOBSERVED_REPLAY,s_replay);
}
static void resim(int begin){(void)begin;/* each admitted frame carries its replay flag */}
void cyc_net_prepare(NesNetplayConfig *cfg) {
    if(!nes_netplay_take_pending_config(cfg))nes_netplay_config_defaults(cfg);
    nes_netplay_config_apply_env(cfg);s_guest=cfg->enabled&&(cfg->spectator||cfg->local_slot!=0);
}
int cyc_net_start(const NesNetplayConfig *cfg,const char *rom) {
    s_replay=false;memset(s_rows,0,sizeof s_rows);
    if(!cfg->enabled)return 0;
    nes_runner_register_session_keys();
    if(!nes_netplay_identity_set_rom_file(rom))return -1;
    nes_rb_state_invalidate();
    nes_netplay_set_publish_hook(publish);nes_netplay_set_resim_hook(resim);
    return nes_netplay_start(cfg);
}
int cyc_net_boot(void) {
    if(!nes_netplay_active())return 0;
    /* The sealed c2 profile hashes complete frame-boundary machine images.
     * A per-bus diagnostic trace is redundant and forces the slow clock.
     * Every peer fixes this choice before the boot/admission barrier. */
    cyc_trace_enabled=false;
    cyc_trace_hash=0;cyc_trace_cycle=0;
    cyc_audio_enable(cyc_session_audio_rate(48000));
    cyc_video_apply_pending();
    memset(g_logical_input,0,4);memset(g_game_input,0,sizeof g_game_input);nes_rb_state_invalidate();
    int boot=nes_netplay_boot_barrier();
#ifdef NESRECOMP_NET_TEST_BOOT
    const char *fixture=getenv("NES_NET_TEST_BOOT");
    if(!boot&&fixture&&*fixture) {
        char why[256];if(!cyc_state_load_file(fixture,why,sizeof why)){fprintf(stderr,"[netplay test] fixture: %s\n",why);return -1;}
        cyc_session_state_loaded();nes_rb_state_invalidate();
        fprintf(stderr,"NET_TEST_BOOT preadmission_digest=%08x\n",nes_rb_state_digest_master());
    }
#endif
    return boot;
}
static uint8_t test_pad(uint8_t local) {
    const char *v=getenv("NES_NET_TEST_PAD");if(!v||!*v)return local;
    char *end;unsigned seed=(unsigned)strtoul(v,&end,10),start=90;
    if(*end==':')start=(unsigned)strtoul(end+1,NULL,10);
    unsigned tick=nes_netplay_sim_tick();if(tick<start)return 0;
    unsigned t=tick-start;if(seed==0&&t<6)return 0x10;if(t<60)return 0;
    uint8_t b=0x01;if((t+seed*17)%180>150)b=0x02;
    if((t+seed*11)%51<13)b|=0x80;if((t+seed*7)%80<65)b|=0x40;return b;
}
static int admit_staged(void) {
    const char *ticks=getenv("NES_NET_MATCH_TICKS");
    if(ticks&&atoi(ticks)>0&&nes_netplay_sim_tick()>=(uint32_t)atoi(ticks))nes_netplay_request_quiesce();
    if(cyc_net_leaving())return NES_NETPLAY_ADMIT_STALL;
    int a=nes_netplay_poll_admit();
    if(a){nes_rb_state_invalidate();s_tick_start=SDL_GetPerformanceCounter();}
    return a;
}
int cyc_net_admit_game(uint8_t local,uint32_t game) {
    nes_netplay_stage_local(nes_netplay_input(test_pad(local),game));
    return admit_staged();
}
int cyc_net_admit_players(const uint8_t pads[4],const uint32_t game[4],bool muted) {
    int first=nes_netplay_input_player(),count=nes_netplay_local_player_count();
    if(!nes_netplay_bundled_inputs())count=1;
    NesNetplayInput inputs[3]={0};
    for(int i=0;i<count&&i<3;i++) {
        int p=first+i;
        if(!muted&&p>=0&&p<4)inputs[i]=nes_netplay_input(i?pads[p]:test_pad(pads[p]),game[p]);
    }
    if(nes_netplay_bundled_inputs())nes_netplay_stage_local_players(inputs);
    else nes_netplay_stage_local(inputs[0]);
    return admit_staged();
}
int cyc_net_admit(uint8_t local) {return cyc_net_admit_game(local,0);}
void cyc_net_input(uint8_t buttons[2]) {
    uint8_t pads[4];uint32_t game[4];
    for(int i=0;i<4;i++){pads[i]=(uint8_t)s_rows[i];game[i]=(s_rows[i]>>8)&3u;}
    cyc_session_game_input(game,4);
    cyc_session_logical_input(pads,4);buttons[0]=pads[0];buttons[1]=pads[1];cyc_session_input(buttons);
    cyc_set_controller(0,buttons[0]);cyc_set_controller(1,buttons[1]);
}
void cyc_net_finish(void) {
    nes_rb_state_invalidate();nes_netplay_rb_note_tick_cost(s_replay,(SDL_GetPerformanceCounter()-s_tick_start)*1000000.0/SDL_GetPerformanceFrequency());
#ifdef NESRECOMP_NET_TEST_BOOT
    /* Replays replace this same-tick capture, matching the regression
     * harness's confirmed-tick image contract. Absent in production builds. */
    const char *tick=getenv("NES_NET_SHOT_TICK");
    if(tick&&nes_netplay_sim_tick()==(uint32_t)strtoul(tick,NULL,10)){
        const char *path=getenv("NES_NET_SHOT_STATE");
        if(path&&*path){size_t n=0;const uint8_t* image=nes_rb_state_image(&n);FILE* f=fopen(path,"wb");
            if(!f||!image||fwrite(image,1,n,f)!=n)fprintf(stderr,"[netplay test] tick capture failed\n");
            if(f)fclose(f);}
        path=getenv("NES_NET_SHOT_PATH");
        if(path&&*path&&rp_png_write_argb(path,cyc_frame_argb(),256,240,256)!=0)fprintf(stderr,"[netplay test] picture capture failed\n");
    }
#endif
    nes_netplay_frame_end();
}
bool cyc_net_replaying(void){return s_replay;}
bool cyc_net_leaving(void){return nes_netplay_quiesced()||nes_netplay_return_to_lobby_requested(NULL);}
bool cyc_net_guest(void){return s_guest;}
void cyc_net_shutdown(void) {
    if(nes_netplay_active()) {
        const char *path=getenv("NES_NET_FINAL_STATE");
        if(path&&*path) {
            size_t n=0;const uint8_t *image=nes_rb_state_image(&n);FILE *f=fopen(path,"wb");
            if(!f||!image||fwrite(image,1,n,f)!=n)fprintf(stderr,"[cycle rollback] cannot write final state %s\n",path);
            if(f)fclose(f);
        }
        nes_netplay_log_summary();
        fprintf(stderr,"NET_NATIVE_INTERVALS cycles=%llu spans=%llu\n",
            (unsigned long long)hw_native_interval_cycles,(unsigned long long)hw_native_interval_spans);
    }
    nes_netplay_shutdown();s_replay=false;
    cyc_audio_output_unobserved(CYC_AUDIO_UNOBSERVED_REPLAY,false);
    cyc_picture_unobserved(CYC_PICTURE_UNOBSERVED_REPLAY,false);
    /* Return to the build's offline policy only after the match has ended. */
    cyc_apu_operation_select(cyc_apu_operation_available());
    cyc_native_wait_select(cyc_native_wait_available());
}
const uint8_t *cyc_net_sram(size_t *len) {
    uint32_t sizes[2]={(uint32_t)cyc_nvram_size(0),(uint32_t)cyc_nvram_size(1)};
    *len=8+(size_t)sizes[0]+sizes[1];uint8_t *p=(uint8_t *)realloc(s_storage,*len);
    if(!p)return NULL;s_storage=p;memcpy(p,sizes,8);
    if((sizes[0]&&!cyc_nvram_export(0,p+8,sizes[0]))||(sizes[1]&&!cyc_nvram_export(1,p+8+sizes[0],sizes[1])))return NULL;
    return p;
}
bool cyc_net_sram_load(const void *data,size_t len) {
    uint32_t sizes[2];if(!data||len<8)return false;memcpy(sizes,data,8);
    if(sizes[0]!=cyc_nvram_size(0)||sizes[1]!=cyc_nvram_size(1)||len!=8+(size_t)sizes[0]+sizes[1])return false;
    const uint8_t *p=(const uint8_t *)data;
    return (!sizes[0]||cyc_nvram_import(0,p+8,sizes[0]))&&(!sizes[1]||cyc_nvram_import(1,p+8+sizes[0],sizes[1]));
}
