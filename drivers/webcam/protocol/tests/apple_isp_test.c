/* Host test for the Apple ISP protocol library.
 * Reference values are the m1n1 proxyclient traces quoted in
 * proxyclient/m1n1/fw/isp/{isp_base,isp_cmd,isp_vid,__init__}.py (t8103,
 * macOS 12.3 firmware) and the Asahi t8103/isp-imx248 device tree. */
#include "apple_isp.h"
#include "apple_isp_acpi.generated.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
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
    CHECK(aisp_heap_top_for(AISP_REVISION_T8103, AISP_OS_FW_12_3, &top) == AISP_OK && top == 0x1800000);
    CHECK(aisp_heap_top_for(AISP_REVISION_T8103, AISP_OS_FW_13_5, &top) == AISP_OK && top == 0x1000000);
    CHECK(aisp_heap_top_for(0xb3091, AISP_OS_FW_13_5, &top) == AISP_E_REVISION);
    CHECK(aisp_heap_top_for(AISP_REVISION_T8103, AISP_OS_FW_UNKNOWN, &top) == AISP_E_REVISION);

    struct aisp_iova_plan p;
    CHECK(aisp_plan_static(ref_seg, 0x1800000, &p) == AISP_OK);
    CHECK(p.heap_iova == 0xdd0000 && p.heap_size == 0xa30000); /* isp_base.py stage0 */
    CHECK(p.ipc_iova == 0x1804000 && p.ipc_size == 0x1c000);
    struct aisp_stage1_report rep = {7, 0xef40, 1, 0x2200000, 0};
    CHECK(aisp_plan_after_stage1(&rep, &p) == AISP_OK);
    CHECK(p.extra_iova == 0x1824000 && p.extra_size == 0x2200000);
    CHECK(p.bootargs_iova == 0x1812f80);
    CHECK(p.cmd_iova == 0x1813140);
    CHECK(p.dyn_base == 0x3a28000); /* DART iova_range start in isp_base.py */

    struct aisp_bootargs ba;
    uint8_t raw[AISP_BOOTARGS_SIZE];
    aisp_bootargs_from_plan(&p, AISP_PLATFORM_ID_J313, &ba);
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
    CHECK(aisp_plan_after_stage1(&rep, &p) == AISP_OK);
    aisp_bootargs_from_plan(&p, AISP_PLATFORM_ID_J313, &ba);
    CHECK(ba.shared_base == 0x1000000 && ba.shared_size == 0xf000000);
    CHECK(ba.unk_iova1 == (uint32_t)(p.bootargs_iova + 0x174));
    /* Rejections. */
    CHECK(aisp_plan_static(ref_seg, 0xd00000, &p) == AISP_E_RANGE); /* heap below data end */
    struct aisp_stage1_report bad = rep;
    bad.chan_count = 6;
    CHECK(aisp_plan_static(ref_seg, 0x1800000, &p) == AISP_OK);
    CHECK(aisp_plan_after_stage1(&bad, &p) == AISP_E_FORMAT);
    bad = rep;
    bad.args_offset = 0x1c000;
    CHECK(aisp_plan_after_stage1(&bad, &p) == AISP_E_RANGE);
}

