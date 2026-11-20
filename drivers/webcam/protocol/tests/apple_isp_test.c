/* Host test for the Apple ISP protocol library.
 * Reference values are the m1n1 proxyclient traces quoted in
 * proxyclient/m1n1/fw/isp/{isp_base,isp_cmd,isp_vid,__init__}.py (t8103,
 * macOS 12.3 firmware) and the Asahi t8103/isp-imx248 device tree. */
#include "apple_isp.h"
#include "apple_isp_diag.h"
#include "j313_isp_machine.generated.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
/* Tables under test: the reference machine's SoC and sensor.  The protocol
 * code itself receives them as data (ops->soc, cfg, sensor). */
static const struct aisp_soc *S;
static const struct aisp_sensor *SENSOR;
#define CHECK(x)                                                                    \
    do {                                                                            \
        checks++;                                                                   \
        if (!(x)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); \
            exit(1);                                                                \
        }                                                                           \
    } while (0)

static uint32_t rd32(const uint8_t *p, size_t off)
{
    return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) | ((uint32_t)p[off + 2] << 16) |
           ((uint32_t)p[off + 3] << 24);
}

static void expect_words(const struct aisp_cmd *c, const uint32_t *w, size_t n)
{
    CHECK(c->len >= n * 4);
    for (size_t i = 0; i < n; i++) {
        if (rd32(c->buf, 4 * i) != w[i]) {
            fprintf(stderr, "%s word %zu: got 0x%x want 0x%x\n", aisp_opcode_name(c->opcode), i,
                    rd32(c->buf, 4 * i), w[i]);
            exit(1);
        }
    }
}

/* ------------------------------------------------------- reference seg -- */
static const struct aisp_segment ref_seg[2] = {
    {0x8009e8000ull, 0x0, 0, 0x9b4000},      /* text: m1n1 isp_base.py comment */
    {0x8019b8000ull, 0x9b4000, 0, 0x41c000}, /* data */
};

static void test_messages(void)
{
    struct aisp_msg m = {{0x1813140, 0x280, 0x30000000, 0, 0, 0, 0, 0x8877665544332211ull}}, r;
    uint8_t b[AISP_MSG_SIZE];
    aisp_msg_pack(&m, b);
    CHECK(rd32(b, 0) == 0x1813140 && rd32(b, 8) == 0x280 && rd32(b, 16) == 0x30000000);
    CHECK(b[56] == 0x11 && b[63] == 0x88);
    aisp_msg_unpack(b, &r);
    CHECK(!memcmp(&m, &r, sizeof(m)));

    struct aisp_msg ack = {{0x1813141, 0, 0x80000000, 0, 0, 0, 0, 0}};
    CHECK(aisp_h2t_acked(0x1813140, &ack));
    CHECK(!aisp_h2t_acked(0x1813140, &m));
    struct aisp_msg empty = {{0x1, 0, 0, 0, 0, 0, 0, 0}};
    CHECK(!aisp_t2h_pending(&empty));
    struct aisp_msg tmack = {{0x3, 0, 0, 0, 0, 0, 0, 0}}; /* TERMINAL_ACK */
    CHECK(!aisp_t2h_pending(&tmack));
    struct aisp_msg tmrsp;
    aisp_tm_reply(&tmrsp);
    CHECK(tmrsp.arg[0] == 1 && tmrsp.arg[1] == 0 && tmrsp.arg[2] == 0);
    struct aisp_msg frame = {{0x3a54000, 0x280, 0x10000000, 0, 0, 0, 0, 0}};
    CHECK(aisp_t2h_pending(&frame));
}

/* Channel table exactly as documented in m1n1 isp_chan.py ISPChannel. */
static void put_desc(uint8_t *d, const char *name, uint32_t type, uint32_t src, uint32_t num,
                     uint32_t iova)
{
    memset(d, 0, AISP_CHAN_DESC_SIZE);
    memcpy(d, name, strlen(name));
    for (int i = 0; i < 4; i++) {
        d[0x40 + i] = (uint8_t)(type >> (8 * i));
        d[0x44 + i] = (uint8_t)(src >> (8 * i));
        d[0x48 + i] = (uint8_t)(num >> (8 * i));
        d[0x50 + i] = (uint8_t)(iova >> (8 * i));
    }
}

static void ref_table(uint8_t *t)
{
    put_desc(t + 0x000, "TERMINAL", 2, 0, 768, 0x1804700);
    put_desc(t + 0x100, "IO", 0, 1, 8, 0x1810700);
    put_desc(t + 0x200, "DEBUG", 0, 1, 8, 0x1810900);
    put_desc(t + 0x300, "BUF_H2T", 0, 2, 64, 0x1810b00);
    put_desc(t + 0x400, "BUF_T2H", 1, 3, 64, 0x1811b00);
    put_desc(t + 0x500, "SHAREDMALLOC", 1, 3, 8, 0x1812b00);
    put_desc(t + 0x600, "IO_T2H", 1, 3, 8, 0x1812d00);
}

static void test_chan_table(void)
{
    uint8_t t[7 * AISP_CHAN_DESC_SIZE];
    struct aisp_chan_table ct;
    ref_table(t);
    CHECK(aisp_chan_table_parse(t, sizeof(t), 7, &ct) == AISP_OK);
    CHECK(ct.ring[AISP_CHAN_TERMINAL].num == 768 && ct.ring[AISP_CHAN_TERMINAL].type == 2);
    CHECK(aisp_ring_doorbell(&ct.ring[AISP_CHAN_IO]) == 0x2);
    CHECK(aisp_ring_doorbell(&ct.ring[AISP_CHAN_BUF_H2T]) == 0x4);
    CHECK(aisp_ring_doorbell(&ct.ring[AISP_CHAN_SHAREDMALLOC]) == 0x8);
    CHECK(aisp_ring_slot_iova(&ct.ring[AISP_CHAN_IO], 3) == 0x1810700 + 3 * 64);
    struct aisp_ring r = ct.ring[AISP_CHAN_IO];
    for (int i = 0; i < 8; i++)
        aisp_ring_advance(&r);
    CHECK(r.cursor == 0);
    /* 768 * 64 = 0xc000, as the m1n1 doc says for TERMINAL. */
    CHECK(ct.ring[AISP_CHAN_TERMINAL].num * AISP_MSG_SIZE == 0xc000);

    CHECK(aisp_chan_table_parse(t, sizeof(t), 6, &ct) == AISP_E_ARG);
    put_desc(t + 0x600, "IO", 1, 3, 8, 0x1812d00); /* duplicate */
    CHECK(aisp_chan_table_parse(t, sizeof(t), 7, &ct) == AISP_E_FORMAT);
    ref_table(t);
    put_desc(t + 0x200, "DEBUG", 0, 1, 0, 0x1810900); /* empty ring */
    CHECK(aisp_chan_table_parse(t, sizeof(t), 7, &ct) == AISP_E_FORMAT);
}

static void test_plan_and_bootargs(void)
{
    uint64_t top;
    CHECK(aisp_fw_heap_top(S, AISP_OS_FW_12_3, &top) == AISP_OK && top == 0x1800000);
    CHECK(aisp_fw_heap_top(S, AISP_OS_FW_13_5, &top) == AISP_OK && top == 0x1000000);
    CHECK(aisp_fw_heap_top(S, AISP_OS_FW_14_7, &top) == AISP_E_REVISION); /* no source yet */
    CHECK(aisp_fw_heap_top(NULL, AISP_OS_FW_13_5, &top) == AISP_E_REVISION);
    CHECK(aisp_fw_heap_top(S, AISP_OS_FW_UNKNOWN, &top) == AISP_E_REVISION);
    CHECK(!aisp_fw_setfile_load64(AISP_OS_FW_12_4) && aisp_fw_setfile_load64(AISP_OS_FW_13_5));

    struct aisp_iova_plan p;
    CHECK(aisp_plan_static(ref_seg, 0x1800000, &p) == AISP_OK);
    CHECK(p.heap_iova == 0xdd0000 && p.heap_size == 0xa30000); /* isp_base.py stage0 */
    CHECK(p.ipc_iova == 0x1804000 && p.ipc_size == 0x1c000);
    struct aisp_stage1_report rep = {7, 0xef40, 1, 0x2200000, 0};
    CHECK(aisp_plan_after_stage1(&rep, S->dart_vm_size, &p) == AISP_OK);
    CHECK(p.extra_iova == 0x1824000 && p.extra_size == 0x2200000);
    CHECK(p.bootargs_iova == 0x1812f80);
    CHECK(p.cmd_iova == 0x1813140);
    CHECK(p.dyn_base == 0x3a28000); /* DART iova_range start in isp_base.py */

    struct aisp_bootargs ba;
    uint8_t raw[AISP_BOOTARGS_SIZE];
    aisp_bootargs_from_plan(&p, 1, &ba);
    aisp_bootargs_pack(&ba, raw);
    CHECK(rd32(raw, 0x08) == 0x1804000 && rd32(raw, 0x10) == 0x1800000 && rd32(raw, 0x18) == 0xe800000);
    CHECK(rd32(raw, 0x20) == 0x1824000 && rd32(raw, 0x28) == 0x2200000 && rd32(raw, 0x30) == 1);
    CHECK(rd32(raw, 0x50) == 0x1c000 && rd32(raw, 0x68) == 0x40 && rd32(raw, 0xa4) == 1);
    CHECK(rd32(raw, 0xbc) == 0x18130f4 && rd32(raw, 0x17c) == 3);
    uint32_t nonzero = 0;
    for (size_t i = 0; i < AISP_BOOTARGS_SIZE; i += 4)
        nonzero += rd32(raw, i) != 0;
    CHECK(nonzero == 11);

    /* 13.5 heap top: shared region = [heap top, 256 MiB) (Asahi rule; the
     * 12.3 trace above is the same rule). */
    CHECK(aisp_plan_static(ref_seg, 0x1000000, &p) == AISP_OK && p.ipc_iova == 0x1004000);
    CHECK(aisp_plan_after_stage1(&rep, S->dart_vm_size, &p) == AISP_OK);
    aisp_bootargs_from_plan(&p, 1, &ba);
    CHECK(ba.shared_base == 0x1000000 && ba.shared_size == 0xf000000);
    CHECK(ba.unk_iova1 == (uint32_t)(p.bootargs_iova + 0x174));
    /* Rejections. */
    CHECK(aisp_plan_static(ref_seg, 0xd00000, &p) == AISP_E_RANGE); /* heap below data end */
    struct aisp_stage1_report bad = rep;
    bad.chan_count = 6;
    CHECK(aisp_plan_static(ref_seg, 0x1800000, &p) == AISP_OK);
    CHECK(aisp_plan_after_stage1(&bad, S->dart_vm_size, &p) == AISP_E_FORMAT);
    bad = rep;
    bad.args_offset = 0x1c000;
    CHECK(aisp_plan_after_stage1(&bad, S->dart_vm_size, &p) == AISP_E_RANGE);
}

static void put64(uint8_t *b, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(v >> (8 * i));
}

static void icfg_patched(uint8_t out[AISP_MACHINE_SIZE])
{
    const uint8_t gen[AISP_MACHINE_SIZE] = TEST_MACHINE_ICFG;
    memcpy(out, gen, AISP_MACHINE_SIZE);
    put64(out + 0x50, ref_seg[0].phys), put64(out + 0x58, ref_seg[0].iova), put64(out + 0x60, ref_seg[0].size);
    put64(out + 0x68, ref_seg[1].phys), put64(out + 0x70, ref_seg[1].iova), put64(out + 0x78, ref_seg[1].size);
    put64(out + 0x80, AISP_OS_FW_13_5);
}

static void test_machine_contract(void)
{
    const uint8_t gen[AISP_MACHINE_SIZE] = TEST_MACHINE_ICFG;
    struct aisp_machine m;
    /* As generated: every boot field still carries its sentinel. */
    CHECK(aisp_machine_decode(gen, sizeof(gen), &m) == AISP_E_STATE);
    uint8_t b[AISP_MACHINE_SIZE];
    icfg_patched(b);
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_OK);
    CHECK(m.soc_id == TEST_MACHINE_SOC_ID && aisp_soc_lookup(m.soc_id) == S);
    CHECK(m.platform_id == 1 && m.temporal_filter == 0 && m.fw == AISP_OS_FW_13_5);
    CHECK(m.dma.low_ipa == 0x100000 && m.dma.low_pa == 0x8a0100000ull && m.dma.ram_end == 0xa00000000ull);
    CHECK(m.seg[0].phys == ref_seg[0].phys && m.seg[1].size == ref_seg[1].size && m.seg[1].iova == 0x9b4000);
    for (unsigned off = 0x50; off <= 0x80; off += 8) {
        icfg_patched(b);
        put64(b + off, 0x4950415400000000ull | (off - 0x48) / 8); /* one field left unpatched */
        CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_STATE);
    }
    icfg_patched(b);
    put64(b + 0x50, 0x850000000ull); /* firmware inside Windows RAM */
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_FORMAT);
    icfg_patched(b);
    put64(b + 0x68, 0x8009ec000ull); /* data overlaps text */
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_FORMAT);
    icfg_patched(b);
    put64(b + 0x80, 99);
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_REVISION);
    icfg_patched(b);
    put64(b + 0x60, 0);
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_FORMAT);
    icfg_patched(b);
    put64(b + 0x08, 2); /* unknown layout version */
    CHECK(aisp_machine_decode(b, sizeof(b), &m) == AISP_E_FORMAT);
    icfg_patched(b);
    CHECK(aisp_machine_decode(b, AISP_MACHINE_SIZE - 1, &m) == AISP_E_ARG);
    CHECK(aisp_soc_lookup(0x6000) == NULL); /* unported SoC: fail closed */
}

static void test_icfg_patch(void)
{
    /* An AML-like blob: junk, the generated ICFG buffer, junk. */
    const uint8_t gen[AISP_MACHINE_SIZE] = TEST_MACHINE_ICFG;
    uint8_t aml[0x200], copy[0x200];
    for (size_t i = 0; i < sizeof(aml); i++)
        aml[i] = (uint8_t)(i * 7 + 3);
    memcpy(aml + 0x40, gen, sizeof(gen));
    memcpy(copy, aml, sizeof(aml));

    /* ADT segment-ranges as iBoot writes them (m1n1 struct adt_segment_ranges). */
    uint8_t adt[2 * AISP_ADT_SEGMENT_SIZE] = {0};
    for (unsigned i = 0; i < 2; i++) {
        put64(adt + 32 * i, ref_seg[i].phys);
        put64(adt + 32 * i + 8, ref_seg[i].iova);
        put64(adt + 32 * i + 16, 0);
        for (int k = 0; k < 4; k++)
            adt[32 * i + 24 + k] = (uint8_t)(ref_seg[i].size >> (8 * k));
    }
    struct aisp_segment seg[2];
    CHECK(aisp_adt_segments(adt, sizeof(adt), seg) == AISP_OK);
    CHECK(seg[0].phys == ref_seg[0].phys && seg[1].iova == ref_seg[1].iova && seg[1].size == ref_seg[1].size);
    CHECK(aisp_adt_segments(adt, 32, seg) == AISP_E_FORMAT);
    CHECK(aisp_adt_segments(adt, sizeof(adt) - 4, seg) == AISP_E_FORMAT);

    enum aisp_os_fw fw;
    CHECK(aisp_fw_from_iboot("iBoot-8422.141.2", &fw) == AISP_OK && fw == AISP_OS_FW_13_5);
    CHECK(aisp_fw_from_iboot("iBoot-8422.141.2.700.1", &fw) == AISP_OK && fw == AISP_OS_FW_13_5);
    CHECK(aisp_fw_from_iboot("iBoot-7459.101.3", &fw) == AISP_OK && fw == AISP_OS_FW_12_3);
    CHECK(aisp_fw_from_iboot("iBoot-7459.121.3", &fw) == AISP_OK && fw == AISP_OS_FW_12_4);
    CHECK(aisp_fw_from_iboot("iBoot-8422.141", &fw) == AISP_E_REVISION);   /* prefix only */
    CHECK(aisp_fw_from_iboot("iBoot-8422.141.2x", &fw) == AISP_E_REVISION);
    CHECK(aisp_fw_from_iboot("iBoot-11881.1.1", &fw) == AISP_E_REVISION);  /* 15.0: no ISP ABI data */

    CHECK(aisp_icfg_patch(aml, sizeof(aml), seg, AISP_OS_FW_13_5) == AISP_OK);
    struct aisp_machine m;
    CHECK(aisp_machine_decode(aml + 0x40, AISP_MACHINE_SIZE, &m) == AISP_OK);
    CHECK(m.seg[0].phys == ref_seg[0].phys && m.seg[1].size == ref_seg[1].size && m.fw == AISP_OS_FW_13_5);
    CHECK(memcmp(aml, copy, 0x40) == 0 && memcmp(aml + 0xc8, copy + 0xc8, sizeof(aml) - 0xc8) == 0);
    /* Already patched: nothing left to patch, table unchanged. */
    memcpy(copy, aml, sizeof(aml));
    CHECK(aisp_icfg_patch(aml, sizeof(aml), seg, AISP_OS_FW_13_5) == AISP_E_FORMAT);
    CHECK(memcmp(aml, copy, sizeof(aml)) == 0);
    /* A duplicated sentinel: all or nothing, the first copy stays a sentinel. */
    memcpy(aml + 0x40, gen, sizeof(gen));
    memcpy(aml + 0x140, gen + 0x50, 8);
    memcpy(copy, aml, sizeof(aml));
    CHECK(aisp_icfg_patch(aml, sizeof(aml), seg, AISP_OS_FW_13_5) == AISP_E_FORMAT);
    CHECK(memcmp(aml, copy, sizeof(aml)) == 0);
    CHECK(aisp_icfg_patch(aml, sizeof(aml), seg, AISP_OS_FW_UNKNOWN) == AISP_E_ARG);
}

