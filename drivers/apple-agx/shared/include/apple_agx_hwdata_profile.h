#ifndef APPLE_AGX_HWDATA_PROFILE_H
#define APPLE_AGX_HWDATA_PROFILE_H
#include "apple_agx_firmware_io.h"
#include "apple_agx_hwdata_profile_abi.h"
#include "apple_agx_hwdata_profile.generated.h"

typedef const unsigned char *(*AGX_HWDATA_READ_PROPERTY)(void *,const char *,unsigned int *);
static inline unsigned char AgxHwdataInputsMatch(AGX_HWDATA_READ_PROPERTY read,void *ctx) {
    unsigned int i,j;
    if(!read) return 0;
    for(i=0;i<AGX_HWDATA_INPUT_COUNT;i++) {
        const AGX_HWDATA_INPUT *e=&AgxHwdataInputs[i];
        unsigned int length=0;
        const unsigned char *p=read(ctx,e->Name,&length);
        if(e->Length==0xffffffffu){if(p)return 0;continue;}
        if(!p || length!=e->Length) return 0;
        for(j=0;j<length;j++)if(p[j]!=e->Bytes[j])return 0;
    }
    return 1;
}
static inline unsigned char AgxHwdataReceiptValid(const AGX_HWDATA_RECEIPT *r,
    unsigned long long epoch,unsigned long long root) {
    unsigned int i;
    if(!r || sizeof(*r)!=64 || r->Magic!=AGX_HWDATA_RECEIPT_MAGIC ||
       r->Version!=1 || r->Bytes!=64 || r->Chip!=0x8103 || !epoch ||
       r->Epoch!=epoch || !root || root>=1ULL<<40 || (root&0x3fffULL) || r->Root!=root)
        return 0;
    for(i=0;i<32;i++)if(r->ProfileId[i]!=AgxHwdataProfileId[i])return 0;
    return 1;
}
static inline unsigned char AgxHwdataReceiptWord(const AGX_HWDATA_RECEIPT *r,
    unsigned long long offset,unsigned long long *value,unsigned char write,unsigned width) {
    unsigned int bytes,i;
    if(!r || !value || write || width>3) return 0;
    bytes=1u<<width;
    if((offset&(bytes-1)) || offset>64u-bytes) return 0;
    *value=0;
    for(i=0;i<bytes;i++)*value|=(unsigned long long)((const unsigned char *)r)[offset+i]<<(i*8);
    return 1;
}
static inline unsigned char AgxHwdataReadReceipt(AGX_FW_IO_READ64 read,void *ctx,
    unsigned long long epoch,unsigned long long root,AGX_HWDATA_RECEIPT *out) {
    AGX_HWDATA_RECEIPT a={0},b={0};
    unsigned i;
    if(!out) return 0;
    *out=(AGX_HWDATA_RECEIPT){0};
    if(!read) return 0;
    for(i=0;i<64;i+=8)AgxFwIoPut((unsigned char *)&a+i,read(ctx,AGX_HWDATA_RECEIPT_OFFSET+i),8);
    for(i=0;i<64;i+=8)AgxFwIoPut((unsigned char *)&b+i,read(ctx,AGX_HWDATA_RECEIPT_OFFSET+i),8);
    for(i=0;i<64;i++)if(((unsigned char *)&a)[i]!=((unsigned char *)&b)[i])return 0;
    if(!AgxHwdataReceiptValid(&a,epoch,root)) return 0;
    *out=a;
    return 1;
}
static inline unsigned char AgxHwdataMaterialize(const AGX_HWDATA_RECEIPT *r,
    const AGX_FW_IO_MANIFEST *io,unsigned long long epoch,unsigned long long root,
    void *a,unsigned long long a_bytes,void *b,unsigned long long b_bytes) {
    unsigned int i;
    unsigned char *a_data=a,*b_data=b;
    unsigned long long ap,bp;
    ap=(unsigned long long)a_data;bp=(unsigned long long)b_data;
    if(a_bytes<AGX_HWDATA_A_BYTES || b_bytes<AGX_HWDATA_B_BYTES ||
       ap>~0ULL-AGX_HWDATA_A_BYTES || bp>~0ULL-AGX_HWDATA_B_BYTES ||
       (ap<bp+AGX_HWDATA_B_BYTES && bp<ap+AGX_HWDATA_A_BYTES) ||
       AGX_HWDATA_A_BYTES!=0x421c || AGX_HWDATA_B_BYTES!=0x1884 ||
       !AgxHwdataReceiptValid(r,epoch,root) ||
       !AgxFwIoManifestValid(io,AGX_FW_IO_BYTES,epoch,root)) return 0;
    /* Keep the pointer guard adjacent to stores, after integer overlap analysis. */
    if(a_data==0 || b_data==0) return 0;
    for(i=0;i<AGX_HWDATA_A_BYTES;i++)a_data[i]=AgxHwdataAProfile[i];
    for(i=0;i<AGX_HWDATA_B_BYTES;i++)b_data[i]=AgxHwdataBProfile[i];
    AgxFwIoPut(b_data+0x28,AGX_HWDATA_TIMESTAMP_BASE,8);
    return AgxFwIoEncodeHwdataB(io,AGX_FW_IO_BYTES,epoch,root,b_data,b_bytes);
}
/* PT1: HwDataA perf_tgt_utilization / perf_tgt_utilization_2, both u32
 * percent (m1n1 fw/agx/initdata.py AGXHWDataA, Asahi fw/initdata.rs HwDataA;
 * 85 from the J313 ADT gpu-perf-tgt-utilization). The firmware's pstate
 * controller takes its set point from HwDataA at start, so this runs after
 * AgxHwdataMaterialize and before the firmware is started. */