static void test_boot_values(void)
{
    uint64_t v[AISP_BOOT_VALUE_COUNT] = {0x8009e8000ull, 0x0, 0x9b4000, 0x8019b8000ull, 0x9b4000, 0x41c000,
                                         AISP_OS_FW_13_5};
    struct aisp_segment s[2];
    enum aisp_os_fw fw;
    CHECK(aisp_boot_values_parse(v, s, &fw) == AISP_OK && fw == AISP_OS_FW_13_5);
    CHECK(s[0].phys == ref_seg[0].phys && s[1].size == ref_seg[1].size && s[1].iova == 0x9b4000);
    uint64_t w[AISP_BOOT_VALUE_COUNT];
    for (unsigned i = 0; i < AISP_BOOT_VALUE_COUNT; i++) {
        memcpy(w, v, sizeof(w));
        w[i] = AISP_ACPI_SENTINEL_BASE | (i + 1); /* unpatched ACPI name */
        CHECK(aisp_boot_values_parse(w, s, &fw) == AISP_E_STATE);
    }
    memcpy(w, v, sizeof(w));
    w[0] = 0x850000000ull; /* inside Windows RAM */
    CHECK(aisp_boot_values_parse(w, s, &fw) == AISP_E_FORMAT);
    memcpy(w, v, sizeof(w));
    w[3] = 0x8009ec000ull; /* overlaps text */
    CHECK(aisp_boot_values_parse(w, s, &fw) == AISP_E_FORMAT);
    memcpy(w, v, sizeof(w));
    w[6] = 99;
    CHECK(aisp_boot_values_parse(w, s, &fw) == AISP_E_REVISION);
    memcpy(w, v, sizeof(w));
    w[2] = 0;
    CHECK(aisp_boot_values_parse(w, s, &fw) == AISP_E_FORMAT);
}

static void test_allocator_and_sharedmalloc(void)
{
    struct aisp_iova_alloc a;
    uint64_t i1, i2, i3, sz;
    uint32_t tag;
    aisp_iova_init(&a, 0x3a28000, AISP_DART_VM_SIZE);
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
    struct aisp_soc_addrs soc;
    aisp_soc_addrs_t8103(&soc);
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
    cfg.preset = aisp_preset_imx248(0);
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
    cfg.setfile_size = AISP_SETFILE_IMX248_SIZE;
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
    cfg.preset = aisp_preset_imx248(3);
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK);
    expect_words(&c[5], (const uint32_t[]){0, 0x801, 0, 168, 8, 960, 720}, 7);
    expect_words(&c[6], (const uint32_t[]){0, 0xb01, 0, 640, 480, 1, 0, 640, 640, 0, 0, 480, 0, 640}, 14);
    cfg.preset = aisp_preset_imx248(5); /* 320 wide: stride rounds up to 320 (5*64) */
    CHECK(aisp_plan_capture(&cfg, c, AISP_PLAN_MAX, &n) == AISP_OK && rd32(c[6].buf, 0x1c) == 320);
    CHECK(aisp_preset_imx248(6) == NULL);
    cfg.preset = aisp_preset_imx248(0);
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
    static uint8_t sf[AISP_SETFILE_IMX248_SIZE + 4];
    uint32_t sz;
    sf[0] = 0x18, sf[1] = 0x20, sf[2] = 0x01, sf[3] = 0x03;
    CHECK(aisp_setfile_check(sf, sizeof(sf), &sz) == AISP_OK && sz == 0x442c);
    CHECK(aisp_setfile_check(sf, AISP_SETFILE_IMX248_SIZE - 1, &sz) == AISP_E_FORMAT);
    sf[3] = 0x04;
    CHECK(aisp_setfile_check(sf, sizeof(sf), &sz) == AISP_E_FORMAT);
    CHECK(AISP_SETFILE_IMX248_SIZE <= AISP_DATA_SURFACE_SIZE);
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
    CHECK(aisp_dart_pte(0x8009e8000ull) == (0x8009e8000ull | (0xfffull << 40) | 0x3));
    CHECK(aisp_dart_l1_entry(0x9d71a8000ull) == 0x9d71a8001ull);
    CHECK(aisp_dart_ttbr(0x9d71a8000ull) == (0x80000000u | 0x9d71a8u));
    CHECK(aisp_dart_l2_index(0x1804000) == 0x601 && aisp_dart_l1_index(0x1804000) == 0);
    CHECK(aisp_dart_l1_index(0x3a28000) == 1 && aisp_dart_l2_index(0x3a28000) == 0x68a);
    CHECK(aisp_dart_iova_ok(0x3a28000, 0x4000));
    CHECK(!aisp_dart_iova_ok(AISP_DART_VM_SIZE - 0x4000, 0x8000));
    CHECK(!aisp_dart_iova_ok(0x1001, 0x4000));

    uint64_t pa;
    CHECK(aisp_dma_translate(0x850000000ull, 0x4000, &pa) && pa == 0x850000000ull);
    CHECK(aisp_dma_translate(0x100000ull, 0x4000, &pa) && pa == 0x8a0100000ull); /* low window */
    CHECK(aisp_dma_translate(0x3fffc000ull, 0x4000, &pa) && pa == 0x8a0100000ull + 0x3fefc000ull);
    CHECK(!aisp_dma_translate(0x3fffc000ull, 0x8000, &pa));   /* crosses window end */
    CHECK(!aisp_dma_translate(0x8a0100000ull, 0x4000, &pa)); /* backing alias */
    CHECK(!aisp_dma_translate(0x22a000000ull, 0x4000, &pa)); /* MMIO */
    CHECK(!aisp_dma_translate(0x9ffffc000ull, 0x8000, &pa)); /* crosses RAM end */
    CHECK(!aisp_dma_translate(0x850001000ull, 0x4000, &pa)); /* unaligned */
    CHECK(aisp_dma_segment_page(0x8009e8000ull, 0x9b4000, ref_seg));
    CHECK(aisp_dma_segment_page(0x8019b8000ull + 0x418000, 0x4000, ref_seg));
    CHECK(!aisp_dma_segment_page(0x8019b8000ull + 0x41c000, 0x4000, ref_seg));
    CHECK(!aisp_dma_segment_page(0x8009e8000ull, 0x4000, NULL));
}