static void test_allocator_and_sharedmalloc(void)
{
    struct aisp_iova_alloc a;
    uint64_t i1, i2, i3, sz;
    uint32_t tag;
    aisp_iova_init(&a, 0x3a28000, S->dart_vm_size);
    CHECK(aisp_iova_alloc(&a, 0x18000, 1, &i1) == AISP_OK && i1 == 0x3a28000);
    CHECK(aisp_iova_alloc(&a, 0x4640, 2, &i2) == AISP_OK && i2 == 0x3a28000 + 0x18000 + 0x4000);
    CHECK(aisp_iova_free(&a, i1, &sz, &tag) == AISP_OK && sz == 0x18000 && tag == 1);
    CHECK(aisp_iova_alloc(&a, 0x4000, 3, &i3) == AISP_OK && i3 == 0x3a28000); /* first fit */
    CHECK(aisp_iova_free(&a, 0x1234000, NULL, NULL) == AISP_E_ARG);
    aisp_iova_init(&a, 0x0, 0x10000);
    CHECK(aisp_iova_alloc(&a, 0x10000, 0, &i1) == AISP_OK);
    CHECK(aisp_iova_alloc(&a, 0x4000, 0, &i2) == AISP_E_NOMEM);

    /* SM: RX: Malloc REQ: [0x0, 0x18000, 0x4c4f47] -> name LOG */
    struct aisp_msg req = {{0x0, 0x18000, 0x4c4f47, 0, 0, 0, 0, 0}}, rsp;
    struct aisp_sm_request sm;
    CHECK(aisp_sm_decode(&req, &sm) == AISP_OK && !sm.is_free && sm.size == 0x18000);
    CHECK(!strcmp(sm.name, "LOG"));
    aisp_sm_malloc_reply(0x3a28000, 0xc, &rsp);
    CHECK(rsp.arg[0] == 0x3a28001 && rsp.arg[1] == 0 && rsp.arg[2] == 0xc);
    struct aisp_msg fr = {{0x81664000, 0, 0, 0, 0, 0, 0, 0}};
    CHECK(aisp_sm_decode(&fr, &sm) == AISP_OK && sm.is_free && sm.iova == 0x81664000);
    aisp_sm_free_reply(0x81664000, &rsp);
    CHECK(rsp.arg[0] == 0x81664001 && rsp.arg[2] == 0);
    struct aisp_msg bad = {{0x0, 0x0, 0x1, 0, 0, 0, 0, 0}};
    CHECK(aisp_sm_decode(&bad, &sm) == AISP_E_FORMAT);
}

static void test_buffers_and_frames(void)
{
    /* Buffer list layout: AppleH13CamIn::ISP_SendBuffers_gated traces quoted
     * in m1n1 isp_vid.py, list header per the Asahi driver. */
    struct aisp_buf_entry e[2] = {
        {{0x0754c040, 0x0762d040, 0, 0}, 2, AISP_POOL_RENDERED, 0x16e},
        {{0x056a8000, 0, 0, 0}, 1, AISP_POOL_META, 0x13f},
    };
    uint8_t out[AISP_BUFX_HEADER_SIZE + 2 * AISP_BUFX_ENTRY_SIZE];
    size_t n;
    CHECK(aisp_bufx_pack(e, 2, out, sizeof(out), &n) == AISP_OK && n == sizeof(out));
    CHECK(rd32(out, 0) == 1 && rd32(out, 4) == 0 && rd32(out, 8) == 2 && rd32(out, 12) == 0);
    const uint32_t yuv[16] = {0x0754c040, 0, 0x0762d040, 0, 0, 0, 0, 0,
                              0x40000000, 0x40000000, 0, 0, 2, 1, 0x16e, 0};
    const uint32_t meta[16] = {0x056a8000, 0, 0, 0, 0, 0, 0, 0,
                               0x40000000, 0, 0, 0, 1, 0, 0x13f, 0};
    for (int i = 0; i < 16; i++) {
        CHECK(rd32(out, 0x10 + 4 * i) == yuv[i]);
        CHECK(rd32(out, 0x50 + 4 * i) == meta[i]);
    }
    struct aisp_buf_entry bad = {{0x1000, 0, 0, 0}, 2, 1, 1}; /* 2 planes, 1 address */
    CHECK(aisp_bufx_pack(&bad, 1, out, sizeof(out), &n) == AISP_E_ARG);

    struct aisp_msg m;
    aisp_bufx_request(0x1813140, n, &m); /* short list: minimum message size */
    CHECK(m.arg[0] == 0x1813140 && m.arg[1] == 0x280 && m.arg[2] == 0x30000000);
    aisp_bufx_request(0x1813140, 0x10 + 32 * 0x40, &m);
    CHECK(m.arg[1] == 0x810);

    /* Returned list: same layout.  m1n1 read the first returned NV12 planes
     * at +0x50/+0x58, i.e. entry 1 after a metadata entry. */
    uint8_t ret[0x280] = {0};
    struct aisp_buf_entry two[2] = {
        {{0x056a8000, 0, 0, 0}, 1, AISP_POOL_META, 1},
        {{0x0754c040, 0x0762d040, 0, 0}, 2, AISP_POOL_RENDERED, 2},
    };
    CHECK(aisp_bufx_pack(two, 2, ret, sizeof(ret), &n) == AISP_OK);
    CHECK(rd32(ret, 0x50) == 0x0754c040 && rd32(ret, 0x58) == 0x0762d040);
    struct aisp_msg req = {{0x3a54000, 0x280, 0x10000000, 0, 0, 0, 0, 0}}, rsp;
    struct aisp_buf_entry got[4];
    uint32_t cnt;
    bool rendered;
    CHECK(aisp_bufx_decode(&req, ret, sizeof(ret), got, 4, &cnt, &rendered) == AISP_OK);
    CHECK(cnt == 2 && rendered && got[1].iova[0] == 0x0754c040 && got[1].iova[1] == 0x0762d040);
    CHECK(got[0].pool == AISP_POOL_META && got[1].pool == AISP_POOL_RENDERED && got[1].planes == 2);
    aisp_bufx_reply(&req, &rsp);
    CHECK(rsp.arg[0] == 0x3a54001 && rsp.arg[1] == 0 && rsp.arg[2] == 0x80000000);
    struct aisp_msg unfilled = {{0x3a54000, 0x280, 0x20000000, 0, 0, 0, 0, 0}};
    CHECK(aisp_bufx_decode(&unfilled, ret, sizeof(ret), got, 4, &cnt, &rendered) == AISP_OK && !rendered);
    CHECK(aisp_bufx_decode(&req, ret, sizeof(ret), got, 1, &cnt, &rendered) == AISP_E_FORMAT);
    ret[8] = 0x20; /* 32 entries cannot fit in 0x280 bytes */
    CHECK(aisp_bufx_decode(&req, ret, sizeof(ret), got, 4, &cnt, &rendered) == AISP_E_FORMAT);

    CHECK(aisp_nv12_stride(1280) == 1280 && aisp_nv12_stride(1000) == 1024);
    CHECK(aisp_nv12_luma_size(1280, 720) == 0xe1000); /* m1n1 isp_vid.py ISPFrame */
    CHECK(aisp_nv12_chroma_size(1280, 720) == 0x70800);
}

static void test_commands(void)
{
    struct aisp_soc_addrs soc = S->fw;
    struct aisp_cmd c[AISP_PLAN_MAX];
    uint32_t n;

    /* Command processor start: Asahi isp_start_command_processor. */
    CHECK(aisp_plan_session_start(&soc, c, AISP_PLAN_MAX, &n) == AISP_OK && n == 5);
    CHECK(c[0].opcode == 0x4 && c[1].opcode == 0x11 && c[2].opcode == 0x3204 && c[3].opcode == 0x1c &&
          c[4].opcode == 0x0);
    expect_words(&c[0], (const uint32_t[]){0, 0x4, 1}, 3);
    CHECK(c[0].insize == 0xc && c[0].outsize == 0xc); /* in/out */
    expect_words(&c[1], (const uint32_t[]){0, 0x11, 0x3b704000, 2}, 4);
    CHECK(c[1].insize == 0x10 && c[1].outsize == 0);
    expect_words(&c[2],
                 (const uint32_t[]){0, 0x3204, 0x00014000, 2, 0x00054000, 2, 0x00094000, 2, 0x000d4000, 2,
                                    0x1000, 0x1000, 0x1000, 0x1000},
                 14);
    CHECK(c[2].insize == 0x38 && c[2].outsize == 0);
    /* The m1n1 PMP hexdump, first 0x30 bytes (Asahi struct size). */
    expect_words(&c[3],
                 (const uint32_t[]){0, 0x1c, 0x3b738010, 2, 0x3bc3c000, 2, 0x401, 0x3b73800c, 2, 0x3bc3c000, 2,
                                    0x400},
                 12);
    CHECK(c[3].insize == 0x30 && c[3].len == 0x30);
    CHECK(c[4].insize == 0xc && c[4].outsize == 0);
    CHECK(aisp_plan_session_start(&soc, c, 3, &n) == AISP_E_NOMEM);

    /* Channel configuration: Asahi isp_ch_configure_capture order. */
    struct aisp_stream_cfg cfg = {0};
    cfg.preset = aisp_sensor_preset(SENSOR, 0);
    cfg.soc = S;
    cfg.fps_max_q8 = AISP_FPS_MAX_Q8;
    cfg.fps_min_q8 = AISP_FPS_MIN_Q8;
    cfg.fw = AISP_OS_FW_13_5;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK);
    const uint32_t order[] = {0x24, 0x13b, 0x107, 0x10e, 0x10f, 0x801, 0xb01, 0xb0d, 0xa2f, 0xa3a, 0x820e,
                              0x8206, 0x21a, 0x229, 0x115, 0x208, 0x20a, 0xc100, 0xc102, 0xc113, 0x117, 0x117};
    CHECK(n == sizeof(order) / sizeof(order[0]));
    for (uint32_t i = 0; i < n; i++)
        CHECK(c[i].opcode == order[i]);
    /* Byte checks against the m1n1 hexdumps (same values, Asahi sizes). */
    expect_words(&c[5], (const uint32_t[]){0, 0x801, 0, 8, 8, 0x500, 0x2d0}, 7);
    CHECK(c[5].insize == 0x1c && c[5].len == 0x1c);
    expect_words(&c[6],
                 (const uint32_t[]){0, 0xb01, 0, 0x500, 0x2d0, 1, 0, 0x500, 0x500, 0, 0, 0x2d0, 0, 0x500}, 14);
    CHECK(c[6].insize == 0x38 && c[6].outsize == 0);
    expect_words(&c[14], (const uint32_t[]){0, 0x115, 0, 0x103, 0}, 5);
    expect_words(&c[9], (const uint32_t[]){0, 0xa3a, 0, 0, 1, 1}, 6);
    expect_words(&c[10],
                 (const uint32_t[]){0, 0x820e, 0, 0xb8, 0x2000200, 0x280800, 0xe10028, 0xa0399, 0x3cc02cc}, 9);
    CHECK(c[10].insize == 0x24 && c[10].outsize == 0x24);
    expect_words(&c[12], (const uint32_t[]){0, 0x21a, 0, 0x20}, 4);
    expect_words(&c[13], (const uint32_t[]){0, 0x229, 0, 0x14}, 4);
    expect_words(&c[15], (const uint32_t[]){0, 0x208, 0, 0x1e00}, 4); /* 30 fps */
    expect_words(&c[16], (const uint32_t[]){0, 0x20a, 0, 0xf00}, 4);  /* 15 fps */
    expect_words(&c[17], (const uint32_t[]){0, 0xc100, 0, 1, 0}, 5);   /* J313: filter arg 0 */
    CHECK(c[17].insize == 0x14);
    expect_words(&c[3], (const uint32_t[]){0, 0x10e, 0, 1}, 4);        /* recycle EMPTY_ONLY */
    expect_words(&c[0], (const uint32_t[]){0, 0x24, 0}, 3);
    CHECK(c[0].outsize == 0xc);
    const struct aisp_cmd *pm = &c[20], *pc = &c[21];
    expect_words(pm, (const uint32_t[]){0, 0x117, 0, 0x100000, 0x4640, 0x4640}, 6);
    expect_words(pc, (const uint32_t[]){0, 0x117, 0, 0x100008, 0x4640, 0x4640}, 6); /* = m1n1 trace */
    CHECK(pm->len == 0x9c && pm->insize == 0x9c && pm->outsize == 0x9c && rd32(pm->buf, 0x94) == 1);
    CHECK(rd32(pm->buf, 0x98) == 0);
    CHECK(aisp_fps_q8(30, 1) == AISP_FPS_MAX_Q8 && aisp_fps_q8(15, 1) == AISP_FPS_MIN_Q8);
    CHECK(aisp_fps_q8(15, 4) == 0x3c0); /* m1n1's 1/8 rate */

    struct aisp_msg m;
    aisp_cmd_request(&c[5], 0x1813140, &m);
    CHECK(m.arg[0] == 0x1813140 && m.arg[1] == 0x1c && m.arg[2] == 0);

    /* Setfile: 64-bit load on 13.5, 32-bit before. */
    cfg.setfile_iova = 0x3a2c000;
    cfg.setfile_size = SENSOR->setfile_size;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK && n == 23 && c[1].opcode == 0x111);
    expect_words(&c[1], (const uint32_t[]){0, 0x111, 0, 0x3a2c000, 0, 0x442c}, 6);
    CHECK(c[1].insize == 0x18);
    cfg.fw = AISP_OS_FW_12_3;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK);
    expect_words(&c[1], (const uint32_t[]){0, 0x111, 0, 0x3a2c000, 0x442c}, 5);
    CHECK(c[1].insize == 0x14);
    cfg.setfile_iova = 0x100000000ull;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_E_RANGE);
    cfg.setfile_iova = 0;
    cfg.fw = AISP_OS_FW_13_5;

    /* Other presets keep the crop and change the scaler output and strides. */
    cfg.preset = aisp_sensor_preset(SENSOR, 3);
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK);
    expect_words(&c[5], (const uint32_t[]){0, 0x801, 0, 168, 8, 960, 720}, 7);
    expect_words(&c[6], (const uint32_t[]){0, 0xb01, 0, 640, 480, 1, 0, 640, 640, 0, 0, 480, 0, 640}, 14);
    cfg.preset = aisp_sensor_preset(SENSOR, 5); /* 320 wide: stride rounds up to 320 (5*64) */
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK && rd32(c[6].buf, 0x1c) == 320);
    CHECK(aisp_sensor_preset(SENSOR, 6) == NULL);
    cfg.preset = aisp_sensor_preset(SENSOR, 0);
    cfg.fps_min_q8 = AISP_FPS_MAX_Q8 + 1;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_E_ARG);
    cfg.fps_min_q8 = AISP_FPS_MIN_Q8;
    CHECK(aisp_plan_capture(&cfg, c, 5, &n) == AISP_E_NOMEM);

    struct aisp_cmd one;
    CHECK(aisp_cmd_ch_start(0, &one) == AISP_OK);
    expect_words(&one, (const uint32_t[]){0, 0x100, 0}, 3);
    CHECK(one.insize == 0xc && one.outsize == 0);
    CHECK(aisp_plan_capture_stop(0, c, AISP_PLAN_MAX, &n) == AISP_OK && n == 2);
    CHECK(c[0].opcode == 0x101 && c[1].opcode == 0x104 && c[1].insize == 0xc);
    CHECK(aisp_cmd_suspend(&one) == AISP_OK && one.opcode == 0x21 && one.insize == 8 && one.outsize == 0);
    expect_words(&one, (const uint32_t[]){0, 0x21}, 2);
    CHECK(aisp_cmd_config_get(&one) == AISP_OK && one.insize == 0x1c && one.outsize == 0x1c);
    CHECK(aisp_cmd_ch_info_get(0, &one) == AISP_OK && one.insize == 0x118 && one.outsize == 0x118);
    CHECK(!strcmp(aisp_opcode_name(0x100), "CISP_CMD_CH_START"));
    CHECK(!strcmp(aisp_opcode_name(0x21), "CISP_CMD_SUSPEND"));
    CHECK(aisp_soc_frame_pool(S) == AISP_POOL_RENDERED);

    /* A later SoC with scl1 + lpdp changes opcodes and adds the LPDP tuning
     * without touching the plan code: same table-driven path. */
    struct aisp_soc later = *S;
    later.scl1 = true;
    later.lpdp = true;
    cfg.soc = &later;
    cfg.preset = aisp_sensor_preset(SENSOR, 0);
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK && n == 23);
    CHECK(c[1].opcode == 0x51b && c[6].opcode == 0x80c && c[7].opcode == 0xb09);
    expect_words(&c[1], (const uint32_t[]){0, 0x51b, 0, 1, 15}, 5);
    CHECK(aisp_soc_frame_pool(&later) == AISP_POOL_RENDERED_SCL1);
    cfg.soc = NULL;
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_E_ARG);
}

static void put_words(uint8_t *b, const uint32_t *w, size_t n)
{
    for (size_t i = 0; i < n; i++)
        for (int k = 0; k < 4; k++)
            b[4 * i + (size_t)k] = (uint8_t)(w[i] >> (8 * k));
}

