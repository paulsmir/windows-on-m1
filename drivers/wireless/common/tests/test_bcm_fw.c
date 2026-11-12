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
    CHECK(bcm_fw_parse_name("BCM4378B1_24.1.548.4087_UART_macOS_Shikoku_OS_MUR_20251217.bin",
                            &n) == -1);
    CHECK(bcm_fw_parse_name("BCM20703-MiniDriver-uart.hex", &n) == -1);
    CHECK(bcm_fw_parse_name("BCM4378B1_24.1_PCIE_macOS_Shikoku_OS_MUR_2025121.bin", &n) == -1);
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
    };
    size_t n = sizeof(bt) / sizeof(bt[0]);
    CHECK(strcmp(bcm_bt_vendor_from_otp("m"), "MUR") == 0);
    CHECK(strcmp(bcm_bt_vendor_from_otp("u"), "USI") == 0);
    CHECK(bcm_bt_vendor_from_otp("x") == NULL);
    CHECK(bcm_bt_vendor_from_otp(NULL) == NULL);
    /* highest version; equal version -> later date */
    CHECK(bcm_fw_select_bt(bt, n, "4378", "B1", "shikoku", "MUR") == 4);
    CHECK(bcm_fw_select_bt(bt, n, "4378", "B1", "shikoku", "USI") == 1);
    CHECK(bcm_fw_select_bt(bt, n, "4378", "B3", "shikoku", "MUR") == -1);
    CHECK(bcm_fw_select_bt(bt, n, "4378", "B1", "honshu", "MUR") == -1);
    CHECK(bcm_fw_select_bt(bt, n, "4378", "B1", "shikoku", "") == -1);

    CHECK(bcm_fw_version_cmp("24.1.548.4087", "24.1.548.4087") == 0);
    CHECK(bcm_fw_version_cmp("24.1.99.1", "24.1.548.1") < 0);
    CHECK(bcm_fw_version_cmp("6.11", "6.9") > 0);
    CHECK(bcm_fw_version_cmp("6.1", "6.1.0") < 0);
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
    bcm_chipid c = bcm_chipid_decode(0x15134378u);
    CHECK(c.id == 0x4378u);
    CHECK(c.rev == 3u);
    CHECK(c.package == 1u);
    CHECK(c.core_count == 5u);
    CHECK(c.soc_type == 1u);
    CHECK(bcm_chipid_check_4378(0x15134378u) == 0);
    CHECK(bcm_chipid_check_4378(0x15134387u) == -1);
    CHECK(bcm_chipid_check_4378(0xffffffffu) == -1);
    CHECK(bcm_chipid_check_4378(0u) == -1);
}

int main(void)
{
    test_chipid();
    test_parse_nvram();
    test_parse_blob();
    test_parse_bt();
    test_select_wlan();
    test_select_bt();
    test_nvram();
    if (failures) {
        fprintf(stderr, "bcm_fw: %d failure(s)\n", failures);
        return 1;
    }
    puts("bcm_fw: all tests passed");
    return 0;
}