/* Every register the boot/power path touches resolves into exactly one ACPI
 * memory window, so the Windows glue never maps an undeclared address. */
static void test_acpi_windows_cover_registers(void)
{
    const struct aisp_mmio_window w[] = AISP_ACPI_WINDOWS;
    CHECK(sizeof(w) / sizeof(w[0]) == AISP_ACPI_WINDOW_COUNT);
    CHECK(AISP_ACPI_ISP_BASE == AISP_ISP_BASE_T8103);
    const uint32_t regs[] = {
        AISP_REG_PMGR_0, AISP_REG_PMGR_3, AISP_REG_ASC_EDPRCR, AISP_REG_ASC_CONTROL, AISP_REG_ASC_STATUS,
        AISP_REG_ASC_POWER_CYCLE(0), AISP_REG_ASC_POWER_CYCLE(5), AISP_REG_REVISION, AISP_REG_POWER_UNK_0,
        AISP_REG_POWER_UNK_1, AISP_REG_POWER_UNK_2, AISP_REG_IRQ_INTERRUPT, AISP_REG_IRQ_ENABLE,
        AISP_REG_GPIO(0), AISP_REG_GPIO(7), AISP_REG_SENSOR_CLOCK_EN(0), AISP_REG_IRQ_DOORBELL,
        AISP_REG_IRQ_ACK, AISP_REG_DPE_UNK_0, AISP_REG_DPE_UNK_1, 0x8000, 0x920};
    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        uint64_t off;
        int idx = aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, AISP_ISP_BASE_T8103, regs[i], &off);
        if (idx < 0)
            fprintf(stderr, "register 0x%x not covered\n", regs[i]);
        CHECK(idx >= 0);
    }
    const struct aisp_mask_write *t;
    uint32_t nt = aisp_fabric_tunables(&t);
    for (uint32_t i = 0; i < nt; i++)
        CHECK(aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, AISP_ISP_BASE_T8103, t[i].offset, NULL) == 0);
    for (uint32_t i = 0; i < AISP_PS_COUNT; i++) {
        uint64_t pa = AISP_PMGR_BASE_T8103 + AISP_PS_OFFSET(i);
        CHECK(aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, 0, pa, NULL) >= 0);
    }
    /* DART register blocks are windows of their own. */
    const uint64_t darts[3] = {0x22c0e8000ull, 0x22c0f4000ull, 0x22c0fc000ull};
    for (int i = 0; i < 3; i++)
        CHECK(aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, 0, darts[i] + AISP_DART_TTBR_OFF, NULL) >= 0);
    CHECK(aisp_mmio_resolve(w, AISP_ACPI_WINDOW_COUNT, 0, 0x23b700400ull, NULL) < 0); /* parent PS: Mu */
}

