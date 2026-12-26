#ifndef APPLE_AGX_POWER_MODEL_H
#define APPLE_AGX_POWER_MODEL_H
/* CAL1 (CAL1-SOURCE, architect decision 2026-11-21): the GPU power model "as macOS builds it" for this device, one
 * atomic contract, instead of the m1n1 Python builder's hard-coded t8103 constants (max_power 19551, hws1 table,
 * rel_max_powers, leak 1000 / 45) and its two layout defects (power_zones[0] filter words swapped, voltages_sram
 * unused columns filled).
 *
 * macOS 13.5 AGXG13G (offline disassembly, CAL1-SOURCE.md; every formula reproduces the J313 A13 initdata words):
 *  - P[i] = u32(float(V_mV[i]) * scale[i]), scale = {0, 6.3, 8.0, 10.8, 15.0, 19.8, 21.0} (float); max_power = P[top]
 *    (HwDataA max_power_1..8: 0x680 and 0xfc4 float, the other six u32; RegionC/Globals 0x8978 and 0x8a90 u32);
 *  - pwr_pstate_related_k = -(max_pstate * 100) / max_power (float, HwDataA 0x68c);
 *  - rel_max_powers[i] = P[i] * 100 / P[top] (integer, HwDataB 0xf90 + 4 i);
 *  - hws1.table[i] = u32(21e6 / (float(V_mV[i] * f_MHz[i]) * 0.003)), table[0] = 0xffffffff (HwDataA 0x3a9c + 4 i,
 *    RegionC 0x8b0c + 4 i);
 *  - core_leak_coef[0] = 2.0 * (core field + 1), sram_leak_coef[0] = 0.5 * (sram field + 1) from the GPU eFuse word
 *    (physical 0x23d2bc000 + 0x80 on an 8-core part: core bits [11:0], sram bits [21:12]; 7-core: + 0x4e8, bits
 *    [39:28] / [49:40]) (HwDataA 0x416c / 0x418c float);
 *  - power_zones[0] filter_tc_neginv / filter_tc_inv = 1 - 1/tc, 1/tc (HwDataA 0xed0 / 0xed4); m1n1 swapped them;
 *  - voltages_sram[i][1..7] = 0 (HwDataB 0xcd0 + 0x20 i + 4 j); m1n1 fills them with max(850, v).
 * The voltages and frequencies come from the boot configuration snapshot m1n1 copies from the ADT perf-states before
 * guest entry, so the model is per device by construction. Without a plausible eFuse word the leak coefficients keep
 * today's 1000 / 45 and the receipt says so (a machine still boots). No per-unit value lives in this file.
 *
 * Kernel code: no floating point. Float results come from an exact integer float32 emulation (round to nearest even),
 * verified on the host against the C float operations it replaces (tests/agx_power_model_test.c). */
#include "apple_agx_config_snapshot.h"
#include "apple_agx_hwdata_profile.h"

