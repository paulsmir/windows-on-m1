/* SPDX-License-Identifier: MIT */
/*
 * W4 frame conversion between WiFiCx frames and the firmware's 802.3 data path,
 * OS-independent and host-tested.
 *
 * Firmware side (brcmfmac msgbuf.c): TX_POST carries the 14-byte Ethernet header inline
 * and the payload by address; RX_CMPLT delivers an Ethernet frame (flag 802_3).
 * Windows side: native 802.11 data frames with LLC/SNAP (W4_DATAPATH.md 1: inferred from
 * the native-802.11 media type, not stated in the WiFiCx pages; the 7 counters confirm it).
 *
 * Conversion rules are IEEE 802.11 / 802.1H as implemented by Linux
 * ieee80211_data_to_8023 / ieee80211_data_from_8023 (behaviour, not code): RFC 1042 SNAP
 * (OUI 00:00:00) and bridge-tunnel SNAP (OUI 00:00:F8) are stripped into an Ethernet II
 * type, except RFC 1042 carrying IPX (0x8137) or AARP (0x80F3), which stays an 802.3
 * length frame with the LLC kept; a frame without SNAP becomes an 802.3 length frame.
 * Station only: TX frames are ToDS (addr1 BSSID, addr2 SA, addr3 DA); RX frames are built
 * FromDS (addr1 DA, addr2 BSSID, addr3 SA).
 *
 * TX needs no copy: the payload stays in the NetAdapter fragment at payload_off.
 */
#ifndef BCM_FRAME_H
#define BCM_FRAME_H

#include "bcm_types.h"

#define BCM_ETHERTYPE_IPX   0x8137u
#define BCM_ETHERTYPE_AARP  0x80f3u
#define BCM_ETHERTYPE_EAPOL 0x888eu
#define BCM_FRAME_TX_MAX_PAYLOAD (2048u - 14u)  /* BRCMF_MSGBUF_MAX_PKT_SIZE - ETH_HLEN */

typedef struct bcm_tx_frame {
    uint8_t eth[14];            /* DA, SA, type (or 802.3 length) for TX_POST txhdr */
    uint32_t payload_off;       /* payload start inside the 802.11 frame */
    uint32_t payload_len;
    uint8_t prio;               /* QoS TID & 7, 0 for non-QoS data */
    uint8_t snap;               /* 1 SNAP stripped, 0 802.3 length frame */
    uint16_t ethertype;         /* when snap */
} bcm_tx_frame;

#define BCM_FRAME_ESHORT     (-1)
#define BCM_FRAME_ENOTDATA   (-2)  /* not a data frame, or a null (no-data) subtype */
#define BCM_FRAME_EDS        (-3)  /* not ToDS-only (station TX) */
#define BCM_FRAME_EPROTECTED (-4)  /* already encrypted: the firmware encrypts */
#define BCM_FRAME_ETOOBIG    (-5)

/* 802.11 data frame from Windows -> firmware TX_POST fields; 0 or a BCM_FRAME_E* code */
int bcm_frame_tx_from_80211(const uint8_t *f, size_t len, bcm_tx_frame *out);

/* Ethernet II / 802.3 frame from Windows (fallback switch WlanTxFormat) -> TX_POST fields:
 * the 14-byte header as is, payload after it, priority 0.  0 or a BCM_FRAME_E* code. */
int bcm_frame_tx_from_eth(const uint8_t *f, size_t len, bcm_tx_frame *out);

/* 802.11 data header (+ SNAP) for one received Ethernet frame: 32 bytes for an Ethernet II
 * type, 24 for an 802.3 length frame; 0 if it does not fit in cap. */
size_t bcm_frame_rx_80211_hdr(const uint8_t eth[14], const uint8_t bssid[6], uint8_t *out, size_t cap);

/* In place: the Ethernet frame at buf[eth_off .. eth_off + frame_len) becomes an 802.11
 * frame that ends at the same byte, using the headroom before eth_off.  0 with *new_off /
 * *new_len, -1 when the headroom or the frame is too short. */
int bcm_frame_rx_rewrite(uint8_t *buf, size_t buflen, size_t eth_off, size_t frame_len,
                         const uint8_t bssid[6], size_t *new_off, size_t *new_len);
#define BCM_FRAME_RX_HEADROOM 18u   /* 32 - 14: the most bcm_frame_rx_rewrite needs */

/* W4 7 counters: what Windows hands the TX queue (from the first bytes only). */
enum bcm_frame_class { BCM_FC_UNKNOWN = 0, BCM_FC_80211_DATA, BCM_FC_80211_QOS, BCM_FC_ETHERNET };
int bcm_frame_classify(const uint8_t *f, size_t len);
/* 1 when an 802.11 data frame (from classify) carries LLC/SNAP at its header end */
int bcm_frame_has_snap(const uint8_t *f, size_t len);

#endif