/* ------------------------------------------------- fake ISP firmware ---- */
#define FAKE_REGIONS 16
struct fake {
    uint32_t gpio[8], asc_control, asc_status, irq_enable, revision, ps[AISP_PS_COUNT];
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
    if (f->nr >= FAKE_REGIONS || !aisp_dart_iova_ok(iova, size))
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
    if (off == AISP_REG_GPIO(7) && f->asc_control == AISP_ASC_CONTROL_RUN)
        f->gpio7_writes_after_run++;
    if (off == AISP_REG_ASC_CONTROL && v == AISP_ASC_CONTROL_RUN && f->stage == 0) {
        CHECK(f->gpio[7] == 0 && f->irq_enable == 0); /* GPIOs and IRQs cleared before the run */
        f->gpio[0] = 7, f->gpio[1] = 0xef40, f->gpio[2] = 1, f->gpio[3] = 0x2200000, f->gpio[4] = 0;
        f->gpio[7] = AISP_FW_ACK_MAGIC;
        f->stage = 1;
    } else if (off == AISP_REG_GPIO(7) && v == AISP_STAGE2_KICK && f->stage == 1) {
        CHECK(f->gpio[0] == 0x1812f80 && f->gpio[1] == 0); /* GPIO1 = boot-args IOVA >> 32 */
        CHECK(f_ioread(f, f->gpio[0], f->bootargs_seen, AISP_BOOTARGS_SIZE) == 0);
        uint8_t t[7 * AISP_CHAN_DESC_SIZE];
        ref_table(t);
        CHECK(f_iowrite(f, 0x1804000, t, sizeof(t)) == 0);
        f->gpio[0] = 0x1804000;
        f->gpio[1] = 0;
        f->gpio[7] = AISP_FW_ACK_MAGIC;
        f->stage = 2;
    } else if (off == AISP_REG_GPIO(3) && v == AISP_FW_ACK_MAGIC && f->stage == 2) {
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
    } else if (off == AISP_REG_GPIO(0) && v == AISP_SUSPEND_KICK && f->stage == 3) {
        f->suspended = true; /* answered when the SUSPEND command arrives (test drives it) */
        f->gpio[0] = AISP_FW_ACK_MAGIC;
    }
}

static uint32_t f_read32(void *ctx, uint64_t off)
{
    struct fake *f = ctx;
    if (off >= AISP_REG_GPIO(0) && off <= AISP_REG_GPIO(7))
        return f->gpio[(off - AISP_REG_GPIO(0)) / 4];
    if (off == AISP_REG_ASC_STATUS)
        return ++f->status_reads > f->wfi_after ? f->asc_status : (f->asc_status & ~3u);
    if (off == AISP_REG_COPROC_818)
        return f->busy818 ? f->busy818-- : 0;
    if (off == AISP_REG_REVISION)
        return f->revision;
    return 0;
}

static void f_write32(void *ctx, uint64_t off, uint32_t v)
{
    struct fake *f = ctx;
    if (off >= AISP_REG_GPIO(0) && off <= AISP_REG_GPIO(7))
        f->gpio[(off - AISP_REG_GPIO(0)) / 4] = v;
    else if (off == AISP_REG_ASC_CONTROL)
        f->asc_control = v;
    else if (off == AISP_REG_IRQ_ENABLE)
        f->irq_enable = v;
    else if (off == AISP_REG_SENSOR_CLOCK_EN(0))
        f->sensor_clk = v;
    firmware_react(f, off, v);
}