#define AGX_POWER_PSTATES 7u
#define AGX_POWER_FLOAT_6_3 0x40c9999au
#define AGX_POWER_FLOAT_8_0 0x41000000u
#define AGX_POWER_FLOAT_10_8 0x412ccccdu
#define AGX_POWER_FLOAT_15_0 0x41700000u
#define AGX_POWER_FLOAT_19_8 0x419e6666u
#define AGX_POWER_FLOAT_21_0 0x41a80000u
#define AGX_POWER_FLOAT_0_003 0x3b449ba6u
#define AGX_POWER_FLOAT_21E6 0x4ba037a0u
/* the builder profile this lever was derived for (guard words) */
#define AGX_POWER_PROFILE_MAX_POWER 19551u
#define AGX_POWER_PROFILE_MAX_POWER_F 0x4698be00u /* 19551.0 */
#define AGX_POWER_PROFILE_K 0xbcfb676eu
#define AGX_POWER_PROFILE_CORE_LEAK 0x447a0000u /* 1000.0 */
#define AGX_POWER_PROFILE_SRAM_LEAK 0x42340000u /* 45.0 */
#define AGX_POWER_PROFILE_ZONE_NEGINV 0x39188528u
#define AGX_POWER_PROFILE_ZONE_INV 0x3f7ff678u
/* object offsets (m1n1 fw/agx/initdata.py V13_5 G13, checked against the A13 dump) */
#define AGX_POWER_A_K 0x68cu
#define AGX_POWER_A_ZONE0_NEGINV 0xed0u
#define AGX_POWER_A_ZONE0_INV 0xed4u
#define AGX_POWER_A_HWS1 0x3a9cu
#define AGX_POWER_A_CORE_LEAK 0x416cu
#define AGX_POWER_A_SRAM_LEAK 0x418cu
#define AGX_POWER_B_VOLTAGES_SRAM 0xcd0u
#define AGX_POWER_B_REL_MAX_POWERS 0xf90u
#define AGX_POWER_C_MAX_POWER 0x8978u
#define AGX_POWER_C_MAX_POWER_2 0x8a90u
#define AGX_POWER_C_HWS1 0x8b0cu
#define AGX_POWER_C_BYTES_MIN (AGX_POWER_C_HWS1 + 4u * AGX_POWER_PSTATES)
/* plausibility: J313-class voltages and the eFuse field ranges (an unprogrammed 0 or all-ones field is refused) */
#define AGX_POWER_VOLT_MIN 300u
#define AGX_POWER_VOLT_MAX 1500u
#define AGX_POWER_CORE_FIELD_MIN 0x40u
#define AGX_POWER_CORE_FIELD_MAX 0xffeu
#define AGX_POWER_SRAM_FIELD_MIN 0x08u
#define AGX_POWER_SRAM_FIELD_MAX 0x3feu
/* leak source (receipt) */
#define AGX_POWER_LEAK_FALLBACK 0u
#define AGX_POWER_LEAK_FUSE 1u

typedef struct _AGX_POWER_MODEL {
    unsigned int MaxPower, MaxPowerFloat, K;
    unsigned int RelMaxPowers[AGX_POWER_PSTATES];
    unsigned int Hws1[AGX_POWER_PSTATES];
    unsigned int CoreLeak, SramLeak, LeakSource;
} AGX_POWER_MODEL;

/* ---- exact float32 emulation, positive normal values only: M * 2^E with 2^23 <= M < 2^24 ---- */
typedef struct _AGX_F32 { unsigned long long M; int E; } AGX_F32;
/* x * 2^e rounded to 24 significant bits, round to nearest even */
static inline AGX_F32 AgxF32Norm(unsigned long long x,int e) {
    AGX_F32 r;
    unsigned int s=0;
    r.M=0; r.E=0;
    if(x==0) return r;
    while((x>>s)>=(1ull<<24)) s++;
    if(s){
        unsigned long long q=x>>s, rem=x&((1ull<<s)-1ull), half=1ull<<(s-1);
        if(rem>half || (rem==half && (q&1ull))) q++;
        if(q==(1ull<<24)){ q>>=1; s++; }
        r.M=q; r.E=e+(int)s; return r;
    }
    while(x<(1ull<<23)){ x<<=1; e--; }
    r.M=x; r.E=e; return r;
}
static inline AGX_F32 AgxF32FromBits(unsigned int b) {
    AGX_F32 r; r.M=(unsigned long long)((b&0x7fffffu)|0x800000u); r.E=(int)((b>>23)&0xffu)-127-23; return r;
}
static inline unsigned int AgxF32Bits(AGX_F32 v) {
    if(v.M==0) return 0u;
    return (unsigned int)(v.E+127+23)<<23 | (unsigned int)(v.M&0x7fffffu);
}
static inline AGX_F32 AgxF32FromU32(unsigned int n) { return AgxF32Norm(n,0); }
static inline AGX_F32 AgxF32Mul(AGX_F32 a,AGX_F32 b) { return AgxF32Norm(a.M*b.M,a.E+b.E); }
static inline AGX_F32 AgxF32Div(AGX_F32 a,AGX_F32 b) {
    /* (a.M << 39) / b.M carries >= 39 significant bits; the remainder becomes a sticky bit so rounding is exact */
    unsigned long long n=a.M<<39, q=n/b.M, rem=n%b.M;
    return AgxF32Norm((q<<1)|(rem?1ull:0ull),a.E-b.E-39-1);
}
static inline unsigned int AgxF32TruncU32(AGX_F32 v) {
    if(v.M==0) return 0u;
    if(v.E>=0) return v.E>8?0xffffffffu:(unsigned int)(v.M<<v.E);
    return v.E<=-63?0u:(unsigned int)(v.M>>(unsigned)(-v.E));
}