static void test_detection_and_setfile(void)
{
    /* CONFIG_GET reply hexdump quoted in m1n1 isp_cmd.py. */
    uint8_t cfgb[0x1c] = {0};
    put_words(cfgb, (const uint32_t[]){0, 3, 0x016e3600, 1, 0xa, 0, 1}, 7);
    struct aisp_config_info ci;
    CHECK(aisp_config_decode(cfgb, sizeof(cfgb), &ci) == AISP_OK);
    CHECK(ci.timestamp_freq == 24000000 && ci.num_channels == 1);

    /* CH_INFO_GET reply hexdump quoted in m1n1 isp_cmd.py (0x118 bytes). */
    const uint32_t info[] = {
        0x00000000, 0x0000010d, 0x00000000, 0x07da0001, 0x000300ac, 0x00040007, 0x00000005, 0x00000001,
        0x00000248, 0x00000007, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
        0x00000000, 0x00000000, 0x00000000, 0x00010000, 0x00000001, 0x00000000, 0x00000004, 0x00000010,
        0x00000001, 0x00000000, 0x000044c0, 0x00000040, 0x00000001, 0x00000002, 0x00004000, 0x00000040,
        0x00000001, 0x00000000, 0x00000000, 0x00000036, 0x00000000, 0x00000000, 0x000f4240, 0x43430000,
        0x32353032, 0x38513033, 0x59334a56, 0x00303333, 0x00000000, 0x00000008, 0x00000000, 0x00000000,
        0x00000004, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00ff0000,
        0x00000c00, 0x00000000, 0x0000001c, 0x00000640, 0x00000004, 0x00000004, 0x00000000, 0x00000000,
    };
    uint8_t infob[0x118] = {0};
    put_words(infob, info, sizeof(info) / 4);
    struct aisp_ch_info ch;
    CHECK(aisp_ch_info_decode(infob, sizeof(infob), &ch) == AISP_OK);
    CHECK(ch.version == 0x248 && ch.num_presets == 1 && ch.timestamp_freq == 1000000);
    CHECK(!strcmp(ch.module_sn, "CC205230Q8VJ3Y330"));
    infob[4] = 0x0e;
    CHECK(aisp_ch_info_decode(infob, sizeof(infob), &ch) == AISP_E_FORMAT);

    /* Setfile header check (big-endian magic, minimum size). */
    static uint8_t sf[0x442c + 4];
    CHECK(SENSOR->setfile_size == 0x442c && SENSOR->setfile_magic == 0x18200103);
    CHECK(!strcmp(SENSOR->setfile_name, "isp_1820_01XX.dat") && !strcmp(SENSOR->name, "IMX248"));
    CHECK(aisp_sensor_lookup(0x558) == NULL && aisp_sensor_preset(SENSOR, SENSOR->preset_count) == NULL);
    uint32_t sz;
    sf[0] = 0x18, sf[1] = 0x20, sf[2] = 0x01, sf[3] = 0x03;
    CHECK(aisp_setfile_check(SENSOR, sf, sizeof(sf), &sz) == AISP_OK && sz == 0x442c);
    CHECK(aisp_setfile_check(SENSOR, sf, SENSOR->setfile_size - 1, &sz) == AISP_E_FORMAT);
    sf[3] = 0x04;
    CHECK(aisp_setfile_check(SENSOR, sf, sizeof(sf), &sz) == AISP_E_FORMAT);
    CHECK(SENSOR->setfile_size <= AISP_DATA_SURFACE_SIZE);
}

static void test_stream_machine(void)
{
    enum aisp_stream_state s = AISP_STREAM_IDLE;
    CHECK(!aisp_stream_may_deliver(s));
    CHECK(aisp_stream_next(s, AISP_EV_CH_START_ACK, &s) == AISP_E_STATE); /* no start before configure */
    CHECK(aisp_stream_next(s, AISP_EV_CONFIGURE, &s) == AISP_OK && s == AISP_STREAM_CONFIGURED);
    CHECK(!aisp_stream_may_deliver(s));
    CHECK(aisp_stream_next(s, AISP_EV_CH_START_ACK, &s) == AISP_OK && s == AISP_STREAM_STREAMING);
    CHECK(aisp_stream_may_deliver(s));
    CHECK(aisp_stream_next(s, AISP_EV_CONFIGURE, &s) == AISP_E_STATE);
    CHECK(aisp_stream_next(s, AISP_EV_STOP, &s) == AISP_OK && !aisp_stream_may_deliver(s));
    CHECK(aisp_stream_next(s, AISP_EV_CH_STOP_ACK, &s) == AISP_OK && s == AISP_STREAM_IDLE);
    CHECK(aisp_stream_next(AISP_STREAM_STREAMING, AISP_EV_FAULT, &s) == AISP_OK && s == AISP_STREAM_FAULT);
    CHECK(!aisp_stream_may_deliver(s));
    CHECK(aisp_stream_next(s, AISP_EV_CONFIGURE, &s) == AISP_E_STATE);
    CHECK(aisp_stream_next(s, AISP_EV_RESET, &s) == AISP_OK && s == AISP_STREAM_IDLE);
}

static void test_dart_and_dma(void)
{
    CHECK(aisp_pmgr_ps_active(0xff) && aisp_pmgr_ps_active(0x100000ff));
    CHECK(!aisp_pmgr_ps_active(0x0f)); /* target set, actual not yet */
    CHECK(!aisp_pmgr_ps_active(0x40));
    /* Formats per m1n1 src/dart.c; the SoC table selects one. */
    const struct aisp_dart_format *g1 = aisp_dart_format(AISP_DART_GEN1);
    const struct aisp_dart_format *g1w = aisp_dart_format(AISP_DART_GEN1_WIDE);
    const struct aisp_dart_format *g2 = aisp_dart_format(AISP_DART_GEN2);
    CHECK(g1 && g1w && g2 && aisp_dart_format(S->dart_gen) == g1);
    CHECK(aisp_dart_pte(g1, 0x8009e8000ull) == (0x8009e8000ull | (0xfffull << 40) | 0x3));
    CHECK(aisp_dart_l1_entry(g1, 0x9d71a8000ull) == 0x9d71a8001ull);
    CHECK(aisp_dart_ttbr(g1, 0x9d71a8000ull) == (0x80000000u | 0x9d71a8u));
    CHECK(aisp_dart_pte(g1w, 0x8009e8000ull) == (0x8009e800ull | (0xfffull << 40) | 0x1));
    CHECK(aisp_dart_ttbr(g2, 0x9d71a8000ull) == 0x9d71a9u);
    CHECK(aisp_dart_ttbr_reg(g1, 0, 3) == 0x20c && aisp_dart_tcr_reg(g1, 1) == 0x104);
    CHECK(aisp_dart_ttbr_reg(g2, 3, 0) == 0x140c && aisp_dart_tcr_reg(g2, 3) == 0x100c);
    uint32_t sel, cmd;
    aisp_dart_inval(g1, 2, &sel, &cmd);
    CHECK(sel == 4 && cmd == 0x100000 && g1->inval_select_reg == 0x34 && g1->inval_cmd_reg == 0x20);
    aisp_dart_inval(g2, 5, &sel, &cmd);
    CHECK(cmd == 0x105 && g2->inval_cmd_reg == 0x80 && g2->inval_busy == 0x80000000u);
    CHECK(aisp_dart_format((enum aisp_dart_gen)0) == NULL);
    CHECK(aisp_dart_l2_index(0x1804000) == 0x601 && aisp_dart_l1_index(0x1804000) == 0);
    CHECK(aisp_dart_l1_index(0x3a28000) == 1 && aisp_dart_l2_index(0x3a28000) == 0x68a);
    CHECK(aisp_dart_iova_ok(0x3a28000, 0x4000, S->dart_vm_size));
    CHECK(!aisp_dart_iova_ok(S->dart_vm_size - 0x4000, 0x8000, S->dart_vm_size));
    CHECK(!aisp_dart_iova_ok(0x1001, 0x4000, S->dart_vm_size));

    uint64_t pa;
    const struct aisp_dma_view v = {0x100000, 0x8a0100000ull, 0x3ff00000, 0x818000000ull, 0xa00000000ull};
    CHECK(aisp_dma_translate(&v, 0x850000000ull, 0x4000, &pa) && pa == 0x850000000ull);
    CHECK(aisp_dma_translate(&v, 0x100000ull, 0x4000, &pa) && pa == 0x8a0100000ull); /* low window */
    CHECK(aisp_dma_translate(&v, 0x3fffc000ull, 0x4000, &pa) && pa == 0x8a0100000ull + 0x3fefc000ull);
    CHECK(!aisp_dma_translate(&v, 0x3fffc000ull, 0x8000, &pa));   /* crosses window end */
    CHECK(!aisp_dma_translate(&v, 0x8a0100000ull, 0x4000, &pa)); /* backing alias */
    CHECK(!aisp_dma_translate(&v, 0x22a000000ull, 0x4000, &pa)); /* MMIO */
    CHECK(!aisp_dma_translate(&v, 0x9ffffc000ull, 0x8000, &pa)); /* crosses RAM end */
    CHECK(!aisp_dma_translate(&v, 0x850001000ull, 0x4000, &pa)); /* unaligned */
    CHECK(aisp_dma_segment_page(0x8009e8000ull, 0x9b4000, ref_seg));
    CHECK(aisp_dma_segment_page(0x8019b8000ull + 0x418000, 0x4000, ref_seg));
    CHECK(!aisp_dma_segment_page(0x8019b8000ull + 0x41c000, 0x4000, ref_seg));
    CHECK(!aisp_dma_segment_page(0x8009e8000ull, 0x4000, NULL));
}

/* Every register the boot/power path touches resolves into exactly one ACPI
 * memory window, so the Windows glue never maps an undeclared address. */
static void test_acpi_windows_cover_registers(void)
{
    const struct aisp_mmio_window w[] = TEST_MACHINE_WINDOWS;
    const uint64_t coproc = w[0].base; /* role order: coproc first */
    CHECK(sizeof(w) / sizeof(w[0]) == TEST_MACHINE_WINDOW_COUNT);
    CHECK(TEST_MACHINE_DART_COUNT == S->dart_count);
    const struct aisp_soc_regs *r = &S->reg;
    const uint32_t regs[] = {
        r->fabric[0], r->fabric[3], r->busy[0], r->busy[1], r->edprcr, r->control, r->status,
        r->irq_mask0, r->irq_mask0 + 20, r->revision, r->mbox_irq_status, r->mbox_irq_enable,
        aisp_reg_gpio(S, 0), aisp_reg_gpio(S, 7), r->sensor_clock_en, r->doorbell, r->ack,
        r->power_unk[0], r->power_unk[1], r->power_unk[2]};
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if (aisp_mmio_resolve(w, TEST_MACHINE_WINDOW_COUNT, coproc, regs[i], NULL) < 0)
            fprintf(stderr, "register 0x%x not covered\n", regs[i]);
        CHECK(aisp_mmio_resolve(w, TEST_MACHINE_WINDOW_COUNT, coproc, regs[i], NULL) >= 0);
    }
    for (uint32_t i = 0; i < S->off_write_count; i++)
        CHECK(aisp_mmio_resolve(w, TEST_MACHINE_WINDOW_COUNT, coproc, S->off_writes[i].offset, NULL) >= 0);
    for (uint32_t i = 0; i < S->m1n1_tunable_count; i++)
        CHECK(aisp_mmio_resolve(w, TEST_MACHINE_WINDOW_COUNT, coproc, S->m1n1_tunables[i].offset, NULL) == 0);
    const struct aisp_mmio_window *ps = &w[TEST_MACHINE_PS_WINDOW];
    CHECK(aisp_ps_offset(S, S->ps_count - 1) + 4 <= ps->size);
    for (uint32_t k = 0; k < S->ps_off_count; k++)
        CHECK(S->ps_off[k].offset < S->ps_count);
    /* DART windows 1..n, each holding TTBR/TCR of stream 0. */
    for (uint32_t i = 1; i <= S->dart_count; i++)
        CHECK(w[i].size >= aisp_dart_ttbr_reg(aisp_dart_format(S->dart_gen), S->dart_sid, 3) + 4);
    CHECK(TEST_MACHINE_PS_WINDOW == 1 + S->dart_count);
}

/* ------------------------------------------------- fake ISP firmware ---- */
#define FAKE_REGIONS 16
struct fake {
    uint32_t gpio[8], asc_control, asc_status, irq_enable, revision, ps[32];
    uint32_t sensor_clk;
    struct { uint64_t iova, size; uint8_t *mem; } r[FAKE_REGIONS];
    int nr;
    int stage; /* 0 idle, 1 running stage1 acked, 2 stage2 acked, 3 done */
    int fail_at;
    uint32_t wfi_after;   /* status reads before the ASC reports WFI */
    uint32_t status_reads, busy818;
    int gpio7_writes_after_run;
    bool suspended;
    uint64_t stalls;
    uint8_t bootargs_seen[AISP_BOOTARGS_SIZE];
    uint64_t whash; /* FNV-1a over every (offset, value) written: the write sequence */
    uint32_t wcount, writes_at_extra, control_at_extra, extra_calls;
    uint64_t clock;       /* fake monotonic microseconds */
    uint32_t oversleep;   /* a stall of us advances the clock by us * oversleep (0 = frozen clock) */
    uint32_t polls;       /* stall calls */
};

static uint8_t *fake_at(struct fake *f, uint64_t iova, size_t len)
{
    for (int i = 0; i < f->nr; i++)
        if (iova >= f->r[i].iova && iova + len <= f->r[i].iova + f->r[i].size)
            return f->r[i].mem + (iova - f->r[i].iova);
    return NULL;
}

static int f_iowrite(void *ctx, uint64_t iova, const void *d, size_t len)
{
    uint8_t *p = fake_at(ctx, iova, len);
    if (!p)
        return -1;
    memcpy(p, d, len);
    return 0;
}

static int f_ioread(void *ctx, uint64_t iova, void *d, size_t len)
{
    uint8_t *p = fake_at(ctx, iova, len);
    if (!p)
        return -1;
    memcpy(d, p, len);
    return 0;
}

static int f_map_new(void *ctx, uint64_t iova, uint64_t size)
{
    struct fake *f = ctx;
    if (f->nr >= FAKE_REGIONS || !aisp_dart_iova_ok(iova, size, S->dart_vm_size))
        return -1;
    for (int i = 0; i < f->nr; i++)
        if (iova < f->r[i].iova + f->r[i].size && f->r[i].iova < iova + size)
            return -1; /* double mapping */
    f->r[f->nr].iova = iova;
    f->r[f->nr].size = size;
    f->r[f->nr].mem = calloc(1, size);
    f->nr++;
    return 0;
}

static void firmware_react(struct fake *f, uint64_t off, uint32_t v)
{
    if (f->fail_at == f->stage + 1)
        return; /* firmware hangs at this stage */
    if (off == aisp_reg_gpio(S, 7) && f->asc_control == AISP_ASC_CONTROL_RUN)
        f->gpio7_writes_after_run++;
    if (off == S->reg.control && v == AISP_ASC_CONTROL_RUN && f->stage == 0) {
        CHECK(f->gpio[7] == 0 && f->irq_enable == 0); /* GPIOs and IRQs cleared before the run */
        f->gpio[0] = 7, f->gpio[1] = 0xef40, f->gpio[2] = 1, f->gpio[3] = 0x2200000, f->gpio[4] = 0;
        f->gpio[7] = AISP_FW_ACK_MAGIC;
        f->stage = 1;
    } else if (off == aisp_reg_gpio(S, 7) && v == AISP_STAGE2_KICK && f->stage == 1) {
        CHECK(f->gpio[0] == 0x1812f80 && f->gpio[1] == 0); /* GPIO1 = boot-args IOVA >> 32 */
        CHECK(f_ioread(f, f->gpio[0], f->bootargs_seen, AISP_BOOTARGS_SIZE) == 0);
        uint8_t t[7 * AISP_CHAN_DESC_SIZE];
        ref_table(t);
        CHECK(f_iowrite(f, 0x1804000, t, sizeof(t)) == 0);
        f->gpio[0] = 0x1804000;
        f->gpio[1] = 0;
        f->gpio[7] = AISP_FW_ACK_MAGIC;
        f->stage = 2;
    } else if (off == aisp_reg_gpio(S, 3) && v == AISP_FW_ACK_MAGIC && f->stage == 2) {
        /* every H2T slot primed with arg0 = 1 */
        const uint32_t h2t[3][2] = {{0x1810700, 8}, {0x1810900, 8}, {0x1810b00, 64}};
        for (int r = 0; r < 3; r++)
            for (uint32_t k = 0; k < h2t[r][1]; k++) {
                uint8_t b[64];
                CHECK(f_ioread(f, h2t[r][0] + 64 * k, b, 64) == 0);
                CHECK(rd32(b, 0) == 1);
            }
        f->gpio[3] = 0;
        f->stage = 3;
    } else if (off == aisp_reg_gpio(S, 0) && v == AISP_SUSPEND_KICK && f->stage == 3) {
        f->suspended = true; /* answered when the SUSPEND command arrives (test drives it) */
        f->gpio[0] = AISP_FW_ACK_MAGIC;
    }
}

static uint32_t f_read32(void *ctx, uint64_t off)
{
    struct fake *f = ctx;
    if (off >= aisp_reg_gpio(S, 0) && off <= aisp_reg_gpio(S, 7))
        return f->gpio[(off - aisp_reg_gpio(S, 0)) / 4];
    if (off == S->reg.status)
        return ++f->status_reads > f->wfi_after ? f->asc_status : (f->asc_status & ~3u);
    if (off == S->reg.busy[0])
        return f->busy818 ? f->busy818-- : 0;
    if (off == S->reg.revision)
        return f->revision;
    if (off == S->reg.control)
        return f->asc_control;
    if (off == S->reg.mbox_irq_enable)
        return f->irq_enable;
    return 0;
}

