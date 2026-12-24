/* SPDX-License-Identifier: MIT */
/* Host tests for bcm_fw.c.  Every input is synthetic; no vendor file is used. */
#include "../bcm_chip.h"
#include "../bcm_fw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                                   \
        }                                                                                 \
    } while (0)

static void test_parse_nvram(void)
{
    bcm_fw_name n;
    CHECK(bcm_fw_parse_name("P-shikoku-X3_M-RASP_V-m__m-6.11.txt", &n) == 0);
    CHECK(n.kind == BCM_FW_KIND_WLAN_NVRAM);
    CHECK(strcmp(n.board, "shikoku") == 0);
    CHECK(strcmp(n.antenna, "X3") == 0);
    CHECK(strcmp(n.module, "RASP") == 0);
    CHECK(strcmp(n.vendor, "m") == 0);
    CHECK(strcmp(n.version, "6.11") == 0);

    CHECK(bcm_fw_parse_name("P-shikoku_M-RASP_V-u__m-3.7.txt", &n) == 0);
    CHECK(n.antenna[0] == '\0');
    CHECK(strcmp(n.vendor, "u") == 0);

    /* rejected shapes */
    CHECK(bcm_fw_parse_name("P-shikoku_M-RASP_V-m__m-6..1.txt", &n) == -1);
    CHECK(bcm_fw_parse_name("P-shikoku_M-RASP_V-m__m-6.1.txt.bak", &n) == -1);
    CHECK(bcm_fw_parse_name("P-Shikoku_M-RASP_V-m__m-6.1.txt", &n) == -1);
    CHECK(bcm_fw_parse_name("P-shikoku-x3_M-RASP_V-m__m-6.1.txt", &n) == -1);
    CHECK(bcm_fw_parse_name("P-shikoku_M-RASP_V-m__m-.txt", &n) == -1);
    CHECK(bcm_fw_parse_name("../P-shikoku_M-RASP_V-m__m-6.1.txt", &n) == -1);
    CHECK(bcm_fw_parse_name("", &n) == -1);
}

static void test_parse_blob(void)
{
    bcm_fw_name n;
    CHECK(bcm_fw_parse_name("shikoku.trx", &n) == 0 && n.kind == BCM_FW_KIND_WLAN_FIRMWARE);
    CHECK(bcm_fw_parse_name("shikoku-ID.clmb", &n) == 0 && n.kind == BCM_FW_KIND_WLAN_CLM);
    CHECK(strcmp(n.antenna, "ID") == 0);
    CHECK(bcm_fw_parse_name("atlantisb-X0.txcb", &n) == 0 && n.kind == BCM_FW_KIND_WLAN_TXCAP);
    CHECK(strcmp(n.board, "atlantisb") == 0);
    CHECK(bcm_fw_parse_name("shikoku.bin", &n) == -1);
    CHECK(bcm_fw_parse_name("shikoku-PlatformConfig.plist", &n) == -1);
    CHECK(bcm_fw_parse_name("shikoku-.trx", &n) == -1);
}