/* ---- the model ---- */
static inline unsigned char AgxPowerModelPerfStatesValid(const APPLE_AGX_CONFIG_SNAPSHOT *s) {
    unsigned int i;
    if(!s || s->PerfStateCount!=AGX_POWER_PSTATES || s->MaxPstate!=AGX_POWER_PSTATES-1u) return 0;
    for(i=0;i<AGX_POWER_PSTATES;i++){
        unsigned int v=s->PerfStates[i].VoltageMv;
        if(v<AGX_POWER_VOLT_MIN || v>AGX_POWER_VOLT_MAX || (i && v<s->PerfStates[i-1].VoltageMv)) return 0;
        if(i && (s->PerfStates[i].FrequencyHz%1000000u || s->PerfStates[i].FrequencyHz<100000000u)) return 0;
    }
    return 1;
}
/* eFuse fields for the part's core count (8: word +0x80, 7: word +0x4e8); 1 when both fields are plausible */
static inline unsigned char AgxPowerLeakFromFuse(unsigned long long word80,unsigned long long word4e8,
    unsigned int cores,unsigned int *core_leak,unsigned int *sram_leak) {
    unsigned int core,sram;
    if(cores==8u){ core=(unsigned int)(word80&0xfffu); sram=(unsigned int)((word80>>12)&0x3ffu); }
    else if(cores==7u){ core=(unsigned int)((word4e8>>28)&0xfffu); sram=(unsigned int)((word4e8>>40)&0x3ffu); }
    else return 0;
    if(core<AGX_POWER_CORE_FIELD_MIN || core>AGX_POWER_CORE_FIELD_MAX ||
       sram<AGX_POWER_SRAM_FIELD_MIN || sram>AGX_POWER_SRAM_FIELD_MAX) return 0;
    if(core_leak) *core_leak=AgxF32Bits(AgxF32FromU32(2u*(core+1u)));
    if(sram_leak){ AGX_F32 h=AgxF32FromU32(sram+1u); h.E-=1; *sram_leak=AgxF32Bits(h); }
    return 1;
}
/* 1: model built from the snapshot's perf-states (+ the eFuse leak when fuse_present and plausible). 0: states refused. */
static inline unsigned char AgxPowerModelBuild(const APPLE_AGX_CONFIG_SNAPSHOT *s,unsigned char fuse_present,
    unsigned long long word80,unsigned long long word4e8,unsigned int cores,AGX_POWER_MODEL *m) {
    static const unsigned int scale[AGX_POWER_PSTATES]={0u,AGX_POWER_FLOAT_6_3,AGX_POWER_FLOAT_8_0,
        AGX_POWER_FLOAT_10_8,AGX_POWER_FLOAT_15_0,AGX_POWER_FLOAT_19_8,AGX_POWER_FLOAT_21_0};
    unsigned int p[AGX_POWER_PSTATES],i;
    if(!m || !AgxPowerModelPerfStatesValid(s)) return 0;
    p[0]=0u;
    for(i=1;i<AGX_POWER_PSTATES;i++)
        p[i]=AgxF32TruncU32(AgxF32Mul(AgxF32FromU32(s->PerfStates[i].VoltageMv),AgxF32FromBits(scale[i])));
    if(!p[AGX_POWER_PSTATES-1u]) return 0;
    m->MaxPower=p[AGX_POWER_PSTATES-1u];
    m->MaxPowerFloat=AgxF32Bits(AgxF32FromU32(m->MaxPower));
    m->K=AgxF32Bits(AgxF32Div(AgxF32FromU32((AGX_POWER_PSTATES-1u)*100u),AgxF32FromU32(m->MaxPower)))|0x80000000u;
    for(i=0;i<AGX_POWER_PSTATES;i++){
        unsigned int mhz=s->PerfStates[i].FrequencyHz/1000000u;
        m->RelMaxPowers[i]=(unsigned int)(((unsigned long long)p[i]*100u)/m->MaxPower);
        m->Hws1[i]=i==0u?0xffffffffu:AgxF32TruncU32(AgxF32Div(AgxF32FromBits(AGX_POWER_FLOAT_21E6),
            AgxF32Mul(AgxF32FromU32(s->PerfStates[i].VoltageMv*mhz),AgxF32FromBits(AGX_POWER_FLOAT_0_003))));
    }
    m->CoreLeak=AGX_POWER_PROFILE_CORE_LEAK; m->SramLeak=AGX_POWER_PROFILE_SRAM_LEAK; m->LeakSource=AGX_POWER_LEAK_FALLBACK;
    if(fuse_present && AgxPowerLeakFromFuse(word80,word4e8,cores,&m->CoreLeak,&m->SramLeak))
        m->LeakSource=AGX_POWER_LEAK_FUSE;
    return 1;
}