static void f_write32(void *ctx, uint64_t off, uint32_t v)
{
    struct fake *f = ctx;
    uint64_t w[2] = {off, v};
    const uint8_t *b = (const uint8_t *)w;
    if (f->whash == 0)
        f->whash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof(w); i++)
        f->whash = (f->whash ^ b[i]) * 0x100000001b3ull;
    f->wcount++;
    if (off >= aisp_reg_gpio(S, 0) && off <= aisp_reg_gpio(S, 7))
        f->gpio[(off - aisp_reg_gpio(S, 0)) / 4] = v;
    else if (off == S->reg.control)
        f->asc_control = v;
    else if (off == S->reg.mbox_irq_enable)
        f->irq_enable = v;
    else if (off == S->reg.sensor_clock_en)
        f->sensor_clk = v;
    firmware_react(f, off, v);
}

static uint32_t f_pmgr_read32(void *ctx, uint32_t off)
{
    struct fake *f = ctx;
    uint32_t i = off / S->ps_stride;
    uint32_t v = i < S->ps_count ? f->ps[i] : 0;
    return v | ((v & 0xf) << 4); /* actual follows target */
}

static void f_pmgr_write32(void *ctx, uint32_t off, uint32_t v)
{
    struct fake *f = ctx;
    uint32_t i = off / S->ps_stride;
    CHECK(off % S->ps_stride == 0 && i < S->ps_count);
    f->ps[i] = v;
}

static void f_barrier(void *ctx) { (void)ctx; }
static uint32_t f_pmgr_read_stuck(void *ctx, uint32_t off) { (void)ctx; (void)off; return 0; } /* actual never follows */
static void f_stall(void *ctx, uint32_t us)
{
    struct fake *f = ctx;
    f->stalls += us;
    f->clock += (uint64_t)us * f->oversleep;
    f->polls++;
}
static uint64_t f_now(void *ctx) { return ((struct fake *)ctx)->clock; }

static struct aisp_ops ops_for(struct fake *f)
{
    struct aisp_ops o = {f_read32, f_write32, f_pmgr_read32, f_pmgr_write32, f_iowrite, f_ioread,
                         f_map_new, f_barrier, f_stall, f, S, NULL};
    return o;
}

static void fake_free(struct fake *f)
{
    for (int i = 0; i < f->nr; i++)
        free(f->r[i].mem);
}