static uint32_t f_pmgr_read32(void *ctx, uint32_t off)
{
    struct fake *f = ctx;
    uint32_t i = (off - 0x4000) / 8;
    uint32_t v = i < AISP_PS_COUNT ? f->ps[i] : 0;
    return v | ((v & 0xf) << 4); /* actual follows target */
}

static void f_pmgr_write32(void *ctx, uint32_t off, uint32_t v)
{
    struct fake *f = ctx;
    uint32_t i = (off - 0x4000) / 8;
    CHECK(off >= 0x4000 && (off - 0x4000) % 8 == 0 && i < AISP_PS_COUNT);
    f->ps[i] = v;
}

static void f_barrier(void *ctx) { (void)ctx; }
static void f_stall(void *ctx, uint32_t us) { ((struct fake *)ctx)->stalls += us; }

static struct aisp_ops ops_for(struct fake *f)
{
    struct aisp_ops o = {f_read32, f_write32, f_pmgr_read32, f_pmgr_write32, f_iowrite, f_ioread,
                         f_map_new, f_barrier, f_stall, f};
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
    f.revision = AISP_REVISION_T8103;
    f.asc_status = 0x2a; /* "normally 0x2a on first boot" */
    f.wfi_after = 5;     /* ASC needs a few polls to reach WFI */
    f.busy818 = 3;
    struct aisp_ops o = ops_for(&f);
    /* caller maps firmware text/data first */
    CHECK(f_map_new(&f, 0x0, 0x9b4000) == 0 && f_map_new(&f, 0x9b4000, 0x41c000) == 0);
    CHECK(aisp_power_on(&o) == AISP_OK);
    for (uint32_t i = 0; i < AISP_PS_COUNT; i++)
        CHECK(f.ps[i] == 0xf);
    struct aisp_boot st;
    CHECK(aisp_boot_firmware(&o, ref_seg, 0x1800000, AISP_PLATFORM_ID_J313, &st) == AISP_OK);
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
    f_write32(&f, AISP_REG_GPIO(0), AISP_SUSPEND_KICK);
    CHECK(aisp_wait_suspended(&o) == AISP_OK && f.suspended);
    aisp_shutdown(&o, &st);
    CHECK(st.phase == AISP_PHASE_OFF && f.asc_control == 0 && f.irq_enable == 0);
    CHECK(f.gpio[1] == AISP_IRQ_OFF_MARK);
    for (uint32_t i = 0; i < AISP_PS_COUNT; i++)
        CHECK(f.ps[i] == 0);
    fake_free(&f);

    /* Each stage that never answers ends in a halted ASC, not a hang. */
    for (int stage = 1; stage <= 3; stage++) {
        struct fake g = {0};
        g.revision = AISP_REVISION_T8103;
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
    h.revision = AISP_REVISION_T8103;
    h.asc_status = 0x28;
    h.stalls = 0;
    CHECK(aisp_boot_firmware(&oh, ref_seg, 0x1800000, 1, &st) == AISP_E_STATE);
    CHECK(h.stalls >= (uint64_t)AISP_POLL_STEPS * AISP_POLL_STEP_US); /* waited the full second */
    CHECK(h.asc_control == 0);
    fake_free(&h);
}

int main(void)
{
    test_messages();
    test_chan_table();
    test_plan_and_bootargs();
    test_boot_values();
    test_allocator_and_sharedmalloc();
    test_buffers_and_frames();
    test_commands();
    test_detection_and_setfile();
    test_stream_machine();
    test_dart_and_dma();
    test_acpi_windows_cover_registers();
    test_boot_handshake();
    printf("apple_isp_test: %d checks OK\n", checks);
    return 0;
}