static void test_parse_bt(void)
{
    bcm_fw_name n;
    CHECK(bcm_fw_parse_name("BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin",
                            &n) == 0);
    CHECK(n.kind == BCM_FW_KIND_BT_FIRMWARE);
    CHECK(strcmp(n.chip, "4378") == 0);
    CHECK(strcmp(n.chiprev, "B1") == 0);
    CHECK(strcmp(n.version, "24.1.548.4087") == 0);
    CHECK(strcmp(n.board, "shikoku") == 0);
    CHECK(strcmp(n.vendor, "MUR") == 0);
    CHECK(strcmp(n.date, "20251217") == 0);

    CHECK(bcm_fw_parse_name("BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_USI_K_R_20200902.ptb",
                            &n) == 0);
    CHECK(n.kind == BCM_FW_KIND_BT_PATCH);
    CHECK(strcmp(n.version, "FinalV0") == 0);
    CHECK(strcmp(n.vendor, "USI") == 0);
    CHECK(strcmp(n.date, "20200902") == 0);

    CHECK(bcm_fw_parse_name("BCM4378B1_3ANT_PCAP13_TXBF_PCIE_macOS_Capri_OS_MUR_K_R.ptb", &n) == 0);
    CHECK(strcmp(n.version, "3ANT_PCAP13_TXBF") == 0);
    CHECK(strcmp(n.board, "capri") == 0);
    CHECK(n.date[0] == '\0');

    CHECK(bcm_fw_parse_name("BCM4388B0_1.2_PCIE_macOS_Willamette_Tokara_OS_MUR.bin", &n) == 0);
    CHECK(strcmp(n.board, "tokara") == 0);
    CHECK(bcm_fw_parse_name("BCM4387C2_1.2_PCIE_macOS_ShikokuES2_OS_GEN.bin", &n) == 0);
    CHECK(strcmp(n.board, "shikoku") == 0);
    CHECK(strcmp(n.vendor, "GEN") == 0);
    CHECK(bcm_fw_parse_name("BCM4378B1_1.2_PCIE_Shikoku_AMKOR.bin", &n) == 0);
    CHECK(strcmp(n.vendor, "AMKOR") == 0);

    /* rejected: development firmware, no PCIE token, two vendors, no vendor, bad chip */
    CHECK(bcm_fw_parse_name("BCM4377B3__PCIE_Formosa_MFG_GEN__DEVK_R_.ptb", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378B1_24.1.548.4087_UART_macOS_Shikoku_OS_MUR_20251217.bin",
                            &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378B1_1_PCIE_macOS_Shikoku_OS_MUR_USI.bin", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378B1_1_PCIE_macOS_Shikoku_OS.bin", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM20703-MiniDriver-uart.hex", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378b1_1_PCIE_macOS_Shikoku_OS_MUR.bin", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378B1_1_PCIE_macOS_Shikoku_OS_MUR.hex", &n) == -1);
}

static const char *const wifi_dir[] = {
    "P-capri_M-RASP_V-m__m-6.1.txt",
    "P-shikoku_M-RASP_V-m__m-6.1.txt",
    "P-shikoku-X3_M-RASP_V-m__m-6.1.txt",
    "P-shikoku_M-RASP_V-u__m-6.1.txt",
    "P-shikoku_M-RASP_V-m__m-6.3.txt",
    "shikoku.trx",
    "shikoku-X3.trx",
    "shikoku.clmb",
    "shikoku.txcb",
    "honshu.trx",
    "shikoku-PlatformConfig.plist",
};
#define NWIFI (sizeof(wifi_dir) / sizeof(wifi_dir[0]))

static void test_select_wlan(void)
{
    bcm_wlan_identity id = {"shikoku", "X3", "RASP", "m", "6.1"};
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == 2);
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_FIRMWARE, &id) == 6);
    /* antenna-specific CLM absent -> generic */
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_CLM, &id) == 7);

    id.antenna = "X2"; /* no X2 files: generic ones */
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == 1);
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_FIRMWARE, &id) == 5);

    id.antenna = "";
    id.vendor = "u";
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == 3);

    /* fail closed: no fallback across version, vendor, module or board */
    id.vendor = "m";
    id.version = "6.5";
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == -1);
    id.version = "6.1";
    id.module = "XXXX";
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == -1);
    id.module = "";
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_NVRAM, &id) == -1);
    id.module = "RASP";
    id.board = "kyushu";
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_WLAN_FIRMWARE, &id) == -1);
    CHECK(bcm_fw_select_wlan(wifi_dir, NWIFI, BCM_FW_KIND_BT_FIRMWARE, &id) == -1);
}