static void test_boot_handshake(void)
{
    struct fake f = {0};
    f.revision = S->revision;
    f.asc_status = 0x2a; /* "normally 0x2a on first boot" */
    f.wfi_after = 5;     /* ASC needs a few polls to reach WFI */
    f.busy818 = 3;
    struct aisp_ops o = ops_for(&f);
    /* caller maps firmware text/data first */
    CHECK(f_map_new(&f, 0x0, 0x9b4000) == 0 && f_map_new(&f, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_power_on(&o) == AISP_OK);
    for (uint32_t i = 0; i < S->ps_count; i++)
        CHECK(f.ps[i] == 0xf);
    struct aisp_boot st;
    CHECK(aisp_boot_firmware(&o, ref_seg, 0x1800000, 1, &st) == AISP_OK);
    CHECK(st.phase == AISP_PHASE_READY && f.stage == 3);
    CHECK(f.busy818 == 0 && f.status_reads > 5);
    CHECK(f.gpio7_writes_after_run == 1); /* only the stage-2 kick */
    CHECK(rd32(f.bootargs_seen, 0x30) == 1 && rd32(f.bootargs_seen, 0x18) == 0xe800000);
    CHECK(f.irq_enable == AISP_IRQ_ENABLE_ALL && f.asc_control == AISP_ASC_CONTROL_RUN);
    CHECK(f.sensor_clk == 1);
    CHECK(st.table_iova == 0x1804000 && st.chans.ring[AISP_CHAN_BUF_T2H].num == 64);
    CHECK(rd32(f.bootargs_seen, 0x08) == 0x1804000 && rd32(f.bootargs_seen, 0xbc) == 0x18130f4);
    CHECK(st.plan.cmd_iova == 0x1813140);
    /* heap, ipc, extra were mapped: 2 caller + 3 = 5 regions */
    CHECK(f.nr == 5);
    /* Shutdown: suspend handshake, then IRQ off + GPIO1 mark + halt. */
    f_write32(&f, aisp_reg_gpio(S, 0), AISP_SUSPEND_KICK);
    CHECK(aisp_wait_suspended(&o) == AISP_OK && f.suspended);
    aisp_shutdown(&o, &st);
    CHECK(st.phase == AISP_PHASE_OFF && f.asc_control == 0 && f.irq_enable == 0);
    CHECK(f.gpio[1] == AISP_IRQ_OFF_MARK);
    for (uint32_t i = 0; i < S->ps_count; i++)
        CHECK(f.ps[i] == 0);
    fake_free(&f);

    /* Each stage that never answers ends in a halted ASC, not a hang. */
    for (int stage = 1; stage <= 3; stage++) {
        struct fake g = {0};
        g.revision = S->revision;
        g.asc_status = 0x22;
        g.fail_at = stage;
        struct aisp_ops og = ops_for(&g);
        CHECK(f_map_new(&g, 0x0, 0x9b4000) == 0 && f_map_new(&g, 0x9b4000, 0x41c000) == 0);
        CHECK(aisp_boot_firmware(&og, ref_seg, 0x1800000, 1, &st) == AISP_E_TIMEOUT);
        CHECK(st.phase == AISP_PHASE_FAILED && g.asc_control == 0 && g.irq_enable == 0);
        CHECK(g.stalls >= (uint64_t)AISP_POLL_STEPS * AISP_POLL_STEP_US);
        fake_free(&g);
    }
    /* Wrong silicon revision: no ASC start at all. */
    struct fake h = {0};
    h.revision = 0xb3091;
    h.asc_status = 0x2a;
    struct aisp_ops oh = ops_for(&h);
    CHECK(aisp_boot_firmware(&oh, ref_seg, 0x1800000, 1, &st) == AISP_E_REVISION);
    CHECK(h.asc_control == 0 && h.nr == 0);
    struct fake q = {0}; /* firmware never answers the suspend */
    struct aisp_ops oq = ops_for(&q);
    CHECK(aisp_wait_suspended(&oq) == AISP_E_TIMEOUT);
    /* ASC not in WFI after reset. */
    h.revision = S->revision;
    h.asc_status = 0x28;
    h.stalls = 0;
    CHECK(aisp_boot_firmware(&oh, ref_seg, 0x1800000, 1, &st) == AISP_E_STATE);
    CHECK(h.stalls >= (uint64_t)AISP_POLL_STEPS * AISP_POLL_STEP_US); /* waited the full second */
    CHECK(h.asc_control == 0);
    fake_free(&h);
}

/* ------------------------------------------------ property / exhaustive -- */
static uint64_t lcg_state = 0x9e3779b97f4a7c15ull;
static uint64_t lcg(void)
{
    lcg_state = lcg_state * 6364136223846793005ull + 1442695040888963407ull;
    return lcg_state >> 11;
}

/* Every (state, event) pair against the specification table written out
 * independently of aisp_cmd.c (DESIGN.md "Privacy"): -1 = rejected. */
static void test_stream_exhaustive(void)
{
    enum { I = AISP_STREAM_IDLE, C = AISP_STREAM_CONFIGURED, St = AISP_STREAM_STREAMING,
           Sp = AISP_STREAM_STOPPING, F = AISP_STREAM_FAULT, X = -1 };
    /* events: CONFIGURE, CH_START_ACK, STOP, CH_STOP_ACK, FAULT, RESET */
    static const int spec[5][6] = {
        /* IDLE       */ {C, X, X, X, F, I},
        /* CONFIGURED */ {X, St, Sp, X, F, X},
        /* STREAMING  */ {X, X, Sp, X, F, X},
        /* STOPPING   */ {X, X, X, I, F, X},
        /* FAULT      */ {X, X, X, X, F, I},
    };
    int bad = 0;
    for (int s = 0; s < 5; s++)
        for (int e = 0; e <= AISP_EV_RESET; e++) {
            enum aisp_stream_state n = (enum aisp_stream_state)77;
            int rc = aisp_stream_next((enum aisp_stream_state)s, (enum aisp_stream_event)e, &n);
            if (spec[s][e] == X)
                bad += rc != AISP_E_STATE || n != (enum aisp_stream_state)77; /* output untouched */
            else
                bad += rc != AISP_OK || (int)n != spec[s][e];
        }
    CHECK(bad == 0);
    /* An unknown state accepts only FAULT. */
    enum aisp_stream_state n;
    CHECK(aisp_stream_next((enum aisp_stream_state)9, AISP_EV_CONFIGURE, &n) == AISP_E_STATE);
    CHECK(aisp_stream_next((enum aisp_stream_state)9, AISP_EV_FAULT, &n) == AISP_OK && n == AISP_STREAM_FAULT);
    for (int s = 0; s < 5; s++)
        CHECK(aisp_stream_may_deliver((enum aisp_stream_state)s) == (s == AISP_STREAM_STREAMING));

    /* Privacy reachability: over all event sequences up to length 8 from
     * IDLE, a state that may deliver frames is reached only by a step
     * CONFIGURED --CH_START_ACK--> STREAMING (the acknowledged CH_START). */
    int violations = 0, deliveries = 0;
    for (uint32_t code = 0; code < 1679616u; code++) { /* 6^8 */
        enum aisp_stream_state s = AISP_STREAM_IDLE, prev;
        uint32_t c = code;
        for (int k = 0; k < 8; k++, c /= 6) {
            enum aisp_stream_event ev = (enum aisp_stream_event)(c % 6);
            prev = s;
            if (aisp_stream_next(s, ev, &s) != AISP_OK)
                continue;
            if (aisp_stream_may_deliver(s) && !aisp_stream_may_deliver(prev)) {
                deliveries++;
                violations += !(prev == AISP_STREAM_CONFIGURED && ev == AISP_EV_CH_START_ACK);
            }
        }
    }
    CHECK(violations == 0 && deliveries > 0);
}

/* IOVA plan: for both heap tops in the fw table and any extra-heap size the
 * firmware may report, every region is page aligned, inside the DART VM,
 * disjoint from the others, and the dynamic window starts above them all. */
static void test_plan_invariants(void)
{
    const enum aisp_os_fw fws[] = {AISP_OS_FW_12_3, AISP_OS_FW_12_4, AISP_OS_FW_13_5};
    int bad = 0, plans = 0;
    for (size_t f = 0; f < sizeof(fws) / sizeof(fws[0]); f++) {
        uint64_t top;
        CHECK(aisp_fw_heap_top(S, fws[f], &top) == AISP_OK);
        for (uint64_t extra = AISP_PAGE; extra <= 0x8000000; extra += 0x3fc000) {
            struct aisp_iova_plan p;
            struct aisp_stage1_report rep = {7, 0xef40, 1, (uint32_t)extra, 0};
            CHECK(aisp_plan_static(ref_seg, top, &p) == AISP_OK);
            int rc = aisp_plan_after_stage1(&rep, S->dart_vm_size, &p);
            if (rc != AISP_OK) {
                bad += rc != AISP_E_RANGE; /* only "does not fit" is acceptable */
                continue;
            }
            plans++;
            const uint64_t r[][2] = {{p.text_iova, p.text_size}, {p.data_iova, p.data_size},
                                     {p.heap_iova, p.heap_size}, {p.ipc_iova, p.ipc_size},
                                     {p.extra_iova, p.extra_size}};
            const size_t nr = sizeof(r) / sizeof(r[0]);
            for (size_t i = 0; i < nr; i++) {
                bad += (r[i][0] % AISP_PAGE) != 0 || (r[i][1] % AISP_PAGE) != 0 || r[i][1] == 0;
                bad += r[i][0] + r[i][1] > S->dart_vm_size;
                bad += r[i][0] + r[i][1] > p.dyn_base;
                for (size_t j = i + 1; j < nr; j++)
                    bad += r[i][0] < r[j][0] + r[j][1] && r[j][0] < r[i][0] + r[i][1];
            }
            bad += p.heap_iova + p.heap_size != top || p.ipc_iova < top;
            bad += p.bootargs_iova < p.ipc_iova || p.bootargs_iova + AISP_BOOTARGS_SIZE > p.ipc_iova + p.ipc_size;
            bad += p.cmd_iova < p.bootargs_iova + AISP_BOOTARGS_SIZE || p.cmd_iova >= p.ipc_iova + p.ipc_size;
            bad += p.dyn_base % AISP_PAGE != 0 || p.dyn_limit > S->dart_vm_size || p.dyn_base >= p.dyn_limit;
            struct aisp_bootargs ba;
            aisp_bootargs_from_plan(&p, 1, &ba);
            bad += ba.shared_base != top || ba.shared_base + ba.shared_size != 0x10000000;
        }
    }
    CHECK(bad == 0 && plans > 20);
}

/* Allocator: a long pseudo-random alloc/free sequence never hands out an
 * unaligned, out-of-window or overlapping range (guard page included), and
 * free returns exactly what alloc recorded. */
static void test_iova_allocator_property(void)
{
    static struct aisp_iova_alloc a;
    struct { uint64_t iova, size; uint32_t tag; } live[AISP_IOVA_SLOTS];
    uint32_t nlive = 0;
    const uint64_t base = 0x3a28000, limit = 0x3a28000 + 0x2000000;
    int bad = 0, allocs = 0, nomem = 0;
    aisp_iova_init(&a, base, limit);
    for (int step = 0; step < 50000; step++) {
        if (nlive && (lcg() % 3 == 0 || nlive == AISP_IOVA_SLOTS)) {
            uint32_t k = (uint32_t)(lcg() % nlive);
            uint64_t sz = 0;
            uint32_t tag = 0;
            bad += aisp_iova_free(&a, live[k].iova, &sz, &tag) != AISP_OK;
            bad += sz != ((live[k].size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1)) || tag != live[k].tag;
            live[k] = live[--nlive];
            continue;
        }
        uint64_t size = 1 + lcg() % 0x300000, iova = 0;
        uint32_t tag = (uint32_t)step;
        int rc = aisp_iova_alloc(&a, size, tag, &iova);
        if (rc == AISP_E_NOMEM) {
            nomem++;
            continue;
        }
        bad += rc != AISP_OK;
        allocs++;
        uint64_t rs = (size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1);
        bad += iova % AISP_PAGE != 0 || iova < base || iova + rs > limit;
        for (uint32_t i = 0; i < nlive; i++) {
            uint64_t ls = (live[i].size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1);
            bad += iova < live[i].iova + ls + AISP_GUARD && live[i].iova < iova + rs + AISP_GUARD;
        }
        live[nlive].iova = iova, live[nlive].size = size, live[nlive].tag = tag, nlive++;
    }
    while (nlive)
        bad += aisp_iova_free(&a, live[--nlive].iova, NULL, NULL) != AISP_OK;
    uint64_t first;
    CHECK(bad == 0 && allocs > 1000 && nomem > 0);
    CHECK(a.count == 0 && aisp_iova_alloc(&a, 1, 0, &first) == AISP_OK && first == base);
}

/* Messages: pack/unpack is the identity and little-endian on every word. */
static void test_msg_roundtrip(void)
{
    int bad = 0;
    for (int n = 0; n < 4096; n++) {
        struct aisp_msg m, r;
        uint8_t b[AISP_MSG_SIZE];
        for (int i = 0; i < 8; i++)
            m.arg[i] = lcg() ^ (lcg() << 53);
        aisp_msg_pack(&m, b);
        for (int i = 0; i < 8; i++)
            for (int k = 0; k < 8; k++)
                bad += b[8 * i + k] != (uint8_t)(m.arg[i] >> (8 * k));
        aisp_msg_unpack(b, &r);
        bad += memcmp(&m, &r, sizeof(m)) != 0;
        /* A host-to-firmware request is acknowledged only by its own IOVA
         * with the low bit set. */
        uint64_t req = m.arg[0] & ~1ull;
        struct aisp_msg ack = m;
        ack.arg[0] = req | 1;
        bad += !aisp_h2t_acked(req, &ack);
        ack.arg[0] = (req ^ 0x4000) | 1;
        bad += aisp_h2t_acked(req, &ack);
    }
    CHECK(bad == 0);
}

/* Privacy gate and formats (core, shared by every OS port). */
static void test_privacy_gate_and_formats(void)
{
    int bad = 0;
    for (int st = 0; st < 5; st++)
        for (int acq = 0; acq < 2; acq++)
            for (uint32_t op = 0; op < 0x1000; op++) {
                bool ok = aisp_cmd_allowed((enum aisp_stream_state)st, acq != 0, op);
                bool want = op != CISP_CMD_CH_START || (st == AISP_STREAM_CONFIGURED && acq);
                bad += ok != want;
            }
    CHECK(bad == 0);
    /* The detection and session-start plans never contain CH_START. */
    struct aisp_cmd plan[AISP_PLAN_MAX];
    uint32_t n = 0;
    CHECK(aisp_plan_session_start(&S->fw, plan, AISP_PLAN_MAX, &n) == AISP_OK && n > 0);
    for (uint32_t i = 0; i < n; i++)
        CHECK(plan[i].opcode != CISP_CMD_CH_START);
    struct aisp_cmd c;
    CHECK(aisp_cmd_config_get(&c) == AISP_OK && c.opcode != CISP_CMD_CH_START);
    for (int st = 0; st < 5; st++) {
        CHECK(aisp_frame_disposition((enum aisp_stream_state)st, false) == AISP_FRAME_RECYCLE_UNREAD);
        CHECK(aisp_frame_disposition((enum aisp_stream_state)st, true) ==
              (st == AISP_STREAM_STREAMING ? AISP_FRAME_DELIVER : AISP_FRAME_RECYCLE_UNREAD));
    }
    const struct aisp_preset *f[16];
    CHECK(aisp_formats_select(SENSOR, true, f, 16) == 1 && f[0]->out_w == 1280 && f[0]->out_h == 720);
    CHECK(aisp_formats_select(SENSOR, false, f, 16) == SENSOR->preset_count && SENSOR->preset_count == 6);
    CHECK(aisp_formats_select(SENSOR, false, f, 2) == 0); /* does not truncate */
    CHECK(aisp_formats_select(NULL, true, f, 16) == 0 && aisp_formats_select(SENSOR, true, f, 0) == 0);
}

/* DART check-then-commit (cross-review finding 3): a refused mapping is
 * decided before any PTE is written. */
static void test_dart_map_precheck(void)
{
    static uint64_t t0[2048], t1[2048];
    const uint64_t *l2[8] = {t0, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
    uint32_t need = 0;
    const uint64_t vm = 0xa0000000ull;
    memset(t0, 0, sizeof(t0));
    memset(t1, 0, sizeof(t1));
    CHECK(aisp_dart_map_precheck(l2, 8, 0x3a28000, 0x18000, vm, &need) == AISP_OK && need == 0x2);
    CHECK(aisp_dart_map_precheck(l2, 8, 0x1ffc000, 0x8000, vm, &need) == AISP_OK && need == 0x3); /* spans L1 0|1 */
    /* Conflict on the LAST page: refused, and nothing was written. */
    t0[aisp_dart_l2_index(0x1ffc000)] = AISP_DART_PTE_VALID | 0x1000;
    need = 0xdead;
    CHECK(aisp_dart_map_precheck(l2, 8, 0x1ff4000, 0xc000, vm, &need) == AISP_E_STATE && need == 0xdead);
    uint64_t before[2048];
    memcpy(before, t0, sizeof(t0));
    CHECK(aisp_dart_map_precheck(l2, 8, 0x1ff4000, 0xc000, vm, &need) == AISP_E_STATE && !memcmp(before, t0, sizeof(t0)));
    /* Crossing the last allowed L2 table: refused as a whole. */
    CHECK(aisp_dart_map_precheck(l2, 8, 0xfffc000, 0x8000, vm, &need) == AISP_E_RANGE);
    CHECK(aisp_dart_map_precheck(l2, 8, 0xfffc000, 0x4000, vm, &need) == AISP_OK && need == 0x80);
    /* Invalid PTEs (bit 0 clear) do not conflict; allocated empty tables pass. */
    l2[1] = t1;
    t1[5] = 0x2000;
    CHECK(aisp_dart_map_precheck(l2, 8, 0x2000000, 0x20000, vm, &need) == AISP_OK && need == 0x2);
    CHECK(aisp_dart_map_precheck(l2, 8, 0x2001000, 0x4000, vm, &need) == AISP_E_ARG); /* unaligned */
    CHECK(aisp_dart_map_precheck(l2, 33, 0x0, 0x4000, vm, &need) == AISP_E_ARG);
    CHECK(aisp_dart_map_precheck(NULL, 8, 0x0, 0x4000, vm, &need) == AISP_E_ARG);
}

/* Service ownership + teardown model (third review N1/N2): breadth-first
 * over every reachable state x event.  The environment adds the firmware
 * request, the interrupt line, the DPC, the client and the stream; the
 * driver's choices are exactly the aisp_svc_* calls.  "legacy" replays the
 * fccc1c07 rules (a work item that cannot take the token drops the request,
 * a pass exit never re-queues, remove frees regardless) and must fail. */
struct world {
    struct aisp_svc s;
    uint8_t req, irq, dpc, wdone, freed, unmapped, ctx_freed, client, stream;
    uint8_t treq, fail, dup; /* terminal request, failing pass, two terminal servers seen */
};
enum {
    W_FWREQ, W_IRQ, W_DPC, W_WSTART, W_WENTER, W_WEXIT, W_WEND, W_CENTER, W_CEXIT, W_HENTER, W_HEXIT,
    W_STOP, W_FLUSH, W_DRAIN, W_TIMEOUT, W_RELEASE, W_UNMAP, W_REMOVE, W_BOOT, W_ACQ, W_CSTOP, W_CONF,
    W_CHSTART, W_FWTERM, W_WENTER_F, W_CENTER_F, W_COUNT
};
/* legacy bits: 1 = fccc1c07 rules, 2 = DPC serves TERMINAL itself (b42e7f71),
 * 4 = a failed pass exits like a served one (b42e7f71). */

static uint32_t wkey(const struct world *w)
{
    uint32_t k = w->s.phase;
    k = k * 4u + w->s.owner;
    k = k * 3u + w->stream;
    uint8_t bits[] = {w->s.pending, w->s.queued, w->s.wrun, w->s.leaked, w->req, w->irq, w->dpc,
                      w->wdone, w->freed, w->unmapped, w->ctx_freed, w->client, w->treq, w->fail, w->dup,
                      w->s.faulted};
    k = k * 4u + w->s.retries;
    for (size_t i = 0; i < sizeof(bits); i++)
        k = k * 2u + bits[i];
    return k;
}
#define WKEY_MAX (6u * 4u * 3u * 65536u * 4u)

/* Applies one event; returns 0 if it is not enabled in this state. */
static int wstep(struct world *w, int ev, int legacy)
{
    struct aisp_svc *s = &w->s;
    uint32_t act;
    switch (ev) {
    case W_FWREQ: /* firmware alive (RUN or still running while QUIESCING) posts a request */
        if (w->req || !(s->phase == AISP_SVC_RUN || s->phase == AISP_SVC_QUIESCING))
            return 0;
        w->req = 1, w->irq = 1;
        return 1;
    case W_IRQ: /* ISR: acknowledges; queues the DPC only while RUN (glue Halting) */
        if (!w->irq)
            return 0;
        w->irq = 0;
        if (s->phase == AISP_SVC_RUN)
            w->dpc = 1;
        return 1;
    case W_DPC:
        if (!w->dpc)
            return 0;
        w->dpc = 0;
        if ((legacy & 2) && w->treq) { /* b42e7f71: the DPC answered TERMINAL without the token */
            if (s->owner == AISP_SVC_CMD || s->owner == AISP_SVC_WORK)
                w->dup = 1;
            w->treq = 0;
        }
        (void)aisp_svc_dpc(s);
        return 1;
    case W_WSTART:
        if (!s->queued)
            return 0;
        (void)aisp_svc_work_start(s);
        w->wdone = 0;
        return 1;
    case W_WENTER:
        if (!s->wrun || w->wdone || s->owner == AISP_SVC_WORK)
            return 0;
        if (aisp_svc_enter(s, AISP_SVC_WORK) == AISP_OK)
            w->req = 0, w->treq = 0; /* served (both rings) */
        else {
            w->wdone = 1; /* skipped */
            if (legacy & 1)
                s->pending = 0; /* fccc1c07: ServiceQueued already reset, nothing re-queues */
        }
        return 1;
    case W_WENTER_F: /* the pass enters but a request cannot be served */
        if (!s->wrun || w->wdone || s->owner != AISP_SVC_NONE || !(w->req || w->treq))
            return 0;
        if (aisp_svc_enter(s, AISP_SVC_WORK) != AISP_OK)
            return 0;
        w->fail = 1;
        return 1;
    case W_CENTER_F:
        if (s->owner != AISP_SVC_NONE || !(w->req || w->treq) || aisp_svc_enter(s, AISP_SVC_CMD) != AISP_OK)
            return 0;
        w->fail = 1;
        return 1;
    case W_FWTERM: /* firmware writes a TERMINAL log line */
        if (w->treq || !(s->phase == AISP_SVC_RUN || s->phase == AISP_SVC_QUIESCING))
            return 0;
        w->treq = 1, w->irq = 1;
        return 1;
    case W_WEXIT:
        if (s->owner != AISP_SVC_WORK)
            return 0;
        act = (w->fail && !(legacy & 4)) ? aisp_svc_exit_failed(s, AISP_SVC_WORK) : aisp_svc_exit(s, AISP_SVC_WORK);
        if ((legacy & 1) && (act & AISP_SVC_QUEUE))
            s->queued = 0;
        w->wdone = 1, w->fail = 0;
        return 1;
    case W_WEND: /* the glue always attempts its pass when work_start said RUN */
        if (!s->wrun || s->owner == AISP_SVC_WORK || (!w->wdone && s->phase == AISP_SVC_RUN))
            return 0;
        aisp_svc_work_end(s);
        return 1;
    case W_CENTER:
        if (s->owner != AISP_SVC_NONE || aisp_svc_enter(s, AISP_SVC_CMD) != AISP_OK)
            return 0;
        w->req = 0;
        if (!(legacy & 2))
            w->treq = 0; /* b42e7f71's command loop also served TERMINAL, outside the token */
        return 1;
    case W_CEXIT:
        if (s->owner != AISP_SVC_CMD)
            return 0;
        act = (w->fail && !(legacy & 4)) ? aisp_svc_exit_failed(s, AISP_SVC_CMD) : aisp_svc_exit(s, AISP_SVC_CMD);
        if ((legacy & 1) && (act & AISP_SVC_QUEUE))
            s->queued = 0;
        w->fail = 0;
        return 1;
    case W_HENTER:
        return s->owner == AISP_SVC_NONE && aisp_svc_enter(s, AISP_SVC_HOST) == AISP_OK;
    case W_HEXIT:
        if (s->owner != AISP_SVC_HOST)
            return 0;
        act = aisp_svc_exit(s, AISP_SVC_HOST);
        if ((legacy & 1) && (act & AISP_SVC_QUEUE))
            s->queued = 0;
        return 1;
    case W_STOP: /* also the privacy stop: the channel stops with the stream */
        if (s->phase != AISP_SVC_RUN)
            return 0;
        (void)aisp_svc_stop(s);
        w->stream = AISP_STREAM_IDLE;
        return 1;
    case W_FLUSH: /* glue: IRQ masked, ISR synced, DPC removed + flushed */
        if (s->phase != AISP_SVC_QUIESCING || (!w->dpc && !w->irq))
            return 0;
        w->irq = 0;
        if (w->dpc) {
            w->dpc = 0;
            (void)aisp_svc_dpc(s);
        }
        return 1;
    case W_DRAIN:
        if (s->phase != AISP_SVC_QUIESCING || w->dpc || w->irq)
            return 0;
        return aisp_svc_drain(s) == AISP_OK;
    case W_TIMEOUT:
        if (s->phase != AISP_SVC_QUIESCING || w->dpc || w->irq)
            return 0;
        if (!(s->queued || s->wrun || s->owner != AISP_SVC_NONE))
            return 0;
        aisp_svc_timeout(s);
        return 1;
    case W_RELEASE:
        if (s->phase != AISP_SVC_DRAINED || s->owner != AISP_SVC_NONE)
            return 0;
        if (aisp_svc_release(s) != AISP_OK)
            return 0;
        w->freed = 1, w->req = 0, w->treq = 0; /* firmware halted, DMA freed */
        return 1;
    case W_UNMAP:
        if (w->unmapped || !(s->phase == AISP_SVC_OFF || s->phase == AISP_SVC_WEDGED))
            return 0;
        if ((legacy & 1) || aisp_svc_may_unmap(s)) {
            w->unmapped = 1;
            return 1;
        }
        return 0;
    case W_REMOVE:
        if (w->ctx_freed || !(s->phase == AISP_SVC_OFF || s->phase == AISP_SVC_WEDGED))
            return 0;
        if (aisp_svc_remove(s) == AISP_OK || (legacy & 1))
            w->ctx_freed = 1;
        return 1;
    case W_BOOT:
        if (aisp_svc_boot(s) != AISP_OK)
            return 0;
        w->freed = 0, w->unmapped = 0;
        return 1;
    case W_ACQ:
        if (w->client)
            return 0;
        w->client = 1;
        return 1;
    case W_CSTOP:
        if (!w->client)
            return 0;
        w->client = 0, w->stream = AISP_STREAM_IDLE;
        return 1;
    case W_CONF:
        if (s->phase != AISP_SVC_RUN || w->stream != AISP_STREAM_IDLE || !w->client)
            return 0;
        w->stream = AISP_STREAM_CONFIGURED;
        return 1;
    case W_CHSTART:
        if (s->phase != AISP_SVC_RUN || !aisp_cmd_allowed((enum aisp_stream_state)w->stream, w->client != 0,
                                                          CISP_CMD_CH_START))
            return 0;
        w->stream = AISP_STREAM_STREAMING;
        return 1;
    default:
        return 0;
    }
}

/* Returns a bit mask of violated invariants (0 = all hold). */
static int wcheck(const struct world *w)
{
    const struct aisp_svc *s = &w->s;
    int v = 0;
    /* I1 no lost wakeup: a request while running is covered by an interrupt,
     * a DPC, a queued item, a work item that has not passed yet, or a pass in
     * progress that will re-queue on exit. */
    if (s->phase == AISP_SVC_RUN && (w->req || w->treq) && !s->faulted &&
        !(w->irq || w->dpc || s->queued || (s->wrun && !w->wdone) || (s->owner != AISP_SVC_NONE && s->pending) ||
          (s->owner != AISP_SVC_NONE && w->fail)))
        v |= 1;
    /* I2 single server per ring: one token owner; TERMINAL never answered beside a pass. */
    if (s->owner > AISP_SVC_HOST || w->dup)
        v |= 2;
    /* I3 nothing freed/unmapped while the work item or the DPC can run. */
    if ((w->freed || w->unmapped || w->ctx_freed) && (s->queued || s->wrun || w->dpc || s->owner != AISP_SVC_NONE))
        v |= 4;
    /* I4 privacy gate unchanged: streaming only with a client and firmware up. */
    if (w->stream == AISP_STREAM_STREAMING && (!w->client || s->phase != AISP_SVC_RUN))
        v |= 8;
    return v;
}

static int svc_bfs(int legacy, uint32_t *states, int *violations)
{
    static uint8_t seen[WKEY_MAX];
    static struct world queue[WKEY_MAX];
    uint32_t head = 0, tail = 0, n = 0;
    int bad = 0;
    memset(seen, 0, sizeof(seen));
    struct world w0;
    memset(&w0, 0, sizeof(w0));
    aisp_svc_init(&w0.s);
    seen[wkey(&w0)] = 1;
    queue[tail++] = w0;
    while (head < tail) {
        struct world cur = queue[head++];
        n++;
        bad |= wcheck(&cur);
        for (int ev = 0; ev < W_COUNT; ev++) {
            struct world nx = cur;
            if (!wstep(&nx, ev, legacy))
                continue;
            uint32_t k = wkey(&nx);
            if (k >= WKEY_MAX)
                return -1;
            if (!seen[k]) {
                seen[k] = 1;
                queue[tail++] = nx;
            }
        }
    }
    *states = n;
    *violations = bad;
    return 0;
}

static void test_svc_model(void)
{
    uint32_t n = 0;
    int v = 0;
    CHECK(svc_bfs(0, &n, &v) == 0);
    printf("svc model: %u reachable states, violations 0x%x\n", n, v);
    CHECK(v == 0 && n > 1000);
    /* The fccc1c07 rules reach a lost wakeup (I1) and a free under a live
     * work item (I3): the model detects both reviewed defects. */
    CHECK(svc_bfs(1, &n, &v) == 0);
    CHECK((v & 1) && (v & 4));
    /* b42e7f71: the DPC answering TERMINAL beside a pass (two servers) and a
     * failed pass exiting like a served one (silent stall) are both found. */
    CHECK(svc_bfs(2, &n, &v) == 0 && (v & 2));
    CHECK(svc_bfs(4, &n, &v) == 0 && (v & 1));

    /* Direct contract checks. */
    struct aisp_svc s;
    aisp_svc_init(&s);
    CHECK(aisp_svc_enter(&s, AISP_SVC_CMD) == AISP_E_STATE); /* OFF: no passes */
    CHECK(aisp_svc_boot(&s) == AISP_OK && aisp_svc_boot(&s) == AISP_E_STATE);
    CHECK(aisp_svc_dpc(&s) == AISP_SVC_QUEUE && aisp_svc_dpc(&s) == 0); /* single-flight */
    CHECK(aisp_svc_enter(&s, AISP_SVC_CMD) == AISP_OK);
    CHECK(aisp_svc_work_start(&s) == AISP_OK);
    CHECK(aisp_svc_enter(&s, AISP_SVC_WORK) == AISP_E_STATE); /* token busy: skip, pending kept */
    CHECK(aisp_svc_dpc(&s) == AISP_SVC_QUEUE);                /* request during the CMD pass */
    aisp_svc_work_end(&s);
    CHECK(aisp_svc_exit(&s, AISP_SVC_CMD) == 0);             /* already queued */
    CHECK(aisp_svc_exit(&s, AISP_SVC_CMD) == 0);             /* not the holder: no effect */
    CHECK(aisp_svc_enter(&s, 9) == AISP_E_ARG);
    CHECK(aisp_svc_stop(&s) == AISP_OK && aisp_svc_drain(&s) == AISP_E_STATE); /* still queued */
    aisp_svc_timeout(&s);
    CHECK(s.phase == AISP_SVC_WEDGED && !aisp_svc_may_unmap(&s) && aisp_svc_boot(&s) == AISP_E_STATE);
    CHECK(aisp_svc_remove(&s) == AISP_E_STATE); /* leak the context under the live item */

    /* Failed passes: re-queued AISP_SVC_RETRY_MAX times, then an explicit fault. */
    aisp_svc_init(&s);
    CHECK(aisp_svc_boot(&s) == AISP_OK);
    for (uint32_t i = 0; i < AISP_SVC_RETRY_MAX; i++) {
        CHECK(aisp_svc_enter(&s, AISP_SVC_CMD) == AISP_OK);
        CHECK(aisp_svc_exit_failed(&s, AISP_SVC_CMD) == AISP_SVC_QUEUE && s.pending && !aisp_svc_faulted(&s));
        CHECK(aisp_svc_work_start(&s) == AISP_OK);
        aisp_svc_work_end(&s);
    }
    CHECK(aisp_svc_enter(&s, AISP_SVC_CMD) == AISP_OK);
    CHECK(aisp_svc_exit_failed(&s, AISP_SVC_CMD) == 0 && aisp_svc_faulted(&s) && s.pending);
    CHECK(aisp_svc_enter(&s, AISP_SVC_HOST) == AISP_OK && aisp_svc_exit_failed(&s, AISP_SVC_HOST) == 0); /* HOST never fails a serve */
    CHECK(s.owner == AISP_SVC_HOST && aisp_svc_exit(&s, AISP_SVC_HOST) == AISP_SVC_QUEUE); /* pending still set */
    CHECK(aisp_svc_enter(&s, AISP_SVC_CMD) == AISP_OK && aisp_svc_exit(&s, AISP_SVC_CMD) == 0 && s.retries == 0);
}

/* Measured J313 ADT (recorded EXP2417/EXP2426 blobs, read by tools/aisp_e0_adt.py):
 * macOS 13.5 firmware segments plan cleanly with the 13.5 heap top. */
static void test_measured_j313_segments(void)
{
    const struct aisp_segment seg[2] = {{0x800b0c000ull, 0x0, 0x800b0c000ull, 0xa24000},
                                        {0x801b50000ull, 0xa24000, 0xf00a24000ull, 0x430000}};
    uint64_t top;
    struct aisp_iova_plan p;
    enum aisp_os_fw fw;
    CHECK(aisp_fw_from_iboot("iBoot-8422.141.2", &fw) == AISP_OK && fw == AISP_OS_FW_13_5);
    CHECK(aisp_fw_heap_top(S, fw, &top) == AISP_OK);
    CHECK(aisp_plan_static(seg, top, &p) == AISP_OK && p.heap_iova == 0xe54000 && p.heap_size == 0x1ac000);
    struct aisp_stage1_report rep = {7, 0xef40, 1, 0x2200000, 0};
    CHECK(aisp_plan_after_stage1(&rep, S->dart_vm_size, &p) == AISP_OK && p.ipc_iova == 0x1004000);
}

/* CAM-E2 diagnostics: the snapshot is taken at the failing step before the
 * halt, reads only, and leaves the write sequence of the boot unchanged. */
static void diag_extra(void *ctx)
{
    struct fake *f = ctx;
    f->extra_calls++;
    f->writes_at_extra = f->wcount;
    f->control_at_extra = f->asc_control;
}

static void test_boot_diag_snapshot(void)
{
    struct aisp_boot st;
    for (int stage = 1; stage <= 3; stage++) {
        struct fake a = {0}, b = {0};
        a.revision = b.revision = S->revision;
        a.asc_status = b.asc_status = 0x22;
        a.fail_at = b.fail_at = stage;
        struct aisp_ops oa = ops_for(&a), ob = ops_for(&b);
        CHECK(f_map_new(&a, 0x0, 0x9b4000) == 0 && f_map_new(&a, 0x9b4000, 0x41c000) == 0);
        CHECK(f_map_new(&b, 0x0, 0x9b4000) == 0 && f_map_new(&b, 0x9b4000, 0x41c000) == 0);
        struct aisp_diag d = {0};
        d.extra = diag_extra;
        CHECK(aisp_boot_firmware(&oa, ref_seg, 0x1800000, 1, &st) == AISP_E_TIMEOUT);
        CHECK(aisp_boot_firmware_diag(&ob, ref_seg, 0x1800000, 1, &st, &d) == AISP_E_TIMEOUT);
        CHECK(a.whash == b.whash && a.wcount == b.wcount); /* no behaviour change */
        CHECK(d.taken == 1 && d.fail_error == AISP_E_TIMEOUT && st.phase == AISP_PHASE_FAILED);
        CHECK(d.fail_phase == (uint32_t)(stage == 1 ? AISP_PHASE_STAGE1 : stage == 2 ? AISP_PHASE_STAGE2
                                                                               : AISP_PHASE_STAGE3));
        /* taken while the ASC still runs: before IRQ-off + CONTROL = 0 */
        CHECK(b.extra_calls == 1 && b.control_at_extra == AISP_ASC_CONTROL_RUN && d.control == AISP_ASC_CONTROL_RUN);
        CHECK(b.writes_at_extra + 2 == b.wcount);
        CHECK(d.status == 0x22 && d.ps_count == S->ps_count);
        if (stage == 1)
            CHECK(d.gpio[7] == 0 && d.gpio[0] == 0); /* E2's receipt shape: no first answer */
        else
            CHECK(d.gpio[7] == (stage == 2 ? AISP_STAGE2_KICK : AISP_FW_ACK_MAGIC));
        fake_free(&a);
        fake_free(&b);
    }
    /* Diagnostic read table: known SoC, unknown SoC skipped. */
    const struct aisp_diag_addrs *da = aisp_diag_addrs_lookup(S->soc_id);
    CHECK(da && da->dapf_pa && da->pmgr_pa && da->dart_error == 0x40 && da->dart_addr_lo == 0x50);
    CHECK(aisp_diag_addrs_lookup(0x1234) == NULL);
    /* A successful boot never snapshots. */
    struct fake c = {0};
    c.revision = S->revision;
    c.asc_status = 0x2a;
    struct aisp_ops oc = ops_for(&c);
    CHECK(f_map_new(&c, 0x0, 0x9b4000) == 0 && f_map_new(&c, 0x9b4000, 0x41c000) == 0);
    struct aisp_diag d = {0};
    d.extra = diag_extra;
    CHECK(aisp_boot_firmware_diag(&oc, ref_seg, 0x1800000, 1, &st, &d) == AISP_OK);
    CHECK(d.taken == 0 && c.extra_calls == 0);
    fake_free(&c);
    /* ASC never reaches WFI: snapshot at ASC reset with phase POWERED. */
    struct fake e = {0};
    e.revision = S->revision;
    e.asc_status = 0x28;
    struct aisp_ops oe = ops_for(&e);
    struct aisp_diag de = {0};
    CHECK(aisp_boot_firmware_diag(&oe, ref_seg, 0x1800000, 1, &st, &de) == AISP_E_STATE);
    CHECK(de.taken && de.fail_phase == AISP_PHASE_POWERED && de.status == 0x28);
    fake_free(&e);
}

/* DAPF (DAPF.md option A): "filter-data-instance-0" of /arm-io/dart-isp in the
 * recorded J313 ADT (EXP2417 and EXP2426, identical; 16 x 24 bytes).  Entry 0
 * is this boot's firmware __TEXT (segment-ranges text phys + size). */
static const char recorded_dapf_hex[] =
    "00c0b00008000000ffff5201080000000001010001000000"
    "000000000f000000ffffffff0f0000000003030001000000"
    "0040703b020000006340703b020000000003010001000000"
    "0080733b02000000ffbf733b020000000003010001000000"
    "0000263c020000006b00263c020000000003010001000000"
    "0000283c02000000b330283c020000000003010001000000"
    "0000293c02000000b330293c020000000003010001000000"
    "00002a3c02000000b3302a3c020000000003010001000000"
    "00c0c33b0200000003c0c33b020000000003010001000000"
    "00c0424a0200000003c0424a020000000003010001000000"
    "0080444a020000000380444a020000000003010001000000"
    "0000466b020000000300466b020000000003010001000000"
    "0040010002000000fb630100020000000003010001000000"
    "0040050002000000fb630500020000000003010001000000"
    "0040090002000000fb630900020000000003010001000000"
    "00400d0002000000fb630d00020000000003010001000000";

static size_t unhex(const char *h, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; h[0] && h[1] && n < cap; h += 2) {
        unsigned v;
        CHECK(sscanf(h, "%2x", &v) == 1);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static void test_dapf_idap(void)
{
    uint8_t prop[AISP_IDAP_CAPACITY * AISP_DAPF_T8020_ENTRY + 24];
    size_t plen = unhex(recorded_dapf_hex, prop, sizeof(prop));
    CHECK(plen == 384);
    /* A fake AML table: some bytes, the generated IDAP buffer, more bytes. */
    static const uint8_t head[0x28] = TEST_MACHINE_IDAP_HEADER;
    uint8_t aml[0x40 + TEST_MACHINE_IDAP_SIZE + 0x20];
    memset(aml, 0xa5, sizeof(aml));
    memcpy(aml + 0x40, head, sizeof(head));
    memset(aml + 0x40 + 0x28, 0, TEST_MACHINE_IDAP_SIZE - 0x28);
    struct aisp_dapf d;
    CHECK(aisp_idap_decode(aml + 0x40, TEST_MACHINE_IDAP_SIZE, &d) == AISP_E_STATE); /* unfilled: fail closed */

    /* Refusals leave the table untouched. */
    uint8_t keep[sizeof(aml)];
    memcpy(keep, aml, sizeof(aml));
    CHECK(aisp_idap_patch(aml, sizeof(aml), prop, plen - 1) == AISP_E_FORMAT);  /* not whole entries */
    CHECK(aisp_idap_patch(aml, sizeof(aml), prop, 0) == AISP_E_FORMAT);
    {
        static uint8_t big[(AISP_IDAP_CAPACITY + 1) * AISP_DAPF_T8020_ENTRY];
        CHECK(aisp_idap_patch(aml, sizeof(aml), big, sizeof(big)) == AISP_E_FORMAT); /* above capacity */
    }
    CHECK(aisp_idap_patch(aml, 0x40 + 0x100, prop, plen) == AISP_E_FORMAT);   /* buffer cut short */
    CHECK(memcmp(aml, keep, sizeof(aml)) == 0);
    {
        uint8_t two[2 * sizeof(aml)];
        memcpy(two, aml, sizeof(aml));
        memcpy(two + sizeof(aml), aml, sizeof(aml));
        CHECK(aisp_idap_patch(two, sizeof(two), prop, plen) == AISP_E_FORMAT); /* magic twice */
    }

    CHECK(aisp_idap_patch(aml, sizeof(aml), prop, plen) == AISP_OK);
    CHECK(aisp_idap_patch(aml, sizeof(aml), prop, plen) == AISP_E_FORMAT);   /* exactly once */
    CHECK(aml[0x3f] == 0xa5 && aml[0x40 + TEST_MACHINE_IDAP_SIZE] == 0xa5);    /* nothing outside */
    CHECK(aisp_idap_decode(aml + 0x40, TEST_MACHINE_IDAP_SIZE, &d) == AISP_OK);
    CHECK(d.count == 16 && d.format == AISP_DAPF_FORMAT_T8020 && d.base == 0x20ec000);
    CHECK(d.entry[0].start == 0x800b0c000ull && d.entry[0].end == 0x80152ffffull && d.entry[0].r0 == 0x11 &&
          d.entry[0].r4 == 1);
    /* entry 0 = the firmware text segment of the measured boot */
    CHECK(d.entry[0].start == 0x800b0c000ull && d.entry[0].end + 1 - d.entry[0].start == 0xa24000);
    CHECK(d.entry[1].start == 0xf00000000ull && d.entry[1].end == 0xfffffffffull && d.entry[1].r0 == 0x33);
    for (uint32_t i = 2; i < 16; i++)
        CHECK(d.entry[i].r0 == 0x31 && d.entry[i].r4 == 1);

    /* The plan: m1n1 dapf_init_t8020 order per slot, r0 last, stride 0x40. */
    struct aisp_dapf_write w[AISP_IDAP_CAPACITY * AISP_DAPF_WRITES_PER_ENTRY];
    uint32_t n = 0;
    CHECK(aisp_dapf_plan(&d, w, 63, &n) == AISP_E_RANGE);
    CHECK(aisp_dapf_plan(&d, w, AISP_IDAP_CAPACITY * AISP_DAPF_WRITES_PER_ENTRY, &n) == AISP_OK && n == 64);
    CHECK(w[0].offset == 0x20ec004 && w[0].value == 1 && w[0].width == 32);
    CHECK(w[1].offset == 0x20ec008 && w[1].value == 0x800b0c000ull && w[1].width == 64);
    CHECK(w[2].offset == 0x20ec010 && w[2].value == 0x80152ffffull && w[2].width == 64);
    CHECK(w[3].offset == 0x20ec000 && w[3].value == 0x11 && w[3].width == 32);
    CHECK(w[4].offset == 0x20ec044 && w[7].offset == 0x20ec040 && w[7].value == 0x33);
    CHECK(w[63].offset == 0x20ec000 + 15 * 0x40 && w[63].value == 0x31);
    for (uint32_t i = 0; i < n; i++)
        CHECK(w[i].offset >= d.base && w[i].offset < d.base + 0x4000); /* inside the one dapf page */
    CHECK(aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c000ull, 0x80152ffffull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0, 0, 0, 0)); /* E2d's read-back */
    /* EXP2687 read-back: the END register keeps bits 63:2 only (0x...ffff
     * reads 0x...fffc); START and r0/r4 read back exactly. */
    CHECK(aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c000ull, 0x80152fffcull));
    CHECK(aisp_dapf_slot_ok(&d.entry[1], 0x33, 1, 0xf00000000ull, 0xffffffffcull));
    for (uint32_t i = 0; i < 16; i++)
        CHECK(aisp_dapf_slot_ok(&d.entry[i], d.entry[i].r0, d.entry[i].r4, d.entry[i].start,
                                d.entry[i].end & ~3ull));
    /* Only the two low END bits are ignored: a 4-byte step, any START change,
     * or r0/r4 still fails. */
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c000ull, 0x80152fff8ull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c000ull, 0x801530000ull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c001ull, 0x80152fffcull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x11, 1, 0x800b0c004ull, 0x80152fffcull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x31, 1, 0x800b0c000ull, 0x80152fffcull));
    CHECK(!aisp_dapf_slot_ok(&d.entry[0], 0x11, 0, 0x800b0c000ull, 0x80152fffcull));
    {
        /* An entry whose END is not 3 mod 4 compares the same way. */
        struct aisp_dapf_entry e = {0x200014000ull, 0x2000163fbull, 1, 0x31};
        CHECK(aisp_dapf_slot_ok(&e, 0x31, 1, 0x200014000ull, 0x2000163f8ull));
        CHECK(aisp_dapf_slot_ok(&e, 0x31, 1, 0x200014000ull, 0x2000163fbull));
        CHECK(!aisp_dapf_slot_ok(&e, 0x31, 1, 0x200014000ull, 0x2000163f4ull));
        struct aisp_dapf_entry one = {0x23bc3c000ull, 0x23bc3c003ull, 1, 0x31}; /* a single word */
        CHECK(aisp_dapf_slot_ok(&one, 0x31, 1, 0x23bc3c000ull, 0x23bc3c000ull));
    }

    /* Decode rejects tampering after count and a bad nibble. */
    uint8_t bad[TEST_MACHINE_IDAP_SIZE];
    memcpy(bad, aml + 0x40, sizeof(bad));
    bad[0x28 + 16 * 24] = 1;
    CHECK(aisp_idap_decode(bad, sizeof(bad), &d) == AISP_E_FORMAT);
    memcpy(bad, aml + 0x40, sizeof(bad));
    bad[0x28 + 17] = 0x10;
    CHECK(aisp_idap_decode(bad, sizeof(bad), &d) == AISP_E_FORMAT);
    memcpy(bad, aml + 0x40, sizeof(bad));
    bad[0x28 + 8] = 0; bad[0x28 + 9] = 0; bad[0x28 + 10] = 0; bad[0x28 + 11] = 0; bad[0x28 + 12] = 0;
    CHECK(aisp_idap_decode(bad, sizeof(bad), &d) == AISP_E_FORMAT); /* end < start */
    CHECK(aisp_idap_decode(aml + 0x40, TEST_MACHINE_IDAP_SIZE - 1, &d) == AISP_E_FORMAT);

    /* Header refusals (cross-review): each field alone breaks the decode. */
    static const struct { uint32_t off, width; uint64_t value; int rc; } hdr[] = {
        {0x18, 8, 0, AISP_E_FORMAT},                  /* count 0 */
        {0x18, 8, AISP_IDAP_CAPACITY + 1, AISP_E_FORMAT}, /* count above capacity */
        {0x20, 8, 0, AISP_E_FORMAT},                  /* base 0 */
        {0x20, 8, 0x20ec040, AISP_E_FORMAT},          /* base not 16 KiB aligned */
        {0x08, 4, 2, AISP_E_FORMAT},                  /* version */
        {0x0c, 4, 2, AISP_E_FORMAT},                  /* format (t8110 not ported) */
        {0x10, 4, 48, AISP_E_FORMAT},                 /* entry size */
        {0x14, 4, 31, AISP_E_FORMAT},                 /* capacity */
        {0x00, 8, 0x3250414450534941ull, AISP_E_FORMAT}, /* magic "AISPDAP2" */
    };
    for (size_t k = 0; k < sizeof(hdr) / sizeof(hdr[0]); k++) {
        memcpy(bad, aml + 0x40, sizeof(bad));
        for (uint32_t b = 0; b < hdr[k].width; b++)
            bad[hdr[k].off + b] = (uint8_t)(hdr[k].value >> (8 * b));
        CHECK(aisp_idap_decode(bad, sizeof(bad), &d) == hdr[k].rc);
    }
    memcpy(bad, aml + 0x40, sizeof(bad));
    CHECK(aisp_idap_decode(bad, sizeof(bad), &d) == AISP_OK); /* the unmodified copy still decodes */

    /* F4: entry 0 = ICFG text segment of the same boot; nothing in guest RAM. */
    struct aisp_machine m;
    memset(&m, 0, sizeof(m));
    m.seg[0].phys = 0x800b0c000ull, m.seg[0].size = 0xa24000;
    m.seg[1].phys = 0x801b50000ull, m.seg[1].iova = 0xa24000, m.seg[1].size = 0x430000;
    m.dma.ram_base = 0x818000000ull, m.dma.ram_end = 0xa00000000ull;
    m.dma.low_ipa = 0x100000, m.dma.low_pa = 0x8a0100000ull, m.dma.low_size = 0x3ff00000;
    CHECK(aisp_dapf_check_machine(&d, &m) == AISP_OK);
    m.seg[0].size = 0xa20000;
    CHECK(aisp_dapf_check_machine(&d, &m) == AISP_E_STATE); /* text moved / stale IDAP */
    m.seg[0].size = 0xa24000;
    m.seg[0].phys = 0x800b10000ull;
    CHECK(aisp_dapf_check_machine(&d, &m) == AISP_E_STATE);
    m.seg[0].phys = 0x800b0c000ull;
    struct aisp_dapf r = d;
    r.entry[7].start = 0x9ff000000ull, r.entry[7].end = 0x9ff003fffull; /* inside identity RAM */
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_E_RANGE);
    r = d;
    r.entry[3].start = 0x817ffc000ull, r.entry[3].end = 0x818000000ull; /* touches the first RAM byte */
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_E_RANGE);
    r = d;
    r.entry[3].start = 0x817ffc000ull, r.entry[3].end = 0x817ffffffull; /* ends just below RAM */
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_OK);
    r.entry[3].start = 0x9fffff000ull, r.entry[3].end = 0xa00003fffull; /* covers the last RAM byte */
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_E_RANGE);
    r.entry[3].start = 0xa00000000ull, r.entry[3].end = 0xa00003fffull; /* starts at ram_end (exclusive) */
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_OK);
    m.dma.ram_base = 0x900000000ull; /* low window backing checked on its own */
    r.entry[3].start = 0x8a0100000ull, r.entry[3].end = 0x8a0103fffull;
    CHECK(aisp_dapf_check_machine(&r, &m) == AISP_E_RANGE);
}

