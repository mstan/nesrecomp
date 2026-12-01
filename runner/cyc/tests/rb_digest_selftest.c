/* Independent definition of the simulation-only rollback hash contract. */
#include "nes_rb_state.h"
#include "logical_input.h"
#include "../../src/netplay/nes_netplay_identity.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t reference_hash(const uint8_t *p, size_t n, uint32_t h) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
static void reference(const uint8_t *img, size_t len, NesRbDigest *out) {
    memset(out, 0, sizeof *out);
    if (!img || len < 48) return;
    out->master = reference_hash(img, 32, 2166136261u);
    for (int i = 0; i < 3; ++i) out->part[i] = 2166136261u;
    out->part[0] = reference_hash(img, 32, out->part[0]);
    size_t at = 32, end = len - 16;
    while (end - at >= 8) {
        uint32_t n; memcpy(&n, img + at + 4, 4);
        if (n > end - at - 8) break;
        if (!memcmp(img+at, "AOUT", 4) || !memcmp(img+at, "PIC", 3) || !memcmp(img+at, "MOUT", 4)) { at += 8+n; continue; }
        out->master = reference_hash(img+at, 8+n, out->master);
        int part = !memcmp(img+at, "PPU ", 4) || !memcmp(img+at, "CHRR", 4) ? 1 :
                   !memcmp(img+at, "CPU ", 4) || !memcmp(img+at, "HW  ", 4) || !memcmp(img+at, "CART", 4) ||
                   !memcmp(img+at, "TIME", 4) || !memcmp(img+at, "REGN", 4) ? 0 : 2;
        out->part[part] = reference_hash(img+at, 8+n, out->part[part]); at += 8+n;
    }
    out->master = reference_hash(img+at, len-at, out->master);
    out->part[2] = reference_hash(img+end, 16, out->part[2]);
}
static void check(const uint8_t *image, size_t len) {
    NesRbDigest want, got;
    reference(image, len, &want); nes_rb_digest_image(image, len, &got);
    assert(!memcmp(&want, &got, sizeof got));
}
static uint32_t rng = 0x70925f2bu;
static uint32_t random32(void) { rng ^= rng<<13; rng ^= rng>>17; rng ^= rng<<5; return rng; }
static void capability_contract(void) {
    assert(nes_netplay_cycle_profile("LLE")==1);assert(nes_netplay_cycle_profile("HLE")==4);
    assert(nes_netplay_cycle_profile("FRAME")==8);
    assert(nes_netplay_cycle_profile("NATIVE")==256);
    assert(!strcmp(nes_netplay_cycle_contract("NATIVE"),"cycle-native-c1"));
    assert(nes_netplay_apu_profile(256)==512);
    assert(!strcmp(nes_netplay_profile_contract(512|NES_NET_CAP_NATIVE_WAIT),"cycle-native-apu1-wait1-c1"));
    assert(nes_netplay_profile_compatible(256,256|512,256));
    assert(!nes_netplay_profile_compatible(256,256,4));
    assert(!nes_netplay_profile_compatible(256|4,260,260));
    assert(nes_netplay_profile_choose(256,256|512|NES_NET_CAP_NATIVE_WAIT)==(512|NES_NET_CAP_NATIVE_WAIT));
    assert(nes_netplay_profile_choose(256,256)==256);
    assert(!nes_netplay_cycle_profile(NULL));assert(!nes_netplay_cycle_profile("unknown"));
    assert(!strcmp(nes_netplay_cycle_contract("LLE"),"cycle-lle-c2"));
    assert(!strcmp(nes_netplay_cycle_contract("HLE"),"cycle-hle-c2"));
    assert(!strcmp(nes_netplay_cycle_contract("FRAME"),"cycle-frame-c1"));
    assert(!strcmp(nes_netplay_cycle_contract("unknown"),"cycle-unsupported"));
    assert(nes_netplay_profile_compatible(1,1,1));assert(nes_netplay_profile_compatible(4,4,4));
    assert(nes_netplay_profile_compatible(2,2,2));
    assert(nes_netplay_profile_compatible(8,8,8));
    assert(!nes_netplay_profile_compatible(1,1,4));assert(!nes_netplay_profile_compatible(4,4,1));
    assert(!nes_netplay_profile_compatible(8,8,4));assert(!nes_netplay_profile_compatible(4,4,8));
    assert(!nes_netplay_profile_compatible(0,0,0));
    assert(!nes_netplay_profile_compatible(5,5,5));
    /* The base PPU profile and its native-APU variant are distinct fixed
     * simulation choices. Missing native support must leave a shared portable
     * profile; neither an opposite PPU nor a combined selection is compatible. */
    assert(nes_netplay_apu_profile(1)==16);assert(nes_netplay_apu_profile(4)==32);
    assert(!nes_netplay_apu_profile(2));assert(nes_netplay_apu_profile(8)==64);
    assert(!strcmp(nes_netplay_profile_contract(16),"cycle-lle-apu1-c2"));
    assert(!strcmp(nes_netplay_profile_contract(32),"cycle-hle-apu1-c2"));
    assert(!strcmp(nes_netplay_profile_contract(64),"cycle-frame-apu1-c1"));
    assert(nes_netplay_profile_compatible(16,17,17));
    assert(nes_netplay_profile_compatible(32,36,36));
    assert(!nes_netplay_profile_compatible(32,36,4));
    assert(nes_netplay_profile_compatible(4,36,4));
    assert(!nes_netplay_profile_compatible(16,17,36));
    assert(!nes_netplay_profile_compatible(36,36,36));
    assert(nes_netplay_profile_compatible(64,72,72));
    assert(!nes_netplay_profile_compatible(64,72,8));
    assert(nes_netplay_profile_compatible(8,72,8));
    assert(!nes_netplay_profile_compatible(64,72,36));
    assert(!nes_netplay_profile_compatible(72,72,72));
    assert(!nes_netplay_profile_compatible(128,128,128));
    assert(!nes_netplay_profile_compatible(9,9,9));
    assert(!nes_netplay_profile_compatible(24,24,24));
    assert(!nes_netplay_profile_compatible(40,40,40));
    assert(!nes_netplay_profile_compatible(8,8,16));
    assert(!nes_netplay_profile_compatible(8,8,32));
    /* Wait ownership is orthogonal to the fixed PPU/APU choice. Mixed hosts
     * must choose one common fallback, never an unsupported operation bit. */
    const uint32_t w=NES_NET_CAP_NATIVE_WAIT;
    assert(nes_netplay_profile_choose(8,8|64|w)==(64|w));
    assert(nes_netplay_profile_choose(8,(8|64|w)&(8|64))==64);
    assert(nes_netplay_profile_choose(8,(8|64|w)&(8|w))==(8|w));
    assert(nes_netplay_profile_choose(8,(8|64|w)&8)==8);
    assert(nes_netplay_profile_choose(1,1|w)==(1|w));
    assert(nes_netplay_profile_choose(4,4|32|w)==(32|w));
    assert(nes_netplay_profile_choose(2,2|w)==2);
    assert(!nes_netplay_profile_choose(0,8|w));
    assert(!nes_netplay_profile_choose(64,8|64|w));
    assert(!nes_netplay_profile_choose(8,w));
    assert(nes_netplay_profile_choose(8,8|0x80000000u)==8);
    assert(nes_netplay_profile_compatible(64|w,8|64|w,8|64|w));
    assert(!nes_netplay_profile_compatible(64|w,8|64|w,8|64));
    assert(!nes_netplay_profile_compatible(8|w,8|w,4|w));
    assert(!nes_netplay_profile_compatible(2|w,2|w,2|w));
    assert(!nes_netplay_profile_compatible(8|64|w,8|64|w,8|64|w));
    assert(!nes_netplay_profile_compatible(0x80000008u,0x80000008u,0x80000008u));
    assert(!strcmp(nes_netplay_profile_contract(64|w),"cycle-frame-apu1-wait1-c1"));
    assert(!strcmp(nes_netplay_profile_contract(8|w),"cycle-frame-wait1-c1"));
    assert(!strcmp(nes_netplay_profile_contract(1|w),"cycle-lle-wait1-c2"));
    uint8_t a[32],b[32],again[32];
    nes_netplay_profile_identity("session",64,a);
    nes_netplay_profile_identity("session",64|w,b);assert(memcmp(a,b,32));
    nes_netplay_profile_identity("session",64|w,again);assert(!memcmp(b,again,32));
    nes_netplay_profile_identity("changed",64|w,again);assert(memcmp(b,again,32));
}
static void config_reference(void) {
    char guarded[80];memset(guarded,0x5a,sizeof guarded);
    const char *canonical="nes-session/1\ninput=2:03ff:cycle-lle-c1\nk0=0000000000000000000000000000000000000000000000000000000000000000\nk1=0000000000000000000000000000000000000000000000000000000000000001\nk2=0000000000000000000000000000000000000000000000000000000000000002\nk3=0000000000000000000000000000000000000000000000000000000000000003\n";
    nes_netplay_session_reference(canonical,guarded);
    assert(strlen(guarded)==50);assert(!strcmp(guarded,"sha256:6QmPt6X6ncvahK3Wp3IcUKRR80Cmblu_hqSEMG23dgk"));
    for(int i=51;i<sizeof guarded;i++)assert(guarded[i]==0x5a);
    char changed[512],other[64];snprintf(changed,sizeof changed,"%sx",canonical);
    nes_netplay_session_reference(changed,other);assert(strcmp(guarded,other));
}
extern unsigned rb_test_loaded;
static void input_snapshot(void) {
    uint8_t image[48];size_t n=0;NesRbDigest before,after;
    for(int seat=0;seat<4;seat++){g_logical_input[seat]=(uint8_t)(0x11u<<seat);g_game_input[seat]=(unsigned)seat;}
    nes_rb_state_invalidate();assert(nes_rb_state_save(image,sizeof image,&n)==sizeof image);assert(n==48);
    assert(!memcmp(image+32,"CYCRBIN2",8));
    for(int seat=0;seat<4;seat++)assert(image[44+seat]==seat);
    nes_rb_digest_image(image,n,&before);
    for(int seat=0;seat<4;seat++) {
        image[44+seat]^=1;nes_rb_digest_image(image,n,&after);assert(before.master!=after.master);assert(before.part[2]!=after.part[2]);
        assert(before.part[0]==after.part[0]&&before.part[1]==after.part[1]);image[44+seat]^=1;
    }
    memset(g_logical_input,0,4);memset(g_game_input,0,sizeof g_game_input);
    assert(nes_rb_state_load(image,n));assert(rb_test_loaded==1);
    for(int seat=0;seat<4;seat++){assert(g_logical_input[seat]==(uint8_t)(0x11u<<seat));assert(g_game_input[seat]==seat);}
    image[32]='X';assert(!nes_rb_state_load(image,n));assert(rb_test_loaded==1);
}
static void audio_presentation(void) {
    /* Same simulation, independently drained host PCM queues. */
    uint8_t image[32+8+24+8+32+16]={0};
    uint32_t n=24;memcpy(image+32,"AOUT",4);memcpy(image+36,&n,4);
    n=32;memcpy(image+64,"APU ",4);memcpy(image+68,&n,4);
    NesRbDigest before,after;nes_rb_digest_image(image,sizeof image,&before);
    for(size_t i=40;i<64;i++) {
        image[i]^=0x3b;nes_rb_digest_image(image,sizeof image,&after);
        assert(!memcmp(&before,&after,sizeof before));image[i]^=0x3b;
    }
    /* Hardware APU state and logical input still affect synchronization. */
    for(size_t i=72;i<sizeof image;i++) {
        image[i]^=1;nes_rb_digest_image(image,sizeof image,&after);
        assert(before.master!=after.master && before.part[2]!=after.part[2]);
        assert(before.part[0]==after.part[0] && before.part[1]==after.part[1]);image[i]^=1;
    }
    check(image,sizeof image);
    /* Extra local voice state has the same continuation-only contract. */
    memcpy(image+32,"MOUT",4);nes_rb_digest_image(image,sizeof image,&before);
    for(size_t i=40;i<64;i++) {
        image[i]^=0x7c;nes_rb_digest_image(image,sizeof image,&after);
        assert(!memcmp(&before,&after,sizeof before));image[i]^=0x7c;
    }
    check(image,sizeof image);
    /* The ordinary mod state beside it must remain in the simulation. */
    memcpy(image+32,"MOD ",4);nes_rb_digest_image(image,sizeof image,&before);
    for(size_t i=40;i<64;i++) {
        image[i]^=0x7c;nes_rb_digest_image(image,sizeof image,&after);
        assert(before.master!=after.master&&before.part[2]!=after.part[2]);image[i]^=0x7c;
    }
    check(image,sizeof image);
}
static void picture_presentation(void) {
    /* A picture drawn or skipped (an unobserved frame) never desynchronizes
     * peers; the CPU-visible PPU chunk still does. */
    uint8_t image[32+8+24+8+24+8+32+16]={0};
    uint32_t n=24;memcpy(image+32,"PICI",4);memcpy(image+36,&n,4);
    memcpy(image+64,"PICR",4);memcpy(image+68,&n,4);
    n=32;memcpy(image+96,"PPU ",4);memcpy(image+100,&n,4);
    NesRbDigest before,after;nes_rb_digest_image(image,sizeof image,&before);
    for(size_t i=40;i<96;i++) {
        if(i>=64&&i<72)continue;
        image[i]^=0x5a;nes_rb_digest_image(image,sizeof image,&after);
        assert(!memcmp(&before,&after,sizeof before));image[i]^=0x5a;
    }
    for(size_t i=104;i<136;i++) {
        image[i]^=1;nes_rb_digest_image(image,sizeof image,&after);
        assert(before.master!=after.master && before.part[1]!=after.part[1]);
        assert(before.part[0]==after.part[0] && before.part[2]==after.part[2]);image[i]^=1;
    }
    check(image,sizeof image);
}
int main(void) {
    input_snapshot();config_reference();capability_contract();audio_presentation();picture_presentation();
    uint8_t *image = malloc(1024 * 1024); assert(image);
    check(NULL, 0); check(NULL, 100);
    for (size_t n = 0; n < 80; ++n) { memset(image, 0xff, 80); check(image, n); }
    const char tags[][5] = { "CPU ", "HW  ", "CART", "TIME", "REGN", "PPU ", "PICI", "PICL", "PICB", "PICR", "CHRR", "APU ", "AOUT", "MOD ", "MOUT", "END ", "????" };
    for (unsigned test = 0; test < 500; ++test) {
        size_t n = 32;
        for (size_t i = 0; i < 32; ++i) image[i] = (uint8_t)random32();
        for (unsigned chunk = 0, count = random32()%30; chunk < count; ++chunk) {
            uint32_t len = random32()%8192;
            memcpy(image+n, tags[random32()%(sizeof tags/sizeof tags[0])], 4);
            memcpy(image+n+4, &len, 4); n+=8;
            for (uint32_t i = 0; i < len; ++i) image[n++] = (uint8_t)random32();
        }
        for (unsigned i = 0; i < 16; ++i) image[n++] = (uint8_t)random32();
        check(image, n);
        for (unsigned i = 0; i < 5; ++i) check(image, random32()%n);
        if (n >= 52) {
            uint32_t bad = UINT32_MAX; memcpy(image+36, &bad, 4); check(image, n);
        }
    }
    free(image); puts("rollback digest: exact master and partitions, valid/malformed/truncated inputs");
    return 0;
}