static void test_select_bt(void)
{
    static const char *const bt[] = {
        "BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin",
        "BCM4378B1_24.1.548.4088_PCIE_macOS_Shikoku_OS_USI_20251217.bin",
        "BCM4378B1_24.1.548.4085_PCIE_macOS_Santorini_OS_MUR_20251217.bin",
        "BCM4378B1_24.1.99.1_PCIE_macOS_Shikoku_OS_MUR_20240101.bin",
        "BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251218.bin",
        "BCM4387C2_25.1.1.1_PCIE_macOS_Shikoku_OS_MUR_20251217.bin",
        "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_MUR_K_R_20200902.ptb",
        "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_USI_K_R_20200902.ptb",
        "BCM4378B1_1.0_PCIE_macOS_Honshu_OS_GEN.bin",
    };
    static const char *const ambiguous[] = {
        "BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_MUR_K_R_20200902.ptb",
        "BCM4378B1_FinalV1_PCIE_macOS_Shikoku_OS_MUR_K_R_20210101.ptb",
    };
    size_t n = sizeof(bt) / sizeof(bt[0]);
    const bcm_fw_kind B = BCM_FW_KIND_BT_FIRMWARE, P = BCM_FW_KIND_BT_PATCH;
    CHECK(strcmp(bcm_bt_vendor_from_otp("a"), "AMKOR") == 0);
    CHECK(strcmp(bcm_bt_vendor_from_otp("m"), "MUR") == 0);
    CHECK(strcmp(bcm_bt_vendor_from_otp("u"), "USI") == 0);
    CHECK(bcm_bt_vendor_from_otp("x") == NULL);
    CHECK(bcm_bt_vendor_from_otp(NULL) == NULL);
    /* highest version; equal version -> later date */
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B1", "shikoku", "MUR") == 4);
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B1", "shikoku", "USI") == 1);
    CHECK(bcm_fw_select_bt(bt, n, P, "4378", "B1", "shikoku", "MUR") == 6);
    CHECK(bcm_fw_select_bt(bt, n, P, "4378", "B1", "shikoku", "USI") == 7);
    /* vendor-specific absent -> generic GEN file */
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B1", "honshu", "MUR") == 8);
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B3", "shikoku", "MUR") == -1);
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B1", "kyushu", "MUR") == -1);
    CHECK(bcm_fw_select_bt(bt, n, B, "4378", "B1", "shikoku", "") == -1);
    CHECK(bcm_fw_select_bt(bt, n, BCM_FW_KIND_WLAN_NVRAM, "4378", "B1", "shikoku", "MUR") == -1);
    /* two non-dotted versions for one key: fail closed */
    CHECK(bcm_fw_select_bt(ambiguous, 2, P, "4378", "B1", "shikoku", "MUR") == -1);

    CHECK(bcm_fw_version_cmp("24.1.548.4087", "24.1.548.4087") == 0);
    CHECK(bcm_fw_version_cmp("24.1.99.1", "24.1.548.1") < 0);
    CHECK(bcm_fw_version_cmp("6.11", "6.9") > 0);
    CHECK(bcm_fw_version_cmp("6.1", "6.1.0") < 0);
    /* non-numeric tags must terminate (hung before) and order deterministically */
    CHECK(bcm_fw_version_cmp("FinalV0", "FinalV0") == 0);
    CHECK(bcm_fw_version_cmp("FinalV0", "FinalV1") < 0);
    CHECK(bcm_fw_version_cmp("1.2", "1.2a") < 0);
    CHECK(bcm_fw_version_cmp("3ANT_PCAP13_TXBF", "FinalV0") != 0);
}