/* Deadline-based waits (CAM-E2d: 1000 x "1 ms" took 16 s on Windows). */
static void test_wait_deadline(void)
{
    struct aisp_boot st;
    /* Each "1 ms" stall really lasts 16 ms: the stage-1 wait still ends at
     * 1 s of wall time, after about 63 polls, not 1000 (16 s). */
    struct fake a = {0};
    a.revision = S->revision;
    a.asc_status = 0x22;
    a.fail_at = 1;
    a.oversleep = 16;
    struct aisp_ops oa = ops_for(&a);
    oa.now_us = f_now;
    CHECK(f_map_new(&a, 0x0, 0x9b4000) == 0 && f_map_new(&a, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_boot_firmware(&oa, ref_seg, 0x1800000, 1, &st) == AISP_E_TIMEOUT);
    CHECK(a.clock >= 1000000 && a.clock < 1000000 + 16000 + 16000);
    CHECK(a.polls >= 62 && a.polls <= 64);
    fake_free(&a);
    /* Exact clock: same budget and poll count as the counted fallback. */
    struct fake b = {0};
    b.revision = S->revision;
    b.asc_status = 0x22;
    b.fail_at = 1;
    b.oversleep = 1;
    struct aisp_ops ob = ops_for(&b);
    ob.now_us = f_now;
    CHECK(f_map_new(&b, 0x0, 0x9b4000) == 0 && f_map_new(&b, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_boot_firmware(&ob, ref_seg, 0x1800000, 1, &st) == AISP_E_TIMEOUT);
    CHECK(b.clock == (uint64_t)AISP_POLL_STEPS * AISP_POLL_STEP_US && b.polls == AISP_POLL_STEPS);
    fake_free(&b);
    /* A clock that never advances still ends (requested time x 16). */
    struct fake c = {0};
    c.revision = S->revision;
    c.asc_status = 0x22;
    c.fail_at = 1;
    c.oversleep = 0;
    struct aisp_ops oc = ops_for(&c);
    oc.now_us = f_now;
    CHECK(f_map_new(&c, 0x0, 0x9b4000) == 0 && f_map_new(&c, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_boot_firmware(&oc, ref_seg, 0x1800000, 1, &st) == AISP_E_TIMEOUT);
    CHECK(c.stalls == 16ull * AISP_POLL_STEPS * AISP_POLL_STEP_US);
    fake_free(&c);
    /* A boot that succeeds is unaffected by the clock. */
    struct fake d = {0};
    d.revision = S->revision;
    d.asc_status = 0x2a;
    d.oversleep = 16;
    struct aisp_ops od = ops_for(&d);
    od.now_us = f_now;
    CHECK(f_map_new(&d, 0x0, 0x9b4000) == 0 && f_map_new(&d, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_boot_firmware(&od, ref_seg, 0x1800000, 1, &st) == AISP_OK && st.phase == AISP_PHASE_READY);
    fake_free(&d);
    /* Power-on poll: a state that never follows ends at 10 ms of wall time. */
    struct fake e = {0};
    e.oversleep = 16;
    struct aisp_ops oe = ops_for(&e);
    oe.now_us = f_now;
    oe.pmgr_read32 = f_pmgr_read_stuck;
    CHECK(aisp_power_on(&oe) == AISP_E_TIMEOUT);
    CHECK(e.clock >= AISP_PMGR_POLL_US && e.clock < AISP_PMGR_POLL_US + 2 * 160);
}

/* U10: DART fault line served in the ISR (DESIGN.md U10).  Fake register file
 * per instance; ERROR is write-1-to-clear. */
static uint32_t dart_fake[3][0x200 / 4];
static uint32_t dart_fake_writes;
static uint32_t dart_rd(void *ctx, uint32_t inst, uint32_t off)
{
    (void)ctx;
    return dart_fake[inst][off / 4];
}
static void dart_wr(void *ctx, uint32_t inst, uint32_t off, uint32_t v)
{
    (void)ctx;
    dart_fake_writes++;
    if (off == aisp_dart_format(AISP_DART_GEN1)->error_reg)
        dart_fake[inst][off / 4] &= ~v; /* W1C */
    else
        dart_fake[inst][off / 4] = v;
}

static void test_dart_errors(void)
{
    const struct aisp_dart_format *f = aisp_dart_format(AISP_DART_GEN1);
    CHECK(f && f->error_reg == 0x40 && f->error_addr_lo == 0x50 && f->error_addr_hi == 0x54 &&
          f->error_flag == 0x80000000u);
    const struct aisp_dart_format *g2 = aisp_dart_format(AISP_DART_GEN2);
    CHECK(g2 && g2->error_reg == 0x100 && g2->error_addr_lo == 0x170 && g2->error_addr_hi == 0x174 &&
          g2->error_flag == 0x80000000u);
    CHECK(aisp_dart_format(AISP_DART_GEN1_WIDE)->error_reg == 0x40);

    struct aisp_dart_fault fault;
    memset(dart_fake, 0, sizeof(dart_fake));
    dart_fake_writes = 0;
    /* Nothing latched: no write at all (a shared ISR call must not touch a
     * clean DART), result 0. */
    memset(&fault, 0, sizeof(fault));
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 0);
    CHECK(dart_fake_writes == 0 && fault.error == 0);

    /* A code bit without FLAG is not a fault and is left alone. */
    dart_fake[1][0x40 / 4] = 0x800; /* NO_DAPF_MATCH without FLAG */
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 0 && dart_fake_writes == 0);
    dart_fake[1][0x40 / 4] = 0;

    /* E2d-style word on instance 2: FLAG | STREAM 0 | NO_DAPF_MATCH | WRITE.
     * Recorded with its address, cleared by writing the read value back. */
    dart_fake[2][0x40 / 4] = 0x80000c00u;
    dart_fake[2][0x50 / 4] = 0x0a2c4000u;
    dart_fake[2][0x54 / 4] = 0x1u;
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 1);
    CHECK(fault.instance == 2 && fault.error == 0x80000c00u && fault.addr_lo == 0x0a2c4000u && fault.addr_hi == 1);
    CHECK(dart_fake[2][0x40 / 4] == 0 && dart_fake_writes == 1); /* level line drops */

    /* Two instances latched: both cleared, the first recorded fault kept. */
    dart_fake[0][0x40 / 4] = 0x80000004u; /* NO_PTE */
    dart_fake[1][0x40 / 4] = 0x80000001u; /* NO_TTBR */
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 2);
    CHECK(fault.instance == 2 && fault.error == 0x80000c00u);
    CHECK(dart_fake[0][0x40 / 4] == 0 && dart_fake[1][0x40 / 4] == 0);
    memset(&fault, 0, sizeof(fault));
    dart_fake[0][0x40 / 4] = 0x80000004u;
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 1 && fault.instance == 0 &&
          fault.error == 0x80000004u);

    /* Refusals: no format, no callbacks, too many instances. */
    CHECK(aisp_dart_service_errors(NULL, 3, dart_rd, dart_wr, NULL, &fault) == 0);
    CHECK(aisp_dart_service_errors(f, 3, NULL, dart_wr, NULL, &fault) == 0);
    CHECK(aisp_dart_service_errors(f, AISP_DART_MAX_INSTANCES + 1, dart_rd, dart_wr, NULL, &fault) == 0);
}

