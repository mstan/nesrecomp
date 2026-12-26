/* Assertions remain active in release test builds. */
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int active;
int hdpack_active(void){return active;}
int hdpack_scale(void){return active?2:1;}
#include "../../include/hdpack.h"
#include "../cyc_hdpack_state.inc"

static int validate_checked(unsigned part,const uint8_t *buf,int len) {
    uint64_t before=presentation_epoch;
    bool valid=presentation_valid;
    int result=validate_part(part,buf,len);
    assert(presentation_epoch==before && presentation_valid==valid);
    return result;
}

static int load_checked(unsigned part,const uint8_t *buf,int len) {
    uint64_t before=presentation_epoch;
    presentation_valid=true; /* stand in for a cached picture from the discarded future */
    int result=load_part(part,buf,len);
    assert(presentation_epoch==before+(result?UINT64_C(1):UINT64_C(0)));
    assert(presentation_valid==(result?false:true));
    return result;
}

static void check_epoch_free_save(unsigned part,const uint8_t *bytes,int len,
                                  uint8_t *scratch,int cap) {
    uint64_t changed=presentation_epoch^UINT64_C(0x9e3779b97f4a7c15);
    presentation_epoch=changed;
    assert(save_part(part,scratch,cap)==len && !memcmp(bytes,scratch,(size_t)len));
    assert(presentation_epoch==changed);
}

int main(void) {
    uint8_t *buf=malloc(1024*1024),*again=malloc(1024*1024),*expected=malloc(1024*1024);
    assert(buf && again && expected);
    size_t full_total=0,compact_total=0;
    for(unsigned part=0;part<5;part++) {
        uint8_t *data=part==4?(void *)&pipeline:(void *)&recorded[part*256*60];
        size_t size=part==4?sizeof pipeline:sizeof recorded/4;
        memset(data,0,size);active=0;
        int n=save_part(part,buf,1024*1024);assert(n==(int)sizeof(HdStateHeader));
        full_total+=size+sizeof(HdStateHeader);compact_total+=n;
        assert(validate_checked(part,buf,n));assert(save_part(part,again,n)==n && !memcmp(buf,again,n));
        assert(save_part(part,again,n-1)==-1);
        memset(data,0x7f,size);assert(load_checked(part,buf,n));
        memset(expected,0,size);assert(!memcmp(data,expected,size));
        assert(!presentation_valid);
        check_epoch_free_save(part,buf,n,again,1024*1024);
        for(int len=0;len<n;len++)assert(!validate_checked(part,buf,len));
        assert(!validate_checked(part,buf,n+1));assert(!validate_checked(part,NULL,0));
        assert(!load_checked(part,buf,n-1));
        HdStateHeader good;memcpy(&good,buf,sizeof good);
        for(unsigned field=0;field<5;field++) {
            HdStateHeader bad=good;
            if(field==0)bad.version=17;
            if(field==1)bad.active=1;
            if(field==2)bad.scale=2;
            if(field==3)bad.part=part+1;
            if(field==4)bad.fingerprint[19]^=1;
            memcpy(buf,&bad,sizeof bad);memset(data,1,size);memcpy(expected,data,size);
            assert(!load_checked(part,buf,n));assert(!memcmp(expected,data,size));
        }
        memcpy(buf,&good,sizeof good);active=1;assert(!load_checked(part,buf,n));active=0;
        /* Both ends, word boundaries, and scattered native-byte changes must
         * force the full representation, including bytes in struct padding. */
        const size_t fixed[]={0,1,7,8,9,15,16};
        for(unsigned trial=0;trial<42;trial++) {
            size_t pos=trial<7?fixed[trial]:trial==7?size-1:(trial*2654435761u)%size;
            int full;
            /* Any nonzero byte but an ill-formed sprite reference round-trips. */
            for(;;pos=(pos+1)%size) {
                memset(data,0,size);data[pos]=1;
                full=save_part(part,buf,1024*1024);
                if(validate_checked(part,buf,full))break;
            }
            assert(full==(int)(sizeof(HdStateHeader)+size));
            assert(!memcmp(buf+sizeof(HdStateHeader),data,size));assert(validate_checked(part,buf,full));
            memcpy(expected,data,size);memset(data,0x7f,size);
            assert(load_checked(part,buf,full));assert(!memcmp(data,expected,size));
            if(!trial)check_epoch_free_save(part,buf,full,again,1024*1024);
            assert(save_part(part,again,full-1)==-1);
        }
        /* Active records retain the original complete format, even if zero. */
        active=1;memset(data,0,size);
        int full=save_part(part,buf,1024*1024);assert(full==(int)(sizeof(HdStateHeader)+size));
        HdStateHeader h;memcpy(&h,buf,sizeof h);assert(h.version==8 && h.active==1);
        assert(load_checked(part,buf,full));
        check_epoch_free_save(part,buf,full,again,1024*1024);
        active=0;assert(!load_checked(part,buf,full));
    }
    static const struct {uint16_t sp[HD_PIXEL_SPRITES];bool ok;} refs[]={
        {{0x8000},true},{{0x8000,0x81ff,0x8009,0x8012},true},{{0x1ff},false},{{0,0x8000},false},
        {{0x8000,0,0x8000},false},{{0x8200},false}};
    active=1;
    for(unsigned i=0;i<sizeof refs/sizeof refs[0];i++) {
        memset(recorded,0,sizeof recorded);memcpy(recorded[17].sp,refs[i].sp,sizeof refs[i].sp);
        int n=save_part(0,buf,1024*1024);assert(validate_checked(0,buf,n)==(refs[i].ok?1:0));
    }
    memset(recorded,0,sizeof recorded);
    /* Ring heads index their rings: refuse any other value. */
    for(unsigned i=0;i<4;i++) {
        memset(&pipeline,0,sizeof pipeline);
        pipeline.bg_head=i<2?15+i:0;pipeline.color_head=i<2?0:1+i;
        int n=save_part(4,buf,1024*1024);assert(validate_checked(4,buf,n)==(i&1?0:1));
    }
    memset(&pipeline,0,sizeof pipeline);
    printf("HD state exact_payload_roundtrips=210 full_bytes=%zu compact_bytes=%zu saved_bytes=%zu\n",full_total,compact_total,full_total-compact_total);
    free(buf);free(again);free(expected);return 0;
}