static inline unsigned int AgxPowerRd(const unsigned char *p,unsigned int o) {
    return (unsigned int)p[o]|(unsigned int)p[o+1]<<8|(unsigned int)p[o+2]<<16|(unsigned int)p[o+3]<<24;
}
static inline void AgxPowerWr(unsigned char *p,unsigned int o,unsigned int v) {
    unsigned int j; for(j=0;j<4;j++) p[o+j]=(unsigned char)(v>>(8*j)); /* byte stores: write-combined objects (EXP2270) */
}
static const unsigned int AgxPowerMaxPowerU32[6]={0x6a4u,0x73cu,0xe88u,0xe8cu,0xe90u,0xfc8u};
static const unsigned int AgxPowerMaxPowerF32[2]={0x680u,0xfc4u};
static const unsigned int AgxPowerProfileHws1[AGX_POWER_PSTATES]={0xffffffffu,0x7282u,0x50eau,0x370au,0x25beu,0x1c1fu,0x16fbu};
static const unsigned int AgxPowerProfileRelMax[AGX_POWER_PSTATES]={0u,19u,26u,38u,60u,87u,100u};
/* every word this lever writes holds the builder value it was derived for (objects a = HwDataA, b = HwDataB, c = RegionC) */
static inline unsigned char AgxPowerGuard(const unsigned char *a,const unsigned char *b,const unsigned char *c) {
    unsigned int i,j;
    for(i=0;i<6;i++) if(AgxPowerRd(a,AgxPowerMaxPowerU32[i])!=AGX_POWER_PROFILE_MAX_POWER) return 0;
    for(i=0;i<2;i++) if(AgxPowerRd(a,AgxPowerMaxPowerF32[i])!=AGX_POWER_PROFILE_MAX_POWER_F) return 0;
    if(AgxPowerRd(a,AGX_POWER_A_K)!=AGX_POWER_PROFILE_K ||
       AgxPowerRd(a,AGX_POWER_A_ZONE0_NEGINV)!=AGX_POWER_PROFILE_ZONE_NEGINV ||
       AgxPowerRd(a,AGX_POWER_A_ZONE0_INV)!=AGX_POWER_PROFILE_ZONE_INV ||
       AgxPowerRd(a,AGX_POWER_A_CORE_LEAK)!=AGX_POWER_PROFILE_CORE_LEAK ||
       AgxPowerRd(a,AGX_POWER_A_SRAM_LEAK)!=AGX_POWER_PROFILE_SRAM_LEAK) return 0;
    if(c && (AgxPowerRd(c,AGX_POWER_C_MAX_POWER)!=AGX_POWER_PROFILE_MAX_POWER ||
             AgxPowerRd(c,AGX_POWER_C_MAX_POWER_2)!=AGX_POWER_PROFILE_MAX_POWER)) return 0;
    for(i=0;i<AGX_POWER_PSTATES;i++){
        if(AgxPowerRd(a,AGX_POWER_A_HWS1+4u*i)!=AgxPowerProfileHws1[i] ||
           (c && AgxPowerRd(c,AGX_POWER_C_HWS1+4u*i)!=AgxPowerProfileHws1[i]) ||
           AgxPowerRd(b,AGX_POWER_B_REL_MAX_POWERS+4u*i)!=AgxPowerProfileRelMax[i]) return 0;
        /* the builder's fill: every unused column repeats column 0 */
        for(j=1;j<8u;j++)
            if(AgxPowerRd(b,AGX_POWER_B_VOLTAGES_SRAM+0x20u*i+4u*j)!=AgxPowerRd(b,AGX_POWER_B_VOLTAGES_SRAM+0x20u*i))
                return 0;
    }
    return 1;
}
/* 1: the whole model written (HwDataA, HwDataB, Globals/RegionC). 0: nothing written in any object (missing or short
 * object, or a word - in the generated profile or a live object - that is not the builder value this lever was derived
 * for). Run after the HwDataA/B materialisation with the RegionC content complete, before the firmware starts. */