#define AGX_HWDATA_A_PERF_TGT_UTILIZATION 0x788u
#define AGX_HWDATA_A_PERF_TGT_UTILIZATION_2 0x7ecu
#define AGX_HWDATA_PERF_TGT_PROFILE 85u
#define AGX_HWDATA_PERF_TGT_MIN 50u
static inline unsigned char AgxHwdataPerfTargetValid(unsigned int percent) {
    return percent>=AGX_HWDATA_PERF_TGT_MIN && percent<=AGX_HWDATA_PERF_TGT_PROFILE;
}
/* 1: both words hold percent. 0: nothing was written (percent out of range,
 * short or missing object, or a profile whose two words are not the ADT
 * value this lever was derived for). Byte stores only: the object is
 * firmware-shared write-combined memory (EXP2270). */
static inline unsigned char AgxHwdataPerfTargetApply(void *a,unsigned long long a_bytes,
    unsigned int percent) {
    static const unsigned int offsets[2]={AGX_HWDATA_A_PERF_TGT_UTILIZATION,
        AGX_HWDATA_A_PERF_TGT_UTILIZATION_2};
    unsigned char *a_data=a;
    unsigned int i,j;
    if(a_data==0 || a_bytes<AGX_HWDATA_A_BYTES || !AgxHwdataPerfTargetValid(percent)) return 0;
    for(i=0;i<2;i++) {
        if(offsets[i]>AGX_HWDATA_A_BYTES-4u ||
           AgxHwdataAProfile[offsets[i]]!=AGX_HWDATA_PERF_TGT_PROFILE) return 0;
        for(j=1;j<4;j++)if(AgxHwdataAProfile[offsets[i]+j]!=0)return 0;
    }
    for(i=0;i<2;i++) {
        a_data[offsets[i]]=(unsigned char)percent;
        for(j=1;j<4;j++)a_data[offsets[i]+j]=0;
    }
    return 1;
}
/* TH1 (GPU-THERM-1, default absent): the fast-die0 release temperature, in hundredths of a degree C. ONE logical
 * parameter with two firmware copies, both 8000 in the m1n1/Asahi profile (ADT gpu-fast-die0-release-temp absent):
 * HwDataA fast_die0_release_temp_cc (0x8b4, before unk_87c / after the sensor mask; target unk_8cc at 0x908) and
 * Globals = RegionC fast_die0_release_temp (0x8a6c, m1n1 V13_5 InitData_RegionC; target unk_89bc at 0x8a68 just
 * before it, as macOS's run-time update writes target then release). Every reference writes both from one value, so
 * a value goes to BOTH copies or to NEITHER. Range 7500..9380: 9380 = macOS's own ceiling min(target - 500, cfg) with
 * the J313 B0 target 98.80 C; below 7500 is not a release temperature any reference uses. Byte stores only (the
 * objects are firmware-shared write-combined memory, EXP2270). */
#define AGX_HWDATA_A_FAST_DIE0_RELEASE 0x8b4u
#define AGX_HWDATA_A_FAST_DIE0_TARGET 0x908u
#define AGX_REGIONC_FAST_DIE0_TARGET 0x8a68u
#define AGX_REGIONC_FAST_DIE0_RELEASE 0x8a6cu
#define AGX_REGIONC_FAST_DIE_BYTES_MIN 0x8a70u
#define AGX_FAST_DIE0_RELEASE_PROFILE 8000u
#define AGX_FAST_DIE0_TARGET_PROFILE 9880u
#define AGX_FAST_DIE0_RELEASE_MIN 7500u
#define AGX_FAST_DIE0_RELEASE_MAX 9380u
static inline unsigned char AgxFastDieReleaseValid(unsigned int cc) {
    return cc>=AGX_FAST_DIE0_RELEASE_MIN && cc<=AGX_FAST_DIE0_RELEASE_MAX;
}
static inline unsigned int AgxFastDieRd(const unsigned char *p,unsigned int o) {
    return (unsigned int)p[o]|(unsigned int)p[o+1]<<8|(unsigned int)p[o+2]<<16|(unsigned int)p[o+3]<<24;
}
/* 1: both copies hold cc. 0: nothing written in either object (value out of range, missing or short object, or a
 * copy / adjacent target word that is not the profile value this lever was derived for). */