static void test_otp(void)
{
    /* synthetic OTP: unknown record, then SYS_VENDOR, then terminator */
    static const uint8_t good[] = {
        0x80, 0x02, 0xaa, 0xbb,
        0x15, 0x1e, 0x08, 0x00, 0x00, 0x00, 's', '=', '1', 0x00,
        ' ', 'M', '=', 'R', 'A', 'S', 'P', ' ', 'V', '=', 'm', ' ', 'm', '=', '6', '.',
        '1', '1', ' ', 'x', '=', 0x00,
        0x00, 0x00,
    };
    static const uint8_t no_version[] = {
        0x15, 0x0e, 0x08, 0x00, 0x00, 0x00, 0x00, 'M', '=', 'R', 'A', 'S', 'P', ' ', 'V', '=',
    };
    static const uint8_t bad_header[] = {
        0x15, 0x08, 0x09, 0x00, 0x00, 0x00, 0x00, 'M', '=', 0x00,
    };
    static const uint8_t truncated[] = {0x15, 0x40, 0x08, 0x00};
    static const uint8_t long_param[] = {
        0x15, 0x1b, 0x08, 0x00, 0x00, 0x00, 0x00,
        'M', '=', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F',
        ' ', 'V', '=', 0x00,
    };
    bcm_otp_ids ids;
    CHECK(bcm_otp_parse(good, sizeof(good), &ids) == 0);
    CHECK(strcmp(ids.module, "RASP") == 0);
    CHECK(strcmp(ids.vendor, "m") == 0);
    CHECK(strcmp(ids.version, "6.11") == 0);
    CHECK(bcm_otp_parse(no_version, sizeof(no_version), &ids) == -1);
    CHECK(bcm_otp_parse(bad_header, sizeof(bad_header), &ids) == -1);
    CHECK(bcm_otp_parse(truncated, sizeof(truncated), &ids) == -1);
    CHECK(bcm_otp_parse(long_param, sizeof(long_param), &ids) == -1);
    CHECK(bcm_otp_parse(NULL, 0, &ids) == -1);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* Builds and checks an image against an expected entry list (NUL separated). */
static void expect_image(const char *text, const char *entries, size_t entries_len)
{
    uint8_t out[512];
    size_t len = 0, padded, words;
    bcm_nvram_status st = bcm_nvram_build_image(text, strlen(text), out, sizeof(out), &len);
    CHECK(st == BCM_NVRAM_OK);
    if (st != BCM_NVRAM_OK)
        return;
    padded = (entries_len + 1u + 3u) & ~(size_t)3u;
    CHECK(len == padded + 4u);
    CHECK(memcmp(out, entries, entries_len) == 0);
    for (size_t i = entries_len; i < padded; i++)
        CHECK(out[i] == 0);
    words = padded / 4u;
    CHECK(le32(out + padded) == (((~(uint32_t)words) << 16) | (uint32_t)words));
}

static void test_nvram(void)
{
    static const char e1[] = "a=1\0boardrev=0x16\0name=has space\0";
    static const char e2[] = "x=1\0boardrev=0xff\0";
    static const char e3[] = "k=v\0tail=last\0boardrev=0xff\0";
    uint8_t out[64];
    size_t len = 99;

    expect_image("a=1\r\n# comment=ignored\n\n  boardrev=0x16\nname=has space\n", e1,
                 sizeof(e1) - 1);
    /* RAW1 ignored, malformed key line skipped, default boardrev appended */
    expect_image("RAW1=deadbeef\nbad key=1\nx=1\n", e2, sizeof(e2) - 1);
    /* Real macOS shikoku NVRAM has "slice/1/olpc_thresh2g =32": whitespace between key
     * and '=' is stripped (asahi-installer process_nvram), not a dropped line. */
    {
        static const char e4[] = "slice/1/olpc_thresh2g=32\0a= v\0boardrev=0xff\0";
        expect_image("slice/1/olpc_thresh2g =32\na\t = v\n", e4, sizeof(e4) - 1);
    }
    /* a space inside a key (not before '=') is still a malformed line */
    expect_image("bad key=1\nx=1\n", e2, sizeof(e2) - 1);
    /* inline comment ends a value; last value without newline is kept */
    expect_image("k=v#trailing\ntail=last", e3, sizeof(e3) - 1);

    CHECK(bcm_nvram_build_image("devpath0=pcie/1/4/\n0:x=1\n", 25, out, sizeof(out), &len) ==
          BCM_NVRAM_MULTI_DEVICE);
    CHECK(bcm_nvram_build_image("pcie/1/4/x=1\n", 13, out, sizeof(out), &len) ==
          BCM_NVRAM_MULTI_DEVICE);
    CHECK(bcm_nvram_build_image("# only comments\n\n", 17, out, sizeof(out), &len) ==
          BCM_NVRAM_EMPTY);
    CHECK(len == 0);
    CHECK(bcm_nvram_build_image("a=0123456789012345678901234567890123456789\n", 43, out, 16,
                                &len) == BCM_NVRAM_TOO_LARGE);
    CHECK(bcm_nvram_build_image(NULL, 0, out, sizeof(out), &len) == BCM_NVRAM_BAD_ARG);
    CHECK(bcm_nvram_image_bound(10) >= 10 + sizeof("boardrev=0xff") + 8);

    /* platform MAC (brcmf_fw_nvram_strip with strip_mac + brcmf_fw_add_macaddr): every
     * "macaddr*" line of the file is dropped and "macaddr=%pM" is appended after the
     * default boardrev; EXP2513 V6 showed the 4378 firmware stops at ~83 ms without it */
    {
        static const uint8_t mac[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x6a};
        static const char e5[] = "a=1\0boardrev=0xff\0macaddr=10:20:30:40:50:6a\0";
        static const char t5[] = "a=1\nmacaddr=00:00:00:00:00:01\nmacaddr2=x\n";
        uint8_t o5[128];
        size_t l5 = 0, p5 = (sizeof(e5) - 1u + 1u + 3u) & ~(size_t)3u;
        CHECK(bcm_nvram_build_image_mac(t5, sizeof(t5) - 1u, mac, o5, sizeof(o5), &l5) ==
              BCM_NVRAM_OK);
        CHECK(l5 == p5 + 4u);
        CHECK(memcmp(o5, e5, sizeof(e5) - 1u) == 0);
        CHECK(le32(o5 + p5) == (((~(uint32_t)(p5 / 4u)) << 16) | (uint32_t)(p5 / 4u)));
        /* without a MAC the file's macaddr line is kept, as before */
        CHECK(bcm_nvram_build_image_mac(t5, sizeof(t5) - 1u, NULL, o5, sizeof(o5), &l5) ==
              BCM_NVRAM_OK);
        CHECK(memcmp(o5, "a=1\0macaddr=00:00:00:00:00:01\0", 30) == 0);
        /* the bound covers the appended entry */
        CHECK(bcm_nvram_image_bound(4) >= 4 + sizeof("boardrev=0xff") + sizeof("macaddr=00:00:00:00:00:00") + 8);
        {
            char text[300];
            uint8_t big[400];
            memset(text, 'v', sizeof(text));
            text[0] = 'k';
            text[1] = '=';
            CHECK(bcm_nvram_image_bound(sizeof(text)) <= sizeof(big));
            CHECK(bcm_nvram_build_image_mac(text, sizeof(text), mac, big,
                                            bcm_nvram_image_bound(sizeof(text)), &l5) == BCM_NVRAM_OK);
        }
    }
    /* the bound is sufficient for an adversarial input of one long unterminated value */
    {
        char text[300];
        uint8_t big[400];
        memset(text, 'v', sizeof(text));
        text[0] = 'k';
        text[1] = '=';
        CHECK(bcm_nvram_image_bound(sizeof(text)) <= sizeof(big));
        CHECK(bcm_nvram_build_image(text, sizeof(text), big, bcm_nvram_image_bound(sizeof(text)),
                                    &len) == BCM_NVRAM_OK);
    }
}

static void test_chipid(void)
{
    const bcm_chip_desc *d = bcm_chip_by_wlan_device(0x4425u);
    bcm_chipid c = bcm_chipid_decode(0x15134378u);
    CHECK(c.id == 0x4378u);
    CHECK(c.rev == 3u);
    CHECK(c.package == 1u);
    CHECK(c.core_count == 5u);
    CHECK(c.soc_type == 1u);
    CHECK(d != NULL);
    if (!d)
        return;
    CHECK(d->chip_id == 0x4378u);
    CHECK(bcm_chipid_check(d, 0x15134378u) == 0);
    CHECK(bcm_chipid_check(d, 0x15134387u) == -1);
    CHECK(bcm_chipid_check(d, 0xffffffffu) == -1);
    CHECK(bcm_chipid_check(d, 0u) == -1);
    CHECK(bcm_chipid_check(NULL, 0x15134378u) == -1);
}

static void test_chip_table(void)
{
    size_t n = 0, i, j;
    const bcm_chip_desc *t = bcm_chip_table(&n);
    const bcm_chip_desc *d;

    CHECK(BCM_CHIP_TABLE_VERSION == 1);
    CHECK(t != NULL && n >= 3u);
    for (i = 0; i < n; i++) {
        CHECK(t[i].enum_base == 0x18000000u);
        CHECK(t[i].wlan_pci_device != 0u && t[i].bt_pci_device != 0u);
        CHECK(t[i].n_steppings >= 1u && t[i].n_steppings <= BCM_CHIP_MAX_STEPPINGS);
        CHECK(bcm_chip_by_id(t[i].chip_id) == &t[i]);
        CHECK(bcm_chip_by_wlan_device(t[i].wlan_pci_device) == &t[i]);
        CHECK(bcm_chip_by_bt_device(t[i].bt_pci_device) == &t[i]);
        for (j = i + 1u; j < n; j++) {
            CHECK(t[i].chip_id != t[j].chip_id);
            CHECK(t[i].wlan_pci_device != t[j].wlan_pci_device);
            CHECK(t[i].bt_pci_device != t[j].bt_pci_device);
        }
    }
    CHECK(bcm_chip_by_wlan_device(0x1234u) == NULL);
    CHECK(bcm_chip_by_id(0x4377u) == NULL); /* Intel-Mac (T2) chip: not in scope */

    /* BCM4378: brcmfmac masks 0x0000000F -> B1, 0xFFFFFFE0 -> B3, rev 4 none */
    d = bcm_chip_by_id(0x4378u);
    CHECK(d && d->bt_pci_device == 0x5f69u && d->tcm_rambase == 0x352000u);
    CHECK(d && d->wlan_otp.core == BCM_CORE_GCI && d->wlan_otp.base == 0x1120u &&
          d->wlan_otp.words == 0x170u);
    CHECK(d && d->bt.otp_offset == 0x4120u && d->bt.bar0_window1 == 0x18002000u &&
          d->bt.bar0_window2 == 0x1810a000u && d->bt.bar0_core2_window2 == 0x18107000u &&
          d->bt.bar2_offset == 0u);
    CHECK(strcmp(bcm_chip_stepping(d, 0), "B1") == 0);
    CHECK(strcmp(bcm_chip_stepping(d, 3), "B1") == 0);
    CHECK(bcm_chip_stepping(d, 4) == NULL);
    CHECK(strcmp(bcm_chip_stepping(d, 5), "B3") == 0);
    CHECK(strcmp(bcm_chip_stepping(d, 31), "B3") == 0);
    CHECK(bcm_chip_stepping(d, 32) == NULL);
    CHECK(bcm_chip_stepping(NULL, 3) == NULL);

    d = bcm_chip_by_id(0x4387u);
    CHECK(d && d->wlan_pci_device == 0x4433u && d->bt_pci_device == 0x5f71u);
    CHECK(d && strcmp(bcm_chip_stepping(d, 7), "C2") == 0);
    CHECK(d && d->wlan_otp.base == 0x113cu && d->bt.otp_offset == 0x413cu);

    d = bcm_chip_by_id(0x4388u);
    CHECK(d && d->wlan_pci_device == 0x4434u && d->bt_pci_device == 0x5f72u);
    CHECK(d && strcmp(bcm_chip_stepping(d, 3), "B0") == 0);
    CHECK(d && strcmp(bcm_chip_stepping(d, 4), "C0") == 0);
    CHECK(d && d->tcm_rambase == 0x200000u && d->bt.bar2_offset == 0x200000u);
}


static void test_redact_mac(void)
{
    static const uint8_t mac[6] = {0x10, 0x20, 0x30, 0x40, 0x5a, 0x6b};
    uint8_t b[96];
    size_t n;
    memset(b, 'z', sizeof(b));
    memcpy(b + 3, mac, 6);                          /* binary, network order */
    memcpy(b + 20, "macaddr=10:20:30:40:5a:6b", 25); /* lower-case text */
    memcpy(b + 50, "10:20:30:40:5A:6B", 17);         /* upper-case text */
    memcpy(b + 90, mac, 6);                         /* at the very end */
    n = bcm_redact_mac(b, sizeof(b), mac);
    CHECK(n == 4);
    for (size_t i = 0; i < 6; i++)
        CHECK(b[3 + i] == 0 && b[90 + i] == 0);
    CHECK(memcmp(b + 20, "macaddr=xx:xx:xx:xx:xx:xx", 25) == 0);
    CHECK(memcmp(b + 50, "xx:xx:xx:xx:xx:xx", 17) == 0);
    CHECK(b[2] == 'z' && b[9] == 'z' && b[49] == 'z' && b[67] == 'z');
    /* other addresses and short buffers untouched */
    memcpy(b, "11:22:33:44:55:66", 17);
    CHECK(bcm_redact_mac(b, 17, mac) == 0 && b[0] == '1');
    CHECK(bcm_redact_mac(b, 5, mac) == 0);
    CHECK(bcm_redact_mac(NULL, 10, mac) == 0 && bcm_redact_mac(b, 10, NULL) == 0);
}

/* D17 (package after 0.1.70.0): the platform MAC from ACPI _DSD, as IOCTL_ACPI_EVAL_METHOD
 * returns it (acpiioct.h V1: output {u32 'BoeA', u32 Length, u32 Count, arguments}; an
 * argument {u16 Type, u16 DataLength, data padded to >= 4}; a package's data = its nested
 * arguments).  Mu MUCPCWIFI002 publishes Package { ToUUID(daffd814-...), Package { Package {
 * "local-mac-address", Package { six integers } } } } only for a valid address.  The address
 * here is a fake locally administered one. */
static size_t arg_put(uint8_t *p, uint16_t type, const void *data, uint16_t len)
{
    p[0] = (uint8_t)type; p[1] = (uint8_t)(type >> 8);
    p[2] = (uint8_t)len; p[3] = (uint8_t)(len >> 8);
    memset(p + 4, 0, len < 4u ? 4u : len);
    if (data && len)
        memcpy(p + 4, data, len);
    return 4u + (len < 4u ? 4u : len);
}

static size_t arg_int(uint8_t *p, uint32_t v)
{
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    return arg_put(p, 0, b, 4);
}

/* builds a _DSD output buffer; mode: 0 six integers, 1 a 6-byte buffer, 2 five integers,
 * 3 an integer > 0xFF, 4 wrong UUID, 5 another key, 6 an unrelated pair first, then ours */
static size_t dsd_out(uint8_t *o, const uint8_t mac[6], int mode)
{
    static const uint8_t uuid[16] = {0x14, 0xd8, 0xff, 0xda, 0xba, 0x6e, 0x8c, 0x4d,
                                     0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01};
    uint8_t val[128], kv[192], props[256], other[16];
    size_t n, kn, pn, off = 12, i;
    uint32_t count = 2;
    const char *key = mode == 5 ? "local-bd-address" : "local-mac-address";
    n = 0;
    if (mode == 1) {
        n = 0;
    } else {
        for (i = 0; i < (mode == 2 ? 5u : 6u); i++)
            n += arg_int(val + n, (mode == 3 && i == 2) ? 0x1A5u : mac[i]);
    }
    kn = arg_put(kv, 1, key, (uint16_t)(strlen(key) + 1));
    if (mode == 1)
        kn += arg_put(kv + kn, 2, mac, 6);
    else
        kn += arg_put(kv + kn, 3, val, (uint16_t)n);
    pn = arg_put(props, 3, kv, (uint16_t)kn);              /* Package { "key", value } */
    if (mode == 6) {
        memset(other, 0x11, sizeof other);
        off += arg_put(o + off, 2, other, 16);
        off += arg_put(o + off, 3, NULL, 0);
        count = 4;
    }
    memcpy(other, uuid, 16);
    if (mode == 4)
        other[0] ^= 0xffu;
    off += arg_put(o + off, 2, other, 16);
    off += arg_put(o + off, 3, props, (uint16_t)pn);
    o[0] = 'A'; o[1] = 'e'; o[2] = 'o'; o[3] = 'B';          /* 'BoeA' little-endian */
    o[4] = (uint8_t)off; o[5] = (uint8_t)(off >> 8); o[6] = 0; o[7] = 0;
    o[8] = (uint8_t)count; o[9] = 0; o[10] = 0; o[11] = 0;
    return off;
}

static void test_acpi_dsd_mac(void)
{
    static const uint8_t fake[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    static const uint8_t placeholder[6] = {0xA5, 0x5A, 0xC3, 0x3C, 0x96, 0x69};   /* Mu's multicast slot */
    static const uint8_t zero[6] = {0, 0, 0, 0, 0, 0};
    uint8_t o[1024], mac[6];
    size_t n;
    CHECK(bcm_mac_valid(fake) == 1 && bcm_mac_valid(placeholder) == 0 && bcm_mac_valid(zero) == 0);
    n = dsd_out(o, fake, 0);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_OK && memcmp(mac, fake, 6) == 0);
    n = dsd_out(o, fake, 1);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_OK && memcmp(mac, fake, 6) == 0);     /* Buffer form */
    n = dsd_out(o, fake, 6);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_OK && memcmp(mac, fake, 6) == 0);     /* second pair */
    n = dsd_out(o, placeholder, 0);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_INVALID && bcm_mac_valid(mac) == 0);  /* never an address */
    n = dsd_out(o, zero, 0);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_INVALID);
    n = dsd_out(o, fake, 2);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_INVALID);                            /* five bytes */
    n = dsd_out(o, fake, 3);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_INVALID);                            /* 0x1A5 */
    n = dsd_out(o, fake, 4);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_NO_UUID);
    n = dsd_out(o, fake, 5);
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_NO_PROPERTY);
    /* malformed: every truncation and a length that overruns its container */
    n = dsd_out(o, fake, 0);
    {
        size_t cut;
        for (cut = 0; cut < n; cut++)
            CHECK(bcm_acpi_dsd_mac(o, cut, mac) != BCM_ACPI_MAC_OK);
    }
    o[0] = 'X';
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_MALFORMED);                          /* signature */
    n = dsd_out(o, fake, 0);
    o[12 + 2] = 0xff; o[12 + 3] = 0xff;                                                    /* UUID length 65535 */
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_MALFORMED);
    n = dsd_out(o, fake, 0);
    o[4] = (uint8_t)(n + 8);                                                               /* Length > buffer */
    CHECK(bcm_acpi_dsd_mac(o, n, mac) == BCM_ACPI_MAC_MALFORMED);
    CHECK(bcm_acpi_dsd_mac(NULL, 64, mac) == BCM_ACPI_MAC_MALFORMED);
    /* source order: ACPI (1) -> the Parameters override (2) -> none (0, the download refuses);
     * an evaluation that failed (old Mu without Device (WLAN): no ACPI companion) is "absent" */
    CHECK(bcm_mac_source(BCM_ACPI_MAC_OK, 1) == 1 && bcm_mac_source(BCM_ACPI_MAC_OK, 0) == 1);
    CHECK(bcm_mac_source(BCM_ACPI_MAC_EVAL_FAILED, 1) == 2 && bcm_mac_source(BCM_ACPI_MAC_EVAL_FAILED, 0) == 0);
    CHECK(bcm_mac_source(BCM_ACPI_MAC_INVALID, 1) == 2 && bcm_mac_source(BCM_ACPI_MAC_NO_UUID, 0) == 0);
    CHECK(bcm_mac_source(BCM_ACPI_MAC_MALFORMED, 1) == 2);
    memset(mac, 0, 6);
}