/* Teardown decision (U10 follow-up): every state in which the firmware may
 * hold a configured or running sensor channel needs CH_STOP + BUFFER_RETURN
 * and a shutdown, FAULT included (a DART fault mid-stream must not leave the
 * channel running); after it the state returns to IDLE through the events
 * the machine accepts. */
static void test_stream_teardown(void)
{
    CHECK(!aisp_stream_needs_teardown(AISP_STREAM_IDLE));
    CHECK(aisp_stream_needs_teardown(AISP_STREAM_CONFIGURED));
    CHECK(aisp_stream_needs_teardown(AISP_STREAM_STREAMING));
    CHECK(aisp_stream_needs_teardown(AISP_STREAM_STOPPING));
    CHECK(aisp_stream_needs_teardown(AISP_STREAM_FAULT));
    for (int st = AISP_STREAM_IDLE; st <= AISP_STREAM_FAULT; st++) {
        enum aisp_stream_state s = (enum aisp_stream_state)st;
        CHECK(aisp_stream_teardown_done(s, &s) == AISP_OK && s == AISP_STREAM_IDLE);
        CHECK(!aisp_stream_may_deliver(s));
    }
    /* A fault is accepted from every state and never delivers. */
    for (int st = AISP_STREAM_IDLE; st <= AISP_STREAM_FAULT; st++) {
        enum aisp_stream_state s;
        CHECK(aisp_stream_next((enum aisp_stream_state)st, AISP_EV_FAULT, &s) == AISP_OK && s == AISP_STREAM_FAULT);
        CHECK(!aisp_stream_may_deliver(s));
    }
}

/* Session sequencer (privacy review P1/P2/P3/P6): the Windows layer's power-up,
 * stream start and stop are this sequence with its steps as callbacks.
 * Failure injection at every step: nothing stays powered, a booted firmware is
 * always shut down, a channel that may have been configured is always stopped
 * and scrubbed first. */
#define SS_TRACE_MAX 32
struct ss_fake {
    int fail_at; /* enum aisp_session_step that fails, -1 none */
    char trace[SS_TRACE_MAX];
    int n;
};
static void ss_rec(struct ss_fake *f, char c)
{
    if (f->n < SS_TRACE_MAX - 1)
        f->trace[f->n++] = c;
    f->trace[f->n] = 0;
}
static int ss_step(void *ctx, enum aisp_session_step s)
{
    struct ss_fake *f = ctx;
    static const char code[] = "PNBFCHSU"; /* parent, power_oN, svc Boot, Firmware boot, Configure,
                                              Hold, ch_Start, sUbmit frames */
    ss_rec(f, code[s]);
    return (int)s == f->fail_at ? AISP_E_STATE : AISP_OK;
}
static void ss_off(void *ctx) { ss_rec(ctx, 'o'); }
static void ss_shut(void *ctx) { ss_rec(ctx, 'x'); }
static void ss_stopch(void *ctx) { ss_rec(ctx, 'c'); }
static void ss_scrub(void *ctx) { ss_rec(ctx, 'z'); }
static int ss_fault_after = -1; /* round 3 H3: a fault seen after this step (enum), -1 never */
static bool ss_faulted(void *ctx)
{
    struct ss_fake *f = ctx;
    /* the last recorded step code */
    static const char code[] = "PNBFCHSU";
    if (ss_fault_after < 0 || f->n == 0)
        return false;
    const char *p = strchr(code, f->trace[f->n - 1]);
    return p && (int)(p - code) >= ss_fault_after;
}

static void ss_run(int fail_at, bool hold_only, int which, struct ss_fake *f, int *rc)
{
    memset(f, 0, sizeof(*f));
    f->fail_at = fail_at;
    const struct aisp_session_ops o = {ss_step, ss_off, ss_shut, ss_stopch, ss_scrub, ss_faulted, f};
    if (which == 0)
        *rc = aisp_session_power_up(&o);
    else if (which == 1)
        *rc = aisp_session_start(&o, hold_only);
    else {
        aisp_session_stop(&o);
        *rc = AISP_OK;
    }
}