static inline unsigned char AgxFastDieReleaseApply(void *a,unsigned long long a_bytes,
    void *c,unsigned long long c_bytes,unsigned int cc) {
    unsigned char *a_data=a,*c_data=c;
    unsigned int j;
    if(a_data==0 || c_data==0 || a_bytes<AGX_HWDATA_A_BYTES || c_bytes<AGX_REGIONC_FAST_DIE_BYTES_MIN ||
       !AgxFastDieReleaseValid(cc)) return 0;
    if(AgxFastDieRd(AgxHwdataAProfile,AGX_HWDATA_A_FAST_DIE0_RELEASE)!=AGX_FAST_DIE0_RELEASE_PROFILE ||
       AgxFastDieRd(AgxHwdataAProfile,AGX_HWDATA_A_FAST_DIE0_TARGET)!=AGX_FAST_DIE0_TARGET_PROFILE ||
       AgxFastDieRd(a_data,AGX_HWDATA_A_FAST_DIE0_RELEASE)!=AGX_FAST_DIE0_RELEASE_PROFILE ||
       AgxFastDieRd(a_data,AGX_HWDATA_A_FAST_DIE0_TARGET)!=AGX_FAST_DIE0_TARGET_PROFILE ||
       AgxFastDieRd(c_data,AGX_REGIONC_FAST_DIE0_RELEASE)!=AGX_FAST_DIE0_RELEASE_PROFILE ||
       AgxFastDieRd(c_data,AGX_REGIONC_FAST_DIE0_TARGET)!=AGX_FAST_DIE0_TARGET_PROFILE) return 0;
    for(j=0;j<4;j++){
        a_data[AGX_HWDATA_A_FAST_DIE0_RELEASE+j]=(unsigned char)(cc>>(8*j));
        c_data[AGX_REGIONC_FAST_DIE0_RELEASE+j]=(unsigned char)(cc>>(8*j));
    }
    return 1;
}
/* HWS3 (INITDATA-DIFF-13.5, default absent): HwDataShared3 = {unk_0, unk_4, unk_8, table[16], unk_4c} exists twice -
 * HwDataA hws3 at 0x407c and Globals/RegionC hws3 at 0x90f0 (m1n1 fw/agx/initdata.py AGXHWDataShared3 in both
 * AGXHWDataA and InitData_RegionC). The m1n1 Python builder our profile came from enables it (unk_0 = 1, unk_4 = 500,
 * unk_4c = 1) whenever the chip's shared3_tab is not None, and t8103's is [0]*16; Asahi's Rust driver enables it only
 * for a non-empty table (t8112 / t602x) and macOS 13.5 on this J313 (EXP2870 A13 initdata) has all three words 0.
 * AgxHws3OffApply writes macOS's form (the three words 0) to BOTH copies or to NEITHER; guard: both copies hold the
 * builder's form exactly (1 / 500 / unk_8 0 / an all-zero table / 1), in the profile and in the live objects. Byte
 * stores only (firmware-shared write-combined memory, EXP2270). */
#define AGX_HWDATA_A_HWS3 0x407cu
#define AGX_REGIONC_HWS3 0x90f0u
#define AGX_HWS3_BYTES 0x50u
#define AGX_REGIONC_HWS3_BYTES_MIN (AGX_REGIONC_HWS3+AGX_HWS3_BYTES)
static inline unsigned char AgxHws3BuilderForm(const unsigned char *p,unsigned int o) {
    unsigned int i;
    if(AgxFastDieRd(p,o)!=1u || AgxFastDieRd(p,o+4u)!=500u || AgxFastDieRd(p,o+0x4cu)!=1u) return 0;
    for(i=8u;i<0x4cu;i++)if(p[o+i]!=0)return 0; /* unk_8 and the 16-word table */
    return 1;
}
/* 1: both copies are off (macOS's form). 0: nothing written in either object (missing or short object, or a copy
 * that is not the builder's enabled-with-zero-table form this lever was derived for). */
static inline unsigned char AgxHws3OffApply(void *a,unsigned long long a_bytes,void *c,unsigned long long c_bytes) {
    static const unsigned int words[3]={0x0u,0x4u,0x4cu};
    unsigned char *a_data=a,*c_data=c;
    unsigned int i,j;
    if(a_data==0 || c_data==0 || a_bytes<AGX_HWDATA_A_BYTES || c_bytes<AGX_REGIONC_HWS3_BYTES_MIN ||
       AGX_HWDATA_A_HWS3+AGX_HWS3_BYTES>AGX_HWDATA_A_BYTES) return 0;
    if(!AgxHws3BuilderForm(AgxHwdataAProfile,AGX_HWDATA_A_HWS3) || !AgxHws3BuilderForm(a_data,AGX_HWDATA_A_HWS3) ||
       !AgxHws3BuilderForm(c_data,AGX_REGIONC_HWS3)) return 0;
    for(i=0;i<3;i++)for(j=0;j<4;j++){
        a_data[AGX_HWDATA_A_HWS3+words[i]+j]=0;
        c_data[AGX_REGIONC_HWS3+words[i]+j]=0;
    }
    return 1;
}
#endif