/* The calibration from the platform: \_SB.PCI1.RP00.WLAN.WCAL returns one Buffer.  Same V1
 * output layout; synthetic bytes. */
static void test_acpi_buffer(void)
{
    static uint8_t o[8300], src[8200];
    const uint8_t *d = o;
    size_t n, dn = 7, cut, i;
    static const uint16_t sizes[] = {1, 4, 2112, 8192};
    for (i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)(i * 37u + 11u);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        n = 12u + arg_put(o + 12, 2, src, sizes[i]);
        o[0] = 'A'; o[1] = 'e'; o[2] = 'o'; o[3] = 'B';
        o[4] = (uint8_t)n; o[5] = (uint8_t)(n >> 8); o[6] = 0; o[7] = 0;
        o[8] = 1; o[9] = 0; o[10] = 0; o[11] = 0;
        CHECK(bcm_acpi_buffer(o, n, 8192, &d, &dn) == 0 && dn == sizes[i] && memcmp(d, src, dn) == 0);
        CHECK(bcm_acpi_buffer(o, n, sizes[i] - 1u, &d, &dn) != 0 && d == NULL && dn == 0);   /* over the caller's bound */
        for (cut = 0; cut < n; cut += (cut < 32u ? 1u : 97u))
            CHECK(bcm_acpi_buffer(o, cut, 8192, &d, &dn) != 0 && d == NULL && dn == 0);
        o[12] = 0;                                                     /* an integer, not a buffer */
        CHECK(bcm_acpi_buffer(o, n, 8192, &d, &dn) != 0);
        o[12] = 2; o[8] = 2;                                           /* two arguments */
        CHECK(bcm_acpi_buffer(o, n, 8192, &d, &dn) != 0);
        o[8] = 1; o[0] = 'B';
        CHECK(bcm_acpi_buffer(o, n, 8192, &d, &dn) != 0);
    }
    n = 12u + arg_put(o + 12, 2, NULL, 0);                             /* an empty buffer is "absent" */
    o[0] = 'A'; o[4] = (uint8_t)n; o[5] = 0;
    CHECK(bcm_acpi_buffer(o, n, 8192, &d, &dn) != 0);
    CHECK(bcm_acpi_buffer(NULL, 64, 8192, &d, &dn) != 0);
}

int main(void)
{
    test_acpi_buffer();
    test_acpi_dsd_mac();
    test_chipid();
    test_chip_table();
    test_parse_nvram();
    test_parse_blob();
    test_parse_bt();
    test_select_wlan();
    test_select_bt();
    test_otp();
    test_nvram();
    test_redact_mac();
    if (failures) {
        fprintf(stderr, "bcm_fw: %d failure(s)\n", failures);
        return 1;
    }
    puts("bcm_fw: all tests passed");
    return 0;
}