static inline unsigned char AgxPowerModelApply(void *a,unsigned long long a_bytes,void *b,unsigned long long b_bytes,
    void *c,unsigned long long c_bytes,const AGX_POWER_MODEL *m) {
    unsigned char *ad=(unsigned char *)a,*bd=(unsigned char *)b,*cd=(unsigned char *)c;
    unsigned int i,j;
    if(!ad || !bd || !cd || !m || a_bytes<AGX_HWDATA_A_BYTES || b_bytes<AGX_HWDATA_B_BYTES ||
       c_bytes<AGX_POWER_C_BYTES_MIN || !AgxPowerGuard(AgxHwdataAProfile,AgxHwdataBProfile,0) ||
       !AgxPowerGuard(ad,bd,cd)) return 0;
    for(i=0;i<6;i++) AgxPowerWr(ad,AgxPowerMaxPowerU32[i],m->MaxPower);
    for(i=0;i<2;i++) AgxPowerWr(ad,AgxPowerMaxPowerF32[i],m->MaxPowerFloat);
    AgxPowerWr(cd,AGX_POWER_C_MAX_POWER,m->MaxPower);
    AgxPowerWr(cd,AGX_POWER_C_MAX_POWER_2,m->MaxPower);
    AgxPowerWr(ad,AGX_POWER_A_K,m->K);
    for(i=0;i<AGX_POWER_PSTATES;i++){
        AgxPowerWr(ad,AGX_POWER_A_HWS1+4u*i,m->Hws1[i]);
        AgxPowerWr(cd,AGX_POWER_C_HWS1+4u*i,m->Hws1[i]);
        AgxPowerWr(bd,AGX_POWER_B_REL_MAX_POWERS+4u*i,m->RelMaxPowers[i]);
        for(j=1;j<8u;j++) AgxPowerWr(bd,AGX_POWER_B_VOLTAGES_SRAM+0x20u*i+4u*j,0u);
    }
    AgxPowerWr(ad,AGX_POWER_A_CORE_LEAK,m->CoreLeak);
    AgxPowerWr(ad,AGX_POWER_A_SRAM_LEAK,m->SramLeak);
    AgxPowerWr(ad,AGX_POWER_A_ZONE0_NEGINV,AGX_POWER_PROFILE_ZONE_INV);
    AgxPowerWr(ad,AGX_POWER_A_ZONE0_INV,AGX_POWER_PROFILE_ZONE_NEGINV);
    return 1;
}
#endif