static void test_session_sequencer(void)
{
    struct ss_fake f;
    int rc;
    /* Power-up, success and each failure (P2). */
    ss_run(-1, false, 0, &f, &rc);
    CHECK(rc == AISP_OK && !strcmp(f.trace, "PNBF"));
    ss_run(AISP_SS_PARENT, false, 0, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "P"));          /* nothing powered */
    ss_run(AISP_SS_POWER_ON, false, 0, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PN"));         /* the step undoes its own partial power-on
                                                              (aisp_power_on); no second power-off (R8) */
    ss_run(AISP_SS_SVC_BOOT, false, 0, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBo"));       /* P2: domains off */
    ss_run(AISP_SS_FW_BOOT, false, 0, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBFx"));      /* full shutdown */

    /* Stream start: success, then each failure (P1). */
    ss_run(-1, false, 1, &f, &rc);
    CHECK(rc == AISP_OK && !strcmp(f.trace, "PNBFCSU"));
    ss_run(AISP_SS_CONFIGURE, false, 1, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBFCczx"));
    ss_run(AISP_SS_CH_START, false, 1, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBFCSczx"));
    ss_run(AISP_SS_SUBMIT_FRAMES, false, 1, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBFCSUczx")); /* P1: post-ack failure ends OFF */
    ss_run(AISP_SS_SVC_BOOT, false, 1, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBo"));
    /* S2a: hold, never CH_START, always torn down and refused. */
    ss_run(-1, true, 1, &f, &rc);
    CHECK(rc != AISP_OK && !strcmp(f.trace, "PNBFCHczx") && !strchr(f.trace, 'S'));

    /* Exhaustive: every failing step, both modes - the trace never ends
     * powered (last call o or x unless success), x/o exactly once, c and z
     * exactly when the firmware booted, z before x, no S in hold mode. */
    for (int hold = 0; hold < 2; hold++)
        for (int k = -1; k <= AISP_SS_SUBMIT_FRAMES; k++) {
            ss_run(k, hold != 0, 1, &f, &rc);
            const char *t = f.trace;
            size_t len = strlen(t);
            bool booted = strchr(t, 'F') && k != AISP_SS_FW_BOOT;
            int offs = 0;
            for (const char *q = t; *q; q++)
                offs += (*q == 'o' || *q == 'x');
            if (rc == AISP_OK) {
                CHECK(!hold && offs == 0 && t[len - 1] == 'U');
                continue;
            }
            if (k == AISP_SS_PARENT) { /* refused before any power-on */
                CHECK(!strcmp(t, "P"));
                continue;
            }
            if (k == AISP_SS_POWER_ON) { /* the step left nothing powered */
                CHECK(!strcmp(t, "PN"));
                continue;
            }
            CHECK(offs == 1 && (t[len - 1] == 'o' || t[len - 1] == 'x'));
            CHECK((strchr(t, 'c') != NULL) == booted && (strchr(t, 'z') != NULL) == booted);
            if (booted)
                CHECK(strchr(t, 'z') < strchr(t, 'x') && strchr(t, 'c') < strchr(t, 'z'));
            if (hold)
                CHECK(!strchr(t, 'S') && !strchr(t, 'U'));
        }

    /* Round 3 H3: a fault seen during a start fails it at the next check,
     * from the firmware boot on: teardown, never STREAMING. */
    for (int k = AISP_SS_FW_BOOT; k <= AISP_SS_SUBMIT_FRAMES; k++) {
        if (k == AISP_SS_HOLD)
            continue;
        ss_fault_after = k;
        ss_run(-1, false, 1, &f, &rc);
        CHECK(rc != AISP_OK);
        size_t len = strlen(f.trace);
        CHECK(len >= 3 && !strcmp(f.trace + len - 3, "czx"));
    }
    ss_fault_after = -1;

    /* Stop (pin stop, D3, DART fault): stop channel, scrub, shut down. */
    ss_run(-1, false, 2, &f, &rc);
    CHECK(!strcmp(f.trace, "czx"));
    CHECK(aisp_session_power_up(NULL) == AISP_E_ARG && aisp_session_start(NULL, false) == AISP_E_ARG);
}

/* Device policy (round-2 review R1/R8): the fault consequence belongs to every
 * teardown that starts from FAULT or with a DART fault latched; resume restarts
 * only an acquisition that saw no fault; a fault while no channel is held is
 * cleared.  A small model replays the Windows call points (ISR, DPC, fault
 * work item, D3, D0 + resume, PnP stop/start, pin stop) in every order. */
enum pm_ev { PM_ISR_FAULT, PM_DPC, PM_WORK, PM_D3, PM_D0, PM_PNP_STOP, PM_PNP_START, PM_PIN_STOP, PM_N };
struct pm {
    struct aisp_dev_state d;
    bool work_queued, restarted, started_without_acquire, pnp_stopped;
};
static void pm_teardown(struct pm *m)
{
    if (aisp_policy_teardown(&m->d))
        m->d.stream = AISP_STREAM_IDLE; /* CH_STOP + BUFFER_RETURN, scrub, shutdown */
}
static void pm_event(struct pm *m, enum pm_ev e)
{
    switch (e) {
    case PM_ISR_FAULT: /* ISR: DART ERROR latched (only while the ISP is up) */
        if (m->d.in_d0 && aisp_stream_needs_teardown(m->d.stream))
            aisp_policy_isr_fault(&m->d);
        break;
    case PM_DPC: {
        uint32_t gen = 0;
        if (m->d.dart_faulted && aisp_policy_dart_fault(&m->d, &gen))
            m->work_queued = true;
        break;
    }
    case PM_WORK:
        if (m->work_queued) {
            m->work_queued = false;
            pm_teardown(m);
        }
        break;
    case PM_D3:
        if (m->d.in_d0) {
            m->d.in_d0 = false;
            pm_teardown(m);
        }
        break;
    case PM_D0:
        if (!m->d.in_d0) {
            m->d.in_d0 = true;
            if (aisp_policy_resume_restart(&m->d)) {
                m->restarted = true;
                m->d.stream = AISP_STREAM_STREAMING;
            }
        }
        break;
    case PM_PNP_STOP:
        pm_teardown(m);
        m->pnp_stopped = true;
        break;
    case PM_PNP_START: /* only after a PnP stop; detection only, never a stream */
        if (m->pnp_stopped) {
            m->pnp_stopped = false;
            if (aisp_stream_needs_teardown(m->d.stream) || aisp_policy_resume_restart(&m->d))
                m->started_without_acquire = true;
        }
        break;
    case PM_PIN_STOP:
        m->d.client_acquired = false;
        pm_teardown(m);
        break;
    default:
        break;
    }
}

static void test_device_policy(void)
{
    struct aisp_dev_state d;
    memset(&d, 0, sizeof(d));
    /* Unit decisions. */
    aisp_policy_acquire(&d);
    CHECK(d.client_acquired && !d.device_fault);
    d.stream = AISP_STREAM_FAULT;
    CHECK(aisp_policy_teardown(&d) && d.device_fault && !d.client_acquired && !d.dart_faulted);
    d.stream = AISP_STREAM_IDLE;
    d.in_d0 = true;
    CHECK(!aisp_policy_resume_restart(&d)); /* no client */
    aisp_policy_acquire(&d);                 /* a new user action clears the fault */
    CHECK(!d.device_fault && aisp_policy_resume_restart(&d));
    d.stream = AISP_STREAM_STREAMING;
    d.dart_faulted = true;                   /* teardown before the DPC saw the fault */
    CHECK(aisp_policy_teardown(&d) && d.device_fault && !d.client_acquired);
    memset(&d, 0, sizeof(d));
    d.dart_faulted = true;                   /* fault while no channel is held: latch cleared, */
    uint32_t g = 99;                         /* the fault stays seen (sticky, round 3)        */
    CHECK(!aisp_policy_dart_fault(&d, &g) && !d.dart_faulted && d.device_fault && g == 99);
    d.stream = AISP_STREAM_STREAMING;
    d.dart_faulted = true;
    d.gen = 7;
    CHECK(aisp_policy_dart_fault(&d, &g) && d.stream == AISP_STREAM_FAULT && g == 7);

    /* Every order of up to six events after a fault while streaming: the
     * stream is never restarted without a new acquisition, and every path that
     * tears down a faulted stream records the device fault. */
    uint32_t seqs = 0;
    for (uint32_t code = 0; code < 7u * 7u * 7u * 7u * 7u * 7u; code++) {
        struct pm m;
        memset(&m, 0, sizeof(m));
        aisp_policy_acquire(&m.d);
        m.d.in_d0 = true;
        m.d.stream = AISP_STREAM_STREAMING;
        pm_event(&m, PM_ISR_FAULT);
        uint32_t c = code;
        for (int i = 0; i < 6; i++, c /= 7)
            pm_event(&m, (enum pm_ev)(c % 7 + 1)); /* events after the ISR fault */
        if (m.restarted || m.started_without_acquire)
            printf("policy model counterexample code %u (restart %d, start %d)\n", code, m.restarted,
                   m.started_without_acquire);
        CHECK(!m.restarted && !m.started_without_acquire);
        if (m.d.stream == AISP_STREAM_IDLE)
            CHECK(m.d.device_fault && !m.d.client_acquired);
        seqs++;
    }
    CHECK(seqs == 117649u);
    /* Control: without a fault, D3 then D0 restarts an acquired stream. */
    {
        struct pm m;
        memset(&m, 0, sizeof(m));
        aisp_policy_acquire(&m.d);
        m.d.in_d0 = true;
        m.d.stream = AISP_STREAM_STREAMING;
        pm_event(&m, PM_D3);
        pm_event(&m, PM_D0);
        CHECK(m.restarted && !m.d.device_fault);
    }
}

/* Round 3 (H1/H2/H3/G2): non-atomic teardowns, a second fault, a fault during
 * a start (user or resume), a stale fault work item.  Events are applied in
 * every order up to seven; invariants:
 *  - an automatic (resume) start never reaches STREAMING after a fault seen
 *    since the last user acquisition;
 *  - a start during which a fault occurred never reaches STREAMING;
 *  - a fault work item never tears down a stream acquired after its fault. */
enum r3_ev { R3_ISR, R3_DPC, R3_WORK, R3_D3, R3_D0, R3_TD_END, R3_ACQUIRE, R3_START_END, R3_PIN_STOP, R3_N };
enum r3_phase { R3_RUN, R3_TEARDOWN, R3_STARTING };
struct r3 {
    struct aisp_dev_state d;
    enum r3_phase phase;
    bool auto_start, fault_in_start, fault_since_acquire, work_queued, bad;
    uint32_t work_gen;
};
static void r3_teardown_begin(struct r3 *m)
{
    if (m->phase == R3_STARTING) /* a start interrupted by a stop: the start fails */
        m->phase = R3_RUN;
    if (aisp_policy_teardown(&m->d)) {
        m->d.stream = AISP_STREAM_STOPPING; /* CH_STOP in flight: faults may still arrive */
        m->phase = R3_TEARDOWN;
    }
}
static void r3_teardown_end(struct r3 *m)
{
    if (m->phase != R3_TEARDOWN)
        return;
    enum aisp_stream_state n;
    CHECK(aisp_stream_teardown_done(m->d.stream, &n) == AISP_OK);
    m->d.stream = n;
    m->phase = R3_RUN;
}
static void r3_start_begin(struct r3 *m, bool automatic)
{
    m->phase = R3_STARTING;
    m->auto_start = automatic;
    m->fault_in_start = false;
    m->d.stream = AISP_STREAM_CONFIGURED;
}
static void r3_event(struct r3 *m, enum r3_ev e)
{
    switch (e) {
    case R3_ISR:
        if (m->d.in_d0 && aisp_stream_needs_teardown(m->d.stream)) {
            aisp_policy_isr_fault(&m->d);
            m->fault_since_acquire = true;
            if (m->phase == R3_STARTING)
                m->fault_in_start = true;
        }
        break;
    case R3_DPC: {
        uint32_t gen;
        if (m->d.dart_faulted && aisp_policy_dart_fault(&m->d, &gen) && !m->work_queued) {
            m->work_queued = true;
            m->work_gen = gen;
        }
        break;
    }
    case R3_WORK:
        if (m->work_queued) {
            m->work_queued = false;
            bool applies = aisp_policy_fault_work(&m->d, m->work_gen);
            if (applies && m->work_gen != m->d.gen)
                m->bad = true; /* stale item touched a newer stream */
            if (applies)
                r3_teardown_begin(m);
        }
        break;
    case R3_D3:
        if (m->d.in_d0) {
            m->d.in_d0 = false;
            r3_teardown_begin(m);
            r3_teardown_end(m); /* D3 completes its teardown before the IRP returns */
        }
        break;
    case R3_D0:
        if (!m->d.in_d0) {
            m->d.in_d0 = true;
            if (aisp_policy_resume_restart(&m->d))
                r3_start_begin(m, true);
        }
        break;
    case R3_TD_END:
        r3_teardown_end(m);
        break;
    case R3_ACQUIRE: /* a new user action, only from a stopped pin */
        if (m->d.in_d0 && !m->d.client_acquired && m->d.stream == AISP_STREAM_IDLE && m->phase == R3_RUN) {
            aisp_policy_acquire(&m->d);
            m->fault_since_acquire = false;
            r3_start_begin(m, false);
        }
        break;
    case R3_START_END:
        if (m->phase == R3_STARTING) {
            if (aisp_policy_start_faulted(&m->d)) {
                r3_teardown_begin(m); /* the start fails: teardown */
                r3_teardown_end(m);
            } else {
                if (m->fault_in_start || (m->auto_start && m->fault_since_acquire))
                    m->bad = true;
                m->d.stream = AISP_STREAM_STREAMING;
                m->phase = R3_RUN;
            }
        }
        break;
    case R3_PIN_STOP:
        if (m->d.client_acquired) {
            m->d.client_acquired = false;
            r3_teardown_begin(m);
            r3_teardown_end(m);
        }
        break;
    default:
        break;
    }
}

static void test_device_policy_round3(void)
{
    /* Unit: the sticky fault, the work generation, the start check. */
    struct aisp_dev_state d;
    memset(&d, 0, sizeof(d));
    aisp_policy_acquire(&d);
    uint32_t g0 = d.gen;
    d.stream = AISP_STREAM_STREAMING;
    aisp_policy_isr_fault(&d);
    CHECK(d.dart_faulted && d.device_fault && aisp_policy_start_faulted(&d));
    CHECK(!aisp_policy_fault_work(&d, g0 + 1));  /* another generation: stale */
    CHECK(aisp_policy_fault_work(&d, g0));
    d.stream = AISP_STREAM_IDLE;                 /* torn down elsewhere: nothing to do */
    CHECK(!aisp_policy_fault_work(&d, g0));
    d.dart_faulted = false;
    d.in_d0 = true;
    CHECK(!aisp_policy_resume_restart(&d));      /* H1: sticky although the client is still set */
    aisp_policy_acquire(&d);
    CHECK(d.gen == g0 + 1 && !d.device_fault && !aisp_policy_start_faulted(&d));

    uint32_t runs = 0, bad = 0;
    uint32_t total = 1;
    for (int i = 0; i < 7; i++)
        total *= R3_N;
    for (uint32_t code = 0; code < total; code++) {
        struct r3 m;
        memset(&m, 0, sizeof(m));
        m.d.in_d0 = true;
        aisp_policy_acquire(&m.d);
        m.d.stream = AISP_STREAM_STREAMING;
        uint32_t c = code;
        for (int i = 0; i < 7; i++, c /= R3_N)
            r3_event(&m, (enum r3_ev)(c % R3_N));
        bad += m.bad;
        runs++;
    }
    CHECK(bad == 0);
    CHECK(runs == total);
}

/* EXP2800 (camera S1b stop): AIC 251 stormed at ~171k/s once 0.12.1.3
 * connected it.  (1) Every DART status bit is cleared before the line is
 * connected and at every shutdown (Asahi apple_dart_hw_reset clears ERROR
 * "before the interrupt is unmasked"; m1n1 dart8020.py writes all ones).
 * (2) A bounded storm guard trips on unproductive interrupts so the driver
 * can mask the line and fail the device instead of livelocking. */
static void test_dart_quiesce_and_storm_guard(void)
{
    const struct aisp_dart_format *f = aisp_dart_format(AISP_DART_GEN1);
    memset(dart_fake, 0, sizeof(dart_fake));
    dart_fake_writes = 0;
    /* EXP2799's words at init: status without FLAG on all three instances. */
    dart_fake[0][0x40 / 4] = 0x09000400u;
    dart_fake[1][0x40 / 4] = 0x0f0b0000u;
    dart_fake[2][0x40 / 4] = 0x02000000u;
    struct aisp_dart_fault fault;
    memset(&fault, 0, sizeof(fault));
    CHECK(aisp_dart_service_errors(f, 3, dart_rd, dart_wr, NULL, &fault) == 0); /* no FLAG: not a fault */
    CHECK(aisp_dart_quiesce(f, 3, dart_rd, dart_wr, NULL) == 3);               /* but cleared before connect */
    for (int i = 0; i < 3; i++)
        CHECK(dart_fake[i][0x40 / 4] == 0);
    CHECK(aisp_dart_quiesce(f, 3, dart_rd, dart_wr, NULL) == 0); /* clean: still written (all ones), counts 0 */
    CHECK(aisp_dart_quiesce(NULL, 3, dart_rd, dart_wr, NULL) == 0);
    CHECK(aisp_dart_quiesce(f, AISP_DART_MAX_INSTANCES + 1, dart_rd, dart_wr, NULL) == 0);

    /* Storm guard: unproductive invocations within one window trip it once. */
    struct aisp_storm g;
    aisp_storm_init(&g);
    uint64_t t = 1000000;
    int trips = 0;
    for (uint32_t i = 0; i < AISP_STORM_LIMIT; i++)
        trips += aisp_storm_note(&g, t + i, false);
    CHECK(trips == 0 && !g.tripped);
    CHECK(aisp_storm_note(&g, t + AISP_STORM_LIMIT, false) && g.tripped); /* the trip */
    CHECK(!aisp_storm_note(&g, t + AISP_STORM_LIMIT + 1, false));       /* only once */
    /* Productive interrupts never trip; the window restarts. */
    aisp_storm_init(&g);
    for (uint32_t i = 0; i < 10u * AISP_STORM_LIMIT; i++)
        CHECK(!aisp_storm_note(&g, t + i, true));
    /* A slow trickle of unproductive ones (one per window) never trips. */
    aisp_storm_init(&g);
    for (uint32_t i = 0; i < 1000; i++)
        CHECK(!aisp_storm_note(&g, t + (uint64_t)i * AISP_STORM_WINDOW_US, false));
    /* EXP2800's rate (171 411/s) trips within the first window. */
    aisp_storm_init(&g);
    bool tripped = false;
    for (uint32_t i = 0; i < 171411 && !tripped; i++)
        tripped = aisp_storm_note(&g, t + (uint64_t)i * 1000000u / 171411u, false);
    CHECK(tripped && g.trip_us - t < AISP_STORM_WINDOW_US);
    /* Under the m1n1 IRQ_PACE opt-in (7737b19e) an unacknowledged line is
     * re-enabled once per 200 us tick: at most 5000/s.  The guard must still
     * trip at that rate, within one window. */
    aisp_storm_init(&g);
    tripped = false;
    for (uint32_t i = 0; i < 5000 && !tripped; i++)
        tripped = aisp_storm_note(&g, t + (uint64_t)i * 200u, false);
    CHECK(tripped && g.trip_us - t < AISP_STORM_WINDOW_US);
    /* ... and a quarter of it (1250/s, one call per 800 us) does not. */
    aisp_storm_init(&g);
    tripped = false;
    for (uint32_t i = 0; i < 5000 && !tripped; i++)
        tripped = aisp_storm_note(&g, t + (uint64_t)i * 800u, false);
    CHECK(!tripped);
}

int main(void)
{
    S = aisp_soc_lookup(TEST_MACHINE_SOC_ID);
    SENSOR = aisp_sensor_lookup(0x248);
    CHECK(S != NULL && SENSOR != NULL);
    test_messages();
    test_chan_table();
    test_plan_and_bootargs();
    test_machine_contract();
    test_icfg_patch();
    test_allocator_and_sharedmalloc();
    test_buffers_and_frames();
    test_commands();
    test_detection_and_setfile();
    test_stream_machine();
    test_dart_and_dma();
    test_acpi_windows_cover_registers();
    test_boot_handshake();
    test_boot_diag_snapshot();
    test_dapf_idap();
    test_wait_deadline();
    test_stream_exhaustive();
    test_plan_invariants();
    test_iova_allocator_property();
    test_msg_roundtrip();
    test_privacy_gate_and_formats();
    test_dart_map_precheck();
    test_svc_model();
    test_measured_j313_segments();
    test_dart_errors();
    test_stream_teardown();
    test_session_sequencer();
    test_device_policy();
    test_device_policy_round3();
    test_dart_quiesce_and_storm_guard();
    printf("apple_isp_test: %d checks OK\n", checks);
    return 0;
}
