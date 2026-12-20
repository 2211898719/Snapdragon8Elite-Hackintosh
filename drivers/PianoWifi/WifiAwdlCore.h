/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room Apple80211 AWDL IOCTL dispatcher, MAC derivation, country-aware
 * social channel policy, infra-only peer traffic gating, Action Frame RX/TX &
 * D2D->AWDL Service TLV codec, IPv6 neighbour presence tracker, and synchronous
 * sleep-quiesce logic for macOS 27.3 awdl0 on WCN7860.
 *
 * Freestanding C/C++ types only (zero STL, zero heap allocation, no <string.h>)
 * so both XNU kernel kexts and host ASan/UBSan tests compile identically.
 *
 * Prior art: Snapdragon-Hackintosh tools/stage1-kc/native-wifi/WifiAwdlCore.h
 * (UniXNU-sheng, BSD-2-Clause-Patent). */
#ifndef PIANO_WIFI_AWDL_CORE_H
#define PIANO_WIFI_AWDL_CORE_H

#include <stddef.h>
#include <stdint.h>
#include "PianoWifiNet.h"
#include "WifiAwdlIoucRing.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__)
#define PIANO_AWDL_DC __attribute__((section("__DATA_CONST,__const")))
#else
#define PIANO_AWDL_DC
#endif

#if defined(__clang__)
#define PIANO_AWDL_NOINLINE __attribute__((noinline, minsize))
#elif defined(__GNUC__)
#define PIANO_AWDL_NOINLINE __attribute__((noinline))
#else
#define PIANO_AWDL_NOINLINE
#endif

/* Freestanding memory/string primitives avoiding libc/kernel header drift. */
static inline void piano_awdl_memcpy(void *dst, const void *src, size_t n) {
  if (n > 0u) __builtin_memcpy(dst, src, n);
}

static inline void piano_awdl_memset(void *dst, int c, size_t n) {
  if (n > 0u) __builtin_memset(dst, c, n);
}

static inline int piano_awdl_memcmp(const void *a, const void *b, size_t n) {
  const uint8_t *p = (const uint8_t *)a;
  const uint8_t *q = (const uint8_t *)b;
  for (size_t i = 0u; i < n; ++i) {
    if (p[i] != q[i]) return (p[i] < q[i]) ? -1 : 1;
  }
  return 0;
}

static inline void piano_awdl_memmove(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  if (d == s || n == 0u) return;
  if (d < s) {
    for (size_t i = 0u; i < n; ++i) d[i] = s[i];
  } else {
    for (size_t i = n; i > 0u; --i) d[i - 1u] = s[i - 1u];
  }
}

static inline size_t piano_awdl_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n] != '\0') ++n;
  return n;
}

static inline int piano_awdl_strcmp(const char *a, const char *b) {
  size_t i = 0u;
  for (;;) {
    const uint8_t ca = (uint8_t)a[i];
    const uint8_t cb = (uint8_t)b[i];
    if (ca != cb || ca == 0u) return (ca < cb) ? -1 : (ca > cb ? 1 : 0);
    ++i;
  }
}

/* Apple80211 channel/PHY bit definitions used by awdl0 (compatible with WifiApple80211.h). */
#define PIANO_APPLE80211_MODE_AUTO  0x01u
#define PIANO_APPLE80211_MODE_11A   0x02u
#define PIANO_APPLE80211_MODE_11B   0x04u
#define PIANO_APPLE80211_MODE_11G   0x08u
#define PIANO_APPLE80211_MODE_11N   0x10u
#define PIANO_APPLE80211_MODE_11AC  0x80u
#define PIANO_APPLE80211_MODE_11AX  0x100u
#define PIANO_APPLE80211_SUPPORTED_MODES (PIANO_APPLE80211_MODE_AUTO | PIANO_APPLE80211_MODE_11A | \
    PIANO_APPLE80211_MODE_11B | PIANO_APPLE80211_MODE_11G | PIANO_APPLE80211_MODE_11N | \
    PIANO_APPLE80211_MODE_11AC | PIANO_APPLE80211_MODE_11AX)
#define PIANO_APPLE80211_C_FLAG_20MHZ  0x0002u
#define PIANO_APPLE80211_C_FLAG_2GHZ   0x0008u
#define PIANO_APPLE80211_C_FLAG_5GHZ   0x0010u
#define PIANO_APPLE80211_C_FLAG_ACTIVE 0x0080u
#define PIANO_APPLE80211_C_FLAG_6GHZ   0x2000u

struct piano_awdl_channel {
  uint32_t version;
  uint32_t channel;
  uint32_t flags;
};

static inline uint32_t piano_awdl_channel_number(uint32_t mhz) {
  if (mhz >= 5955u && mhz <= 7115u) return (mhz - 5950u) / 5u;
  if (mhz == 5935u) return 2u;
  if (mhz >= 4900u) return (mhz - 5000u) / 5u;
  if (mhz == 2484u) return 14u;
  if (mhz >= 2412u && mhz <= 2472u) return (mhz - 2407u) / 5u;
  return 0u;
}

static inline uint32_t piano_awdl_channel_flags(uint32_t mhz) {
  const uint32_t band = mhz >= 5925u ? PIANO_APPLE80211_C_FLAG_6GHZ
                      : mhz >= 4900u ? PIANO_APPLE80211_C_FLAG_5GHZ
                      : PIANO_APPLE80211_C_FLAG_2GHZ;
  return band | PIANO_APPLE80211_C_FLAG_20MHZ;
}

static inline uint32_t piano_awdl_channel_mhz(uint32_t channel, uint32_t flags) {
  if (flags & PIANO_APPLE80211_C_FLAG_2GHZ) {
    return channel == 14u ? 2484u : (channel >= 1u && channel <= 13u ? 2407u + 5u * channel : 0u);
  }
  if (flags & PIANO_APPLE80211_C_FLAG_5GHZ) {
    return (channel >= 1u && channel <= 196u) ? 5000u + 5u * channel : 0u;
  }
  return 0u;
}

/* Fixed Apple AWDL BSSID: 00:25:00:FF:94:73 */
static const uint8_t kPianoAwdlBssid[6] PIANO_AWDL_DC = { 0x00u, 0x25u, 0x00u, 0xffu, 0x94u, 0x73u };

/* macOS 27.3 (26C5035r IO80211Family + wifip2pd) wire sizes & offsets. */
#define PIANO_AWDL_CAPS_BYTES               23u
#define PIANO_AWDL_CAP_AWDL_BIT             32u /* byte 4 bit 0: APPLE80211_CAP_AWDL */
#define PIANO_AWDL_CAP_NAN_BIT              72u /* byte 9 bit 0: APPLE80211_CAP_NAN (kept 0) */
#define PIANO_AWDL_VIRT_ROLE_AWDL           6u  /* APPLE80211_VIF_AWDL */
#define PIANO_AWDL_CHANSEQ_WIRE_BYTES       400u /* 0x190: apple80211_awdl_sync_channel_sequence */
#define PIANO_AWDL_ELECTION_PARAMS_BYTES    56u  /* 0x38 */
#define PIANO_AWDL_SERVICE_PARAMS_BYTES     44u  /* 0x2c: apple80211_awdl_service_params */
#define PIANO_AWDL_ADVERTISER_BYTES         44u  /* 0x2c: awdl_peer_advert_add */
#define PIANO_AWDL_PEER_SVC_REQ_HDR_BYTES   20u  /* 0x14: apple80211_peer_service_request header */
#define PIANO_AWDL_PPP_DONE_BYTES           12u  /* apple80211_awdl_ppp_done: u32, peer ether_addr at +4 */
#define PIANO_AWDL_ACT_FRM_HDR_BYTES        0x48u /* 72 B: apple80211_act_frm_hdr (event 0x30) */
#define PIANO_AWDL_AF_RX_MAX_BODY           (PIANO_AWDL_IOUC_MAX_PAYLOAD - PIANO_AWDL_ACT_FRM_HDR_BYTES)
#define PIANO_AWDL_PEER_TRAFFIC_BYTES       184u /* 0xb8: apple80211_awdl_peer_traffic_registration */
#define PIANO_AWDL_PEER_TRAFFIC_ADDR_OFF    0x04u
#define PIANO_AWDL_PEER_TRAFFIC_UID_LEN_OFF 0x0cu
#define PIANO_AWDL_PEER_TRAFFIC_UID_OFF     0x10u
#define PIANO_AWDL_PEER_TRAFFIC_LATENCY_OFF 0x90u
#define PIANO_AWDL_PEER_TRAFFIC_IFNAME_OFF  0x98u
#define PIANO_AWDL_PEER_TRAFFIC_ACTIVE_OFF  0xa8u
#define PIANO_AWDL_STATISTICS_MAX_BYTES     3752u /* 0xea8 */
#define PIANO_AWDL_PEER_DB_MAX_BYTES        11872u /* 0x2e60 */
#define PIANO_AWDL_VIRTUAL_IF_STATE_BYTES   20u   /* 0x14 */
#define PIANO_AWDL_TRAFFIC_SLOTS            16u
#define PIANO_AWDL_TRAFFIC_NAME_MAX         48u
#define PIANO_AWDL_SERVICE_TLVS_MAX         PIANO_WIFI_AWDL_SERVICE_TLVS_MAX
#define PIANO_AWDL_SVC_EXPAND_MAX           0x1ffu
#define PIANO_AWDL_SYNC_TEMPLATE_MAX        512u
#define PIANO_AWDL_ADVERTISERS_MAX          8u

enum {
  PIANO_A80211_SSID                      = 1,
  PIANO_A80211_CHANNEL                   = 4,
  PIANO_A80211_BSSID                     = 9,
  PIANO_A80211_CARD_CAPS                 = 12,
  PIANO_A80211_STATE                     = 13,
  PIANO_A80211_PHY_MODE                  = 14,
  PIANO_A80211_OP_MODE                   = 15,
  PIANO_A80211_RSSI                      = 16,
  PIANO_A80211_POWER                     = 19,
  PIANO_A80211_SUPPORTED_CHANNELS        = 27,
  PIANO_A80211_DRIVER_VERSION            = 43,
  PIANO_A80211_HARDWARE_VERSION          = 44,
  PIANO_A80211_COUNTRY_CODE              = 51,
  PIANO_A80211_PEER_DATA_STATS           = 79,
  PIANO_A80211_VIRTUAL_IF_CREATE         = 94,
  PIANO_A80211_VIRTUAL_IF_DELETE         = 95,
  PIANO_A80211_VIRTUAL_IF_ROLE           = 96,
  PIANO_A80211_VIRTUAL_IF_PARENT         = 97,

  PIANO_A80211_AWDL_SYNC_PARAMS          = 116,
  PIANO_A80211_AWDL_SYNC_ENABLED         = 117,
  PIANO_A80211_AWDL_EXT_SM_PARAMS        = 118,
  PIANO_A80211_AWDL_SERVICE_PARAMS       = 119,
  PIANO_A80211_AWDL_PEER_SVC_REQ         = 120,
  PIANO_A80211_AWDL_CONT_ELECTION        = 121,
  PIANO_A80211_AWDL_ELECTION_ID          = 122,
  PIANO_A80211_AWDL_GUARD_TIME           = 124,
  PIANO_A80211_AWDL_BSSID                = 125,
  PIANO_A80211_AWDL_ELECTION_METRIC      = 126,
  PIANO_A80211_AWDL_AW_AP_ALIGN          = 127,
  PIANO_A80211_AWDL_SYNC_CHANSEQ         = 129,
  PIANO_A80211_AWDL_MASTER_CHAN          = 132,
  PIANO_A80211_AWDL_SYNC_STATE           = 134,
  PIANO_A80211_AWDL_ELECTION_RSSI_THRESH = 135,
  PIANO_A80211_AWDL_PRESENCE_MODE        = 136,
  PIANO_A80211_AWDL_STRATEGY             = 148,
  PIANO_A80211_AWDL_OOB_REQ              = 149,
  PIANO_A80211_AWDL_SYNC_TEMPLATE        = 151,
  PIANO_A80211_AWDL_ELECTION_PARAMS      = 155,
  PIANO_A80211_GET_DEBUG_INFO            = 157,
  PIANO_A80211_AWDL_SERVICES             = 162,
  PIANO_A80211_AWDL_SOCIAL_SLOTS         = 163,
  PIANO_A80211_AWDL_PEER_TRAFFIC         = 164,
  PIANO_A80211_AWDL_BTLE_STATE           = 202,
  PIANO_A80211_AWDL_PEER_DB              = 203,
  PIANO_A80211_AWDL_SEC_MASTER_CHAN      = 205,
  PIANO_A80211_CHANNELS_INFO             = 207,
  PIANO_A80211_AWDL_AF_TX_MODE           = 208,
  PIANO_A80211_AWDL_OPER_MODE            = 217,
  PIANO_A80211_AWDL_ENCRYPTION_TYPE      = 220,
  PIANO_A80211_AWDL_STATISTICS           = 223,
  PIANO_A80211_AWDL_OOB_AUTO_REQ         = 225,
  PIANO_A80211_AWDL_ADVERTISERS          = 229,
  PIANO_A80211_RESET_CHIP                = 239,
  PIANO_A80211_AWDL_PREF_CHANNELS        = 244,
  PIANO_A80211_HW_SUPPORTED_CHANS        = 254,

  PIANO_A80211_LLW_IF_CREATE             = 293,
  PIANO_A80211_AWDL_OOB_SEC_PAYLOAD      = 342,
  PIANO_A80211_AWDL_LOW_LATENCY_STATS    = 343,
  PIANO_A80211_LOW_LATENCY_STATS         = 364,
  PIANO_A80211_DISPLAY_STATE             = 365,
  PIANO_A80211_USERSPACE_P2P_OPTIONS     = 389,
  PIANO_A80211_AWDL_UPDATE_SVC_COUNT     = 395,
  PIANO_A80211_P2P_COEX_PROTECTION       = 414,
  PIANO_A80211_AWDL_PEER_PRESENCE        = 415,
  PIANO_A80211_AWDL_MI_BITMAP            = 416,
  PIANO_A80211_AWDL_PEER_SVC_NOTIFY      = 417,
  PIANO_A80211_AWDL_PEER_PARAMS          = 419,
  PIANO_A80211_AWDL_CONFIG               = 432,
  PIANO_A80211_AWDL_GATEWAY_MAC          = 450,
  PIANO_A80211_AWDL_CHAN_MAP             = 466,
  PIANO_A80211_AWDL_MAC_IN_USE           = 495,
  PIANO_A80211_WOW_LPAS_CONFIG           = 496,
  PIANO_A80211_VIRTUAL_IF_STATE          = 503,
  PIANO_A80211_AWDL_DYNAMIC_SDB          = 558,
  PIANO_A80211_HAS_BATTERY               = 566,
  PIANO_A80211_AWDL_VHT_CAP              = 570,
  PIANO_A80211_P2P_DEVICE_CAP            = 573,
  PIANO_A80211_POWER_STATUS              = 598,
  PIANO_A80211_P2P_STATE                 = 605,
};

enum {
  PIANO_AWDL_OPER_MODE_AUTO      = 0u,
  PIANO_AWDL_OPER_MODE_MANUAL    = 1u,
  PIANO_AWDL_OPER_MODE_SUSPENDED = 2u,
};

enum {
  PIANO_A80211_EV_POWER_CHANGED    = 1,
  PIANO_A80211_EV_LINK_CHANGED     = 4,
  PIANO_A80211_EV_COUNTRY_CODE     = 11,
  PIANO_A80211_EV_AWDL_SYNC_STATE  = 46,
  PIANO_A80211_EV_AWDL_AF_RX       = 48,
  PIANO_A80211_EV_DRIVER_AVAILABLE = 55,
  PIANO_A80211_EV_MAC_CHANGED      = 59,
  PIANO_A80211_EV_AWDL_CHAN_SEQ    = 195,
};

enum {
  PIANO_AWDL_TRAFFIC_OPPORTUNISTIC  = 0u,
  PIANO_AWDL_TRAFFIC_EXPLICIT_AWDL  = 1u,
  PIANO_AWDL_TRAFFIC_INFRA_SUPPRESS = 2u,
};

struct piano_awdl_act_frm_hdr {
  uint8_t  mac_address[6];
  uint8_t  bssid[6];
  uint32_t channel_version;
  uint32_t channel;
  uint32_t channel_flags;
  uint32_t flags;
  uint32_t dwell_time;
  uint32_t lifetime;
  uint32_t token;
  uint32_t rate;
  int32_t  rssi;
  uint32_t mactime;
  uint32_t pad0;
  uint64_t tsf;
  int32_t  chain_rssi_present;
  int32_t  chain_rssi;
};

static inline void piano_awdl_caps_fill(uint8_t caps[PIANO_AWDL_CAPS_BYTES]) {
  static const uint8_t has[] PIANO_AWDL_DC = {
    1u, 2u, 3u, 6u, 9u, 10u, 13u, 14u, 17u, 19u,
    22u, 46u, 48u, 49u, 75u, 76u,
  };
  piano_awdl_memset(caps, 0, PIANO_AWDL_CAPS_BYTES);
  for (size_t i = 0u; i < sizeof(has); ++i) {
    caps[has[i] / 8u] |= (uint8_t)(1u << (has[i] % 8u));
  }
  caps[PIANO_AWDL_CAP_AWDL_BIT / 8u] |= (uint8_t)(1u << (PIANO_AWDL_CAP_AWDL_BIT % 8u));
  caps[PIANO_AWDL_CAP_NAN_BIT / 8u] &= (uint8_t)~(1u << (PIANO_AWDL_CAP_NAN_BIT % 8u));
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_in_u16_list(int32_t v, const uint16_t *arr, size_t n) {
  if (v < 0 || v > 65535) return 0;
  for (size_t i = 0u; i < n; i++) {
    if ((int32_t)arr[i] == v) return 1;
  }
  return 0;
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_is_nan_ioctl(int32_t req_type) {
  static const uint16_t kNanExtra[] PIANO_AWDL_DC = {
    355u, 366u, 367u, 385u, 398u, 400u, 401u,
    412u, 413u, 420u, 553u, 554u, 555u, 556u, 559u,
    567u, 569u, 577u, 579u, 580u, 581u, 583u, 594u, 595u, 597u,
  };
  if (req_type == PIANO_A80211_LLW_IF_CREATE) return 0;
  if (req_type >= 268 && req_type <= 335) return 1;
  return piano_awdl_in_u16_list(req_type, kNanExtra, sizeof(kNanExtra) / sizeof(kNanExtra[0]));
}

/* Guarantees a valid locally-administered unicast MAC distinct from primary en0
 * even when primary_mac itself is locally administered (e.g. 02:... or 8e:...). */
static inline void piano_awdl_derive_mac(const uint8_t primary_mac[6], uint8_t out_mac[6]) {
  piano_awdl_memcpy(out_mac, primary_mac, 6u);
  out_mac[0] = (uint8_t)(((primary_mac[0] ^ 0x04u) & 0xfcu) | 0x02u);
}

static inline PIANO_AWDL_NOINLINE uint16_t piano_awdl_chan_to_freq_mhz(uint8_t ch) {
  if (ch >= 1u && ch <= 13u) return (uint16_t)(2407u + (uint16_t)ch * 5u);
  if (ch == 36u || ch == 40u || ch == 44u || ch == 48u ||
      ch == 149u || ch == 153u || ch == 157u || ch == 161u || ch == 165u) {
    return (uint16_t)(5000u + (uint16_t)ch * 5u);
  }
  return 0u;
}

static inline int piano_awdl_cc_is_alpha2(const char cc[3]) {
  return cc && cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z';
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_cc_is_eu_jp(const char cc[3]) {
  static const char kEuJp[][3] PIANO_AWDL_DC = {
    "AT", "BE", "CH", "CZ", "DE", "DK", "ES", "EU", "FI", "FR",
    "GB", "GR", "HU", "IE", "IT", "JP", "KR", "NL", "NO", "PL",
    "PT", "RO", "SE",
  };
  if (!piano_awdl_cc_is_alpha2(cc)) return 0;
  for (size_t i = 0u; i < sizeof(kEuJp) / sizeof(kEuJp[0]); i++) {
    if (cc[0] == kEuJp[i][0] && cc[1] == kEuJp[i][1]) return 1;
  }
  return 0;
}

static inline char piano_awdl_tolower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_contains_ci(const char *hay, size_t hay_len, const char *needle) {
  if (!hay || !needle || needle[0] == '\0') return 0;
  size_t nlen = 0u;
  while (needle[nlen] != '\0') nlen++;
  if (nlen > hay_len) return 0;
  for (size_t i = 0u; i + nlen <= hay_len; i++) {
    size_t j = 0u;
    while (j < nlen && piano_awdl_tolower(hay[i + j]) == piano_awdl_tolower(needle[j])) j++;
    if (j == nlen) return 1;
  }
  return 0;
}

static inline PIANO_AWDL_NOINLINE uint8_t piano_awdl_classify_traffic(const char *uid, size_t uid_len) {
  static const char kInfraTags[][36] PIANO_AWDL_DC = {
    "active airplay over infrastructure",
    "airplay over infrastructure",
    "airplay sink mode",
    "media playing",
    "active wifi call",
    "disable awdl",
    "carplay",
    "facetime",
    "catspolicy",
    "airplay",
    "media",
  };
  static const char kExplicitTags[][28] PIANO_AWDL_DC = {
    "airdrop",
    "sidecar",
    "rapport",
    "rtmode",
    "remote camera",
    "remote screen",
    "universalcontrol",
    "devicetodevicemigration",
    "macvirtualdisplay",
    "continuity",
    "timesync",
    "avconference",
    "edgekit",
  };
  for (size_t i = 0u; i < sizeof(kInfraTags) / sizeof(kInfraTags[0]); i++) {
    if (piano_awdl_contains_ci(uid, uid_len, kInfraTags[i])) {
      return (uint8_t)PIANO_AWDL_TRAFFIC_INFRA_SUPPRESS;
    }
  }
  for (size_t i = 0u; i < sizeof(kExplicitTags) / sizeof(kExplicitTags[0]); i++) {
    if (piano_awdl_contains_ci(uid, uid_len, kExplicitTags[i])) {
      return (uint8_t)PIANO_AWDL_TRAFFIC_EXPLICIT_AWDL;
    }
  }
  return (uint8_t)PIANO_AWDL_TRAFFIC_OPPORTUNISTIC;
}

static inline int piano_awdl_build_af_rx_event(const struct piano_awdl_action_meta *meta,
                                               const uint8_t *action_body,
                                               size_t len,
                                               uint8_t *out_buf,
                                               size_t out_cap,
                                               size_t *out_len) {
  if (!meta || !action_body || !out_buf || !out_len) return 0;
  if (len < 16u || len > PIANO_AWDL_AF_RX_MAX_BODY) return 0;
  if (PIANO_AWDL_ACT_FRM_HDR_BYTES + len > out_cap) return 0;
  if (action_body[0] != 0x7fu || action_body[1] != 0x00u ||
      action_body[2] != 0x17u || action_body[3] != 0xf2u ||
      action_body[4] != 0x08u || action_body[5] == 0x00u) {
    return 0;
  }

  struct piano_awdl_act_frm_hdr hdr;
  piano_awdl_memset(&hdr, 0, sizeof(hdr));
  piano_awdl_memcpy(hdr.mac_address, meta->src_mac, 6u);
  const uint8_t bssid_or = (uint8_t)(meta->bssid[0] | meta->bssid[1] | meta->bssid[2] |
                                     meta->bssid[3] | meta->bssid[4] | meta->bssid[5]);
  piano_awdl_memcpy(hdr.bssid, bssid_or ? meta->bssid : kPianoAwdlBssid, 6u);

  uint32_t freq = meta->freq_mhz;
  uint32_t ch = freq ? piano_awdl_channel_number(freq) : 0u;
  uint32_t ch_flags = freq ? piano_awdl_channel_flags(freq) : 0u;
  if (ch == 0u || (ch_flags & (PIANO_APPLE80211_C_FLAG_2GHZ | PIANO_APPLE80211_C_FLAG_5GHZ)) == 0u) {
    freq = 2437u;
    ch = 6u;
    ch_flags = PIANO_APPLE80211_C_FLAG_2GHZ | PIANO_APPLE80211_C_FLAG_20MHZ;
  }
  hdr.channel_version = 1u;
  hdr.channel = ch;
  hdr.channel_flags = ch_flags;
  hdr.rate = 6000u;
  hdr.rssi = (meta->rssi_dbm != 0) ? (int32_t)meta->rssi_dbm : -50;
  hdr.mactime = (uint32_t)(meta->rx_ts_us & 0xffffffffu);
  hdr.tsf = meta->rx_ts_us;

  piano_awdl_memcpy(out_buf, &hdr, PIANO_AWDL_ACT_FRM_HDR_BYTES);
  piano_awdl_memcpy(out_buf + PIANO_AWDL_ACT_FRM_HDR_BYTES, action_body, len);
  *out_len = PIANO_AWDL_ACT_FRM_HDR_BYTES + len;
  return 1;
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_country_defaults(const char cc[3],
                                               uint32_t *master_ch,
                                               uint32_t *sec_ch,
                                               uint8_t chanseq[16],
                                               uint16_t freqs_mhz[16]) {
  uint8_t seq[16];
  piano_awdl_memset(seq, 0, sizeof(seq));
  uint32_t m = 149u;
  uint32_t s = 6u;
  if (piano_awdl_cc_is_alpha2(cc) && cc[0] == 'C' && cc[1] == 'N') {
    m = 149u;
    s = 6u;
    seq[0] = 149u; seq[2] = 149u; seq[8] = 6u; seq[10] = 149u;
  } else if (piano_awdl_cc_is_eu_jp(cc)) {
    m = 44u;
    s = 6u;
    seq[0] = 44u; seq[2] = 44u; seq[8] = 6u; seq[10] = 44u;
  } else if (piano_awdl_cc_is_alpha2(cc) &&
             ((cc[0] == 'U' && cc[1] == 'S') || (cc[0] == 'C' && cc[1] == 'A'))) {
    m = 44u;
    s = 149u;
    seq[0] = 44u; seq[2] = 149u; seq[8] = 6u; seq[10] = 149u;
  } else {
    m = 149u;
    s = 6u;
    seq[0] = 149u; seq[2] = 44u; seq[8] = 6u; seq[10] = 149u;
  }
  if (master_ch) *master_ch = m;
  if (sec_ch) *sec_ch = s;
  if (chanseq) piano_awdl_memcpy(chanseq, seq, sizeof(seq));
  if (freqs_mhz) {
    for (size_t i = 0u; i < 16u; i++) freqs_mhz[i] = piano_awdl_chan_to_freq_mhz(seq[i]);
  }
}

struct piano_awdl_traffic_entry {
  uint8_t in_use;
  uint8_t kind;
  uint8_t peer_mac[6];
  char    name[PIANO_AWDL_TRAFFIC_NAME_MAX];
};

struct piano_awdl_ioctl_state {
  uint8_t mac[6];
  char country_code[3];
  char parent_ifname[16];
  uint8_t country_explicit;
  uint8_t power_on;
  uint8_t power_before_sleep;
  uint8_t sleeping;
  uint8_t sync_enabled;
  uint8_t sync_requested;
  uint8_t btle_state;
  uint8_t custom_chanseq;
  uint8_t custom_master_chan;
  uint8_t mac_in_use;
  uint8_t chanseq[16];
  uint32_t oper_mode;
  uint32_t election_id;
  uint32_t election_metric;
  uint32_t guard_time;
  uint32_t presence_mode;
  uint32_t strategy;
  uint32_t master_chan;
  uint32_t sec_master_chan;
  uint32_t social_slots;
  uint32_t af_tx_mode;
  uint32_t encryption_type;
  uint32_t peer_traffic_active;
  uint32_t explicit_awdl_active;
  uint32_t infra_airplay_active;
  uint32_t active_service_count;
  uint32_t active_advertiser_count;
  uint32_t userspace_service_count;
  uint32_t mi_bitmap;
  uint64_t p2p_options_flags;
  uint32_t sleep_acks;
  uint32_t nan_rejects;
  uint32_t unknown_ioctls;
  uint16_t sync_template_len;
  uint8_t sync_template[PIANO_AWDL_SYNC_TEMPLATE_MAX];
  uint16_t service_tlvs_len;
  uint8_t service_tlvs[PIANO_AWDL_SERVICE_TLVS_MAX];
  uint8_t service_tlvs_scratch[PIANO_AWDL_SERVICE_TLVS_MAX];
  uint16_t service_params_len;
  uint8_t service_params[PIANO_AWDL_SERVICE_PARAMS_BYTES];
  uint16_t service_sui;
  uint8_t svc_name[PIANO_AWDL_SVC_EXPAND_MAX];
  uint8_t svc_value[PIANO_AWDL_SVC_EXPAND_MAX];
  uint8_t advertisers[PIANO_AWDL_ADVERTISERS_MAX][6];
  uint8_t advertiser_used[PIANO_AWDL_ADVERTISERS_MAX];
  uint16_t peer_traffic_len;
  uint8_t peer_traffic_blob[PIANO_AWDL_PEER_TRAFFIC_BYTES];
  struct piano_awdl_traffic_entry traffic[PIANO_AWDL_TRAFFIC_SLOTS];
  struct piano_awdl_status hw_scratch;
};

struct piano_awdl_core_ops {
  void *ctx;
  int (*configure)(void *ctx, int enable, uint32_t oper_mode, const uint8_t *mac);
  int (*set_chanseq)(void *ctx, const uint16_t *freqs_mhz, size_t count);
  void (*status_get)(void *ctx, struct piano_awdl_status *out);
  void (*country_get)(void *ctx, char cc[3]);
  void (*sleep_quiesce)(void *ctx);
  void (*post_event)(void *ctx, uint32_t code, const void *payload, size_t len);
  void (*set_link)(void *ctx, int up);
  void (*wake_worker)(void *ctx);
  int (*tx_action)(void *ctx, const uint8_t *dst_mac, uint32_t freq_mhz,
                   const uint8_t *action_body, size_t len);
  int (*set_service_tlvs)(void *ctx, const uint8_t *tlvs, size_t len);
  void (*presence_done)(void *ctx, const uint8_t mac[6]);
};

#define PIANO_AWDL_MAX_NODES       16u
#define PIANO_AWDL_MAX_NODE_EVENTS 32u
enum { PIANO_AWDL_NODE_PRESENT = 1, PIANO_AWDL_NODE_ABSENT = 2 };

struct piano_awdl_node_event {
  uint8_t kind;
  uint8_t mac[6];
  int8_t rssi;
};

#define PIANO_AWDL_NODE_ABSENT_MISSES       2u

struct piano_awdl_node {
  uint8_t in_use;
  uint8_t announced;
  uint8_t seen;
  int8_t rssi;
  uint8_t miss_count;
  uint8_t mac[6];
  uint32_t serial;
};

struct piano_awdl_nodes {
  struct piano_awdl_node node[PIANO_AWDL_MAX_NODES];
  struct piano_awdl_node_event events[PIANO_AWDL_MAX_NODE_EVENTS];
  uint32_t event_count;
  uint32_t event_drops;
  uint32_t serial;
};

static inline void piano_awdl_nodes_init(struct piano_awdl_nodes *n) {
  if (n) piano_awdl_memset(n, 0, sizeof(*n));
}

static inline void piano_awdl_nodes_push(struct piano_awdl_nodes *n, uint8_t kind, const uint8_t mac[6], int8_t rssi) {
  if (n->event_count >= PIANO_AWDL_MAX_NODE_EVENTS) {
    n->event_drops++;
    return;
  }
  struct piano_awdl_node_event *e = &n->events[n->event_count++];
  e->kind = kind;
  piano_awdl_memcpy(e->mac, mac, 6u);
  e->rssi = rssi;
}

static inline void piano_awdl_nodes_clear(struct piano_awdl_nodes *n) {
  if (!n) return;
  for (size_t i = 0u; i < PIANO_AWDL_MAX_NODES; i++) {
    struct piano_awdl_node *e = &n->node[i];
    if (e->in_use && e->announced) piano_awdl_nodes_push(n, PIANO_AWDL_NODE_ABSENT, e->mac, e->rssi);
    piano_awdl_memset(e, 0, sizeof(*e));
  }
}

static inline void piano_awdl_nodes_ppp_done(struct piano_awdl_nodes *n, const uint8_t mac[6]) {
  if (!n || !mac) return;
  struct piano_awdl_node *e = NULL;
  for (size_t i = 0u; i < PIANO_AWDL_MAX_NODES && !e; i++) {
    if (n->node[i].in_use && piano_awdl_memcmp(n->node[i].mac, mac, 6u) == 0) e = &n->node[i];
  }
  if (!e) {
    for (size_t i = 0u; i < PIANO_AWDL_MAX_NODES && !e; i++) {
      if (!n->node[i].in_use) e = &n->node[i];
    }
    if (!e) {
      e = &n->node[0];
      for (size_t i = 1u; i < PIANO_AWDL_MAX_NODES; i++) {
        if (n->node[i].serial < e->serial) e = &n->node[i];
      }
      if (e->announced) piano_awdl_nodes_push(n, PIANO_AWDL_NODE_ABSENT, e->mac, e->rssi);
    }
    piano_awdl_memset(e, 0, sizeof(*e));
    e->in_use = 1u;
    piano_awdl_memcpy(e->mac, mac, 6u);
    e->serial = ++n->serial;
  }
  if (!e->announced) {
    e->announced = 1u;
    piano_awdl_nodes_push(n, PIANO_AWDL_NODE_PRESENT, e->mac, e->rssi);
  }
}

static inline void piano_awdl_nodes_update(struct piano_awdl_nodes *n, const struct piano_awdl_status *s) {
  if (!n) return;
  if (!s || !s->enabled) {
    piano_awdl_nodes_clear(n);
    return;
  }
  const size_t count = s->peer_count < PIANO_WIFI_AWDL_MAX_PEERS ? s->peer_count : PIANO_WIFI_AWDL_MAX_PEERS;
  for (size_t i = 0u; i < PIANO_AWDL_MAX_NODES; i++) {
    struct piano_awdl_node *e = &n->node[i];
    if (!e->in_use) continue;
    const struct piano_awdl_peer_info *listed = NULL;
    for (size_t j = 0u; j < count && !listed; j++) {
      if (piano_awdl_memcmp(s->peers[j].mac, e->mac, 6u) == 0) listed = &s->peers[j];
    }
    if (listed) {
      e->rssi = listed->rssi_dbm;
      e->seen = 1u;
      e->miss_count = 0u;
      if (!e->announced) {
        e->announced = 1u;
        piano_awdl_nodes_push(n, PIANO_AWDL_NODE_PRESENT, e->mac, e->rssi);
      }
    } else if (e->seen && e->announced) {
      if (e->miss_count < 255u) e->miss_count++;
      if (e->miss_count >= PIANO_AWDL_NODE_ABSENT_MISSES) {
        e->announced = 0u;
        e->miss_count = 0u;
        piano_awdl_nodes_push(n, PIANO_AWDL_NODE_ABSENT, e->mac, e->rssi);
      }
    }
  }
}

static inline uint32_t piano_awdl_nodes_take_events(struct piano_awdl_nodes *n,
                                                    struct piano_awdl_node_event *out,
                                                    uint32_t cap) {
  if (!n || !out || cap == 0u) return 0u;
  const uint32_t take = n->event_count < cap ? n->event_count : cap;
  piano_awdl_memcpy(out, n->events, take * sizeof(*out));
  piano_awdl_memmove(n->events, n->events + take, (n->event_count - take) * sizeof(*out));
  n->event_count -= take;
  return take;
}

struct piano_awdl_errnos {
  int err_inval;
  int err_opnotsupp;
};

static inline int piano_awdl_mac_valid_unicast(const uint8_t mac[6]) {
  if (!mac) return 0;
  if ((mac[0] & 0x01u) != 0u) return 0;
  return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0u ? 1 : 0;
}

static inline int piano_awdl_set_mac(struct piano_awdl_ioctl_state *st, const uint8_t mac[6]) {
  if (!st || !piano_awdl_mac_valid_unicast(mac)) return 0;
  piano_awdl_memcpy(st->mac, mac, 6u);
  return 1;
}

static inline void piano_awdl_set_parent_ifname(struct piano_awdl_ioctl_state *st, const char *name) {
  if (!st) return;
  piano_awdl_memset(st->parent_ifname, 0, sizeof(st->parent_ifname));
  size_t n = 0u;
  if (name) {
    while (n < sizeof(st->parent_ifname) - 1u && name[n] != '\0') {
      const char c = name[n];
      const int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
      if (!ok) {
        n = 0u;
        break;
      }
      st->parent_ifname[n] = c;
      n++;
    }
  }
  if (n == 0u) {
    st->parent_ifname[0] = 'e';
    st->parent_ifname[1] = 'n';
    st->parent_ifname[2] = '0';
    st->parent_ifname[3] = '\0';
  }
}

static inline void piano_awdl_state_init(struct piano_awdl_ioctl_state *st, const uint8_t primary_mac[6]) {
  piano_awdl_memset(st, 0, sizeof(*st));
  piano_awdl_derive_mac(primary_mac, st->mac);
  st->country_code[0] = 'X';
  st->country_code[1] = 'X';
  st->country_code[2] = '\0';
  piano_awdl_set_parent_ifname(st, "en0");
  st->power_on = 1u;
  st->power_before_sleep = 1u;
  st->sleeping = 0u;
  st->oper_mode = PIANO_AWDL_OPER_MODE_AUTO;
  st->election_metric = 60u;
  st->presence_mode = 4u;
  st->social_slots = 1u;
  piano_awdl_country_defaults(st->country_code, &st->master_chan, &st->sec_master_chan, st->chanseq, NULL);
}

static inline void piano_awdl_recount_traffic(struct piano_awdl_ioctl_state *st) {
  uint32_t awdl = 0u, expl = 0u, infra = 0u;
  for (size_t i = 0u; i < PIANO_AWDL_TRAFFIC_SLOTS; i++) {
    if (!st->traffic[i].in_use) continue;
    if (st->traffic[i].kind == PIANO_AWDL_TRAFFIC_INFRA_SUPPRESS) {
      infra++;
    } else {
      awdl++;
      if (st->traffic[i].kind == PIANO_AWDL_TRAFFIC_EXPLICIT_AWDL) expl++;
    }
  }
  st->peer_traffic_active = awdl;
  st->explicit_awdl_active = expl;
  st->infra_airplay_active = infra;
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_clear_traffic_and_services(
    struct piano_awdl_ioctl_state *st,
    const struct piano_awdl_core_ops *ops,
    int clear_services,
    int preserve_infra) {
  if (preserve_infra) {
    for (size_t i = 0u; i < PIANO_AWDL_TRAFFIC_SLOTS; i++) {
      if (st->traffic[i].in_use && st->traffic[i].kind != PIANO_AWDL_TRAFFIC_INFRA_SUPPRESS) {
        piano_awdl_memset(&st->traffic[i], 0, sizeof(st->traffic[i]));
      }
    }
    piano_awdl_recount_traffic(st);
  } else {
    piano_awdl_memset(st->traffic, 0, sizeof(st->traffic));
    st->peer_traffic_active = 0u;
    st->explicit_awdl_active = 0u;
    st->infra_airplay_active = 0u;
  }
  piano_awdl_memset(st->advertisers, 0, sizeof(st->advertisers));
  piano_awdl_memset(st->advertiser_used, 0, sizeof(st->advertiser_used));
  st->active_advertiser_count = 0u;
  st->userspace_service_count = 0u;
  if (clear_services) {
    st->service_tlvs_len = 0u;
    st->active_service_count = 0u;
    st->service_params_len = 0u;
    st->service_sui = 0u;
    if (ops && ops->set_service_tlvs) (void)ops->set_service_tlvs(ops->ctx, NULL, 0u);
  }
}

static inline int piano_awdl_is_zero_mac(const uint8_t mac[6]) {
  return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0u;
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_traffic_update(struct piano_awdl_ioctl_state *st,
                                             const char *uid, size_t uid_len,
                                             const uint8_t peer_mac[6],
                                             int active) {
  char norm[PIANO_AWDL_TRAFFIC_NAME_MAX];
  piano_awdl_memset(norm, 0, sizeof(norm));
  const size_t copy = uid_len < (sizeof(norm) - 1u) ? uid_len : (sizeof(norm) - 1u);
  for (size_t i = 0u; i < copy && uid[i] != '\0'; i++) {
    norm[i] = piano_awdl_tolower(uid[i]);
  }
  const int zero_mac = piano_awdl_is_zero_mac(peer_mac);
  const uint8_t kind = piano_awdl_classify_traffic(uid, uid_len);

  int found = -1;
  int free_slot = -1;
  for (size_t i = 0u; i < PIANO_AWDL_TRAFFIC_SLOTS; i++) {
    if (!st->traffic[i].in_use) {
      if (free_slot < 0) free_slot = (int)i;
      continue;
    }
    if (piano_awdl_strcmp(st->traffic[i].name, norm) == 0 &&
        (piano_awdl_memcmp(st->traffic[i].peer_mac, peer_mac, 6u) == 0 ||
         (!active && zero_mac))) {
      found = (int)i;
      if (active) break;
      st->traffic[i].in_use = 0u;
    }
  }

  if (active) {
    int slot = (found >= 0) ? found : free_slot;
    if (slot < 0) slot = 0;
    st->traffic[slot].in_use = 1u;
    st->traffic[slot].kind = kind;
    piano_awdl_memcpy(st->traffic[slot].peer_mac, peer_mac, 6u);
    piano_awdl_memcpy(st->traffic[slot].name, norm, sizeof(norm));
  }
  piano_awdl_recount_traffic(st);
}

static inline uint32_t piano_awdl_count_tlvs(const uint8_t *buf, size_t len) {
  uint32_t count = 0u;
  size_t off = 0u;
  while (off + 3u <= len) {
    const uint16_t tlen = (uint16_t)((uint16_t)buf[off + 1u] | ((uint16_t)buf[off + 2u] << 8));
    if (off + 3u + tlen > len) break;
    count++;
    off += 3u + tlen;
  }
  return count;
}

/* ---- On-air D2D -> AWDL service TLV codec (26C5035r IO80211ServiceRequestDescriptor) ---- */
struct piano_awdl_svc_label {
  uint16_t code;
  uint8_t len;
  const uint8_t *bytes;
};

static const uint8_t kPianoAwdlLblAirplayTcp[] PIANO_AWDL_DC = {8, '_', 'a', 'i', 'r', 'p', 'l', 'a', 'y', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblAirplayUdp[] PIANO_AWDL_DC = {8, '_', 'a', 'i', 'r', 'p', 'l', 'a', 'y', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblRaopTcp[]    PIANO_AWDL_DC = {5, '_', 'r', 'a', 'o', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblRaopUdp[]    PIANO_AWDL_DC = {5, '_', 'r', 'a', 'o', 'p', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblAirdropTcp[] PIANO_AWDL_DC = {8, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblAirdropUdp[] PIANO_AWDL_DC = {8, '_', 'a', 'i', 'r', 'd', 'r', 'o', 'p', 4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblTcpLocal[]   PIANO_AWDL_DC = {4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblUdpLocal[]   PIANO_AWDL_DC = {4, '_', 'u', 'd', 'p', 5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblLocal[]      PIANO_AWDL_DC = {5, 'l', 'o', 'c', 'a', 'l'};
static const uint8_t kPianoAwdlLblIp6Arpa[]    PIANO_AWDL_DC = {3, 'i', 'p', '6', 4, 'a', 'r', 'p', 'a'};
static const uint8_t kPianoAwdlLblIp4Arpa[]    PIANO_AWDL_DC = {3, 'i', 'p', '4', 4, 'a', 'r', 'p', 'a'};

static const struct piano_awdl_svc_label kPianoAwdlAirLabels[] PIANO_AWDL_DC = {
  {0xc001u, 20u, kPianoAwdlLblAirplayTcp}, {0xc002u, 20u, kPianoAwdlLblAirplayUdp}, {0xc003u, 9u, kPianoAwdlLblAirplayTcp},
  {0xc004u, 17u, kPianoAwdlLblRaopTcp},    {0xc005u, 17u, kPianoAwdlLblRaopUdp},    {0xc006u, 6u, kPianoAwdlLblRaopTcp},
  {0xc007u, 20u, kPianoAwdlLblAirdropTcp}, {0xc008u, 20u, kPianoAwdlLblAirdropUdp}, {0xc009u, 9u, kPianoAwdlLblAirdropTcp},
  {0xc00au, 11u, kPianoAwdlLblTcpLocal},   {0xc00bu, 11u, kPianoAwdlLblUdpLocal},   {0xc00cu, 6u, kPianoAwdlLblLocal},
  {0xc00du, 9u, kPianoAwdlLblIp6Arpa},     {0xc00eu, 9u, kPianoAwdlLblIp4Arpa},
};

static const struct piano_awdl_svc_label kPianoAwdlD2dLabels[] PIANO_AWDL_DC = {
  {0xc027u, 0u, kPianoAwdlLblLocal}, {0xc00cu, 11u, kPianoAwdlLblTcpLocal},
  {0xc01cu, 11u, kPianoAwdlLblUdpLocal}, {0xc011u, 6u, kPianoAwdlLblLocal},
};

#define PIANO_AWDL_RR_PTR 0x0cu
#define PIANO_AWDL_RR_TXT 0x10u
#define PIANO_AWDL_RR_SRV 0x21u

struct piano_awdl_svc_rec {
  const uint8_t *name;
  size_t name_len;
  const uint8_t *value;
  size_t value_len;
  uint8_t rr;
};

static inline int piano_awdl_svc_parse(const uint8_t *v, size_t len, struct piano_awdl_svc_rec *r) {
  if (len < 3u) return -1;
  const size_t kl = (size_t)v[0] | ((size_t)v[1] << 8);
  if (kl <= 2u || kl > 0x200u || kl + 6u >= len) return -1;
  const size_t vl = (size_t)v[2u + kl] | ((size_t)v[3u + kl] << 8);
  const size_t frag = (size_t)v[4u + kl] | ((size_t)v[5u + kl] << 8);
  if (frag != 0u || vl == 0u || kl + vl + 6u > len) return -1;
  r->name = v + 2u;
  r->name_len = kl - 2u;
  r->rr = v[2u + kl - 2u];
  r->value = v + 6u + kl;
  r->value_len = vl;
  if (r->rr == PIANO_AWDL_RR_PTR && vl >= 0x1f5u) return -1;
  if (r->rr == PIANO_AWDL_RR_SRV && (vl <= 5u || vl >= 0x1f5u)) return -1;
  return 0;
}

static inline size_t piano_awdl_svc_expand(const uint8_t *in, size_t n, uint8_t *out) {
  size_t o = 0u;
  for (size_t i = 0u; i < n;) {
    const struct piano_awdl_svc_label *hit = NULL;
    if (in[i] == 0xc0u && i + 1u < n) {
      for (size_t k = 0u; k < sizeof(kPianoAwdlD2dLabels) / sizeof(kPianoAwdlD2dLabels[0]); k++) {
        if (in[i + 1u] == (uint8_t)(kPianoAwdlD2dLabels[k].code & 0xffu)) {
          hit = &kPianoAwdlD2dLabels[k];
          break;
        }
      }
    }
    if (hit) {
      if (o + hit->len >= PIANO_AWDL_SVC_EXPAND_MAX) return 0u;
      piano_awdl_memcpy(out + o, hit->bytes, hit->len);
      o += hit->len;
      i += 2u;
    } else {
      if (o + 1u >= PIANO_AWDL_SVC_EXPAND_MAX) return 0u;
      out[o++] = in[i++];
    }
  }
  if (o > 0u && out[o - 1u] != 0u) out[o++] = 0u;
  return o;
}

static inline size_t piano_awdl_svc_compress(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
  size_t o = 0u;
  for (size_t i = 0u; i < n && in[i] != 0u;) {
    const struct piano_awdl_svc_label *hit = NULL;
    for (size_t k = 0u; k < sizeof(kPianoAwdlAirLabels) / sizeof(kPianoAwdlAirLabels[0]); k++) {
      const struct piano_awdl_svc_label *e = &kPianoAwdlAirLabels[k];
      if (e->len <= n - i && piano_awdl_memcmp(in + i, e->bytes, e->len) == 0) {
        hit = e;
        break;
      }
    }
    if (hit) {
      if (o + 2u > cap) return 0u;
      out[o++] = (uint8_t)(hit->code >> 8);
      out[o++] = (uint8_t)(hit->code & 0xffu);
      i += hit->len;
    } else {
      if (o + 1u > cap) return 0u;
      out[o++] = in[i++];
    }
    if (o > PIANO_AWDL_SVC_EXPAND_MAX) return 0u;
  }
  return o;
}

static inline int piano_awdl_svc_has(const uint8_t *s, size_t n, const char *needle, size_t k) {
  for (size_t i = 0u; i + k < n; i++) {
    if (piano_awdl_memcmp(s + i, needle, k) == 0) return 1;
  }
  return 0;
}

static inline uint8_t piano_awdl_svc_crc8(const uint8_t *p, size_t n) {
  uint8_t c = 0u;
  for (size_t i = 0u; i < n; i++) {
    c ^= p[i];
    for (int b = 0; b < 8; b++) c = (uint8_t)((c & 0x80u) ? ((c << 1) ^ 0x07u) : (c << 1));
  }
  return c;
}

enum { PIANO_AWDL_SVC_SKIP = 0, PIANO_AWDL_SVC_ARPA = 1, PIANO_AWDL_SVC_QUEUED = 2 };

static inline int piano_awdl_svc_classify(struct piano_awdl_ioctl_state *st, const uint8_t *tlv,
                                          struct piano_awdl_svc_rec *r, size_t *name_len) {
  const size_t vl = (size_t)tlv[1] | ((size_t)tlv[2] << 8);
  if (tlv[0] != 0x02u || piano_awdl_svc_parse(tlv + 3u, vl, r) != 0) return PIANO_AWDL_SVC_SKIP;
  *name_len = piano_awdl_svc_expand(r->name, r->name_len, st->svc_name);
  if (*name_len == 0u) return PIANO_AWDL_SVC_SKIP;
  if (r->rr == PIANO_AWDL_RR_PTR && piano_awdl_svc_has(st->svc_name, *name_len, "ip6", 3u) &&
      piano_awdl_svc_has(st->svc_name, *name_len, "arpa", 4u)) {
    return PIANO_AWDL_SVC_ARPA;
  }
  return PIANO_AWDL_SVC_QUEUED;
}

static inline size_t piano_awdl_svc_target(struct piano_awdl_ioctl_state *st, const uint8_t *in, size_t n,
                                           uint8_t *out, size_t cap) {
  const size_t el = piano_awdl_svc_expand(in, n, st->svc_value);
  return el ? piano_awdl_svc_compress(st->svc_value, el, out, cap) : 0u;
}

static inline size_t piano_awdl_svc_emit(struct piano_awdl_ioctl_state *st, const struct piano_awdl_svc_rec *r,
                                         size_t name_len, uint8_t *out, size_t cap) {
  if (cap < 10u) return 0u;
  const size_t n = piano_awdl_svc_compress(st->svc_name, name_len, out + 5u, cap - 10u);
  if (n == 0u) return 0u;
  uint8_t *rd = out + 10u + n;
  const size_t rd_cap = cap - 10u - n;
  size_t v = 0u;
  if (r->rr == PIANO_AWDL_RR_PTR) {
    v = piano_awdl_svc_target(st, r->value, r->value_len, rd, rd_cap);
  } else if (r->rr == PIANO_AWDL_RR_SRV) {
    if (rd_cap < 6u) return 0u;
    piano_awdl_memcpy(rd, r->value, 6u);
    const size_t t = piano_awdl_svc_target(st, r->value + 6u, r->value_len - 6u, rd + 6u, rd_cap - 6u);
    v = t ? 6u + t : 0u;
  } else if (r->value_len <= rd_cap) {
    piano_awdl_memcpy(rd, r->value, r->value_len);
    v = r->value_len;
  }
  if (v == 0u) return 0u;
  const size_t tl = n + v + 7u;
  out[0] = 0x02u;
  out[1] = (uint8_t)(tl & 0xffu);
  out[2] = (uint8_t)(tl >> 8);
  out[3] = (uint8_t)((n + 1u) & 0xffu);
  out[4] = (uint8_t)((n + 1u) >> 8);
  out[5u + n] = r->rr;
  out[6u + n] = (uint8_t)(v & 0xffu);
  out[7u + n] = (uint8_t)(v >> 8);
  out[8u + n] = 0u;
  out[9u + n] = 0u;
  return 3u + tl;
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_svc_allowed(const uint8_t *name, size_t name_len) {
  static const char kAllow[][28] PIANO_AWDL_DC = {
    "airplay",
    "raop",
    "airdrop",
    "appsvcprepair",
    "applicationservicepairing",
  };
  if (!name || name_len <= 1u) return 0;
  for (size_t i = 0u; i < sizeof(kAllow) / sizeof(kAllow[0]); i++) {
    if (piano_awdl_contains_ci((const char *)name, name_len - 1u, kAllow[i])) return 1;
  }
  return 0;
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_push_service_tlvs(
    struct piano_awdl_ioctl_state *st, const struct piano_awdl_core_ops *ops) {
  if (!st || !ops || !ops->set_service_tlvs) return;
  uint8_t *out = st->service_tlvs_scratch;
  const size_t cap = sizeof(st->service_tlvs_scratch);
  struct piano_awdl_svc_rec r;
  size_t name_len = 0u;

  uint8_t ssth[32];
  piano_awdl_memset(ssth, 0, sizeof(ssth));
  int queued = 0;
  size_t arpa_off = (size_t)-1;
  for (size_t cur = 0u; cur + 3u <= st->service_tlvs_len;) {
    const size_t rl = 3u + ((size_t)st->service_tlvs[cur + 1u] | ((size_t)st->service_tlvs[cur + 2u] << 8));
    if (cur + rl > st->service_tlvs_len) break;
    const int kind = piano_awdl_svc_classify(st, st->service_tlvs + cur, &r, &name_len);
    if (kind == PIANO_AWDL_SVC_ARPA) {
      arpa_off = cur;
    } else if (kind == PIANO_AWDL_SVC_QUEUED) {
      const uint8_t h = piano_awdl_svc_crc8(st->svc_name, name_len);
      ssth[h >> 3] = (uint8_t)(ssth[h >> 3] | (1u << (h & 7u)));
      queued = 1;
    }
    cur += rl;
  }

  uint32_t map = 0u;
  const uint8_t *vals = ssth;
  if (!queued && st->service_params_len >= 12u) {
    piano_awdl_memcpy(&map, st->service_params + 8u, 4u);
    vals = st->service_params + 12u;
  } else {
    for (unsigned i = 0u; i < 32u; i++) {
      if (ssth[i]) map |= 1u << i;
    }
  }
  size_t total = 0u;
  if (queued || arpa_off != (size_t)-1 || map != 0u) {
    size_t nv = 0u;
    for (unsigned i = 0u; i < 32u; i++) {
      if ((map >> i) & 1u) {
        const size_t avail = queued ? 32u : (st->service_params_len > 12u ? st->service_params_len - 12u : 0u);
        out[12u + nv++] = i < avail ? vals[i] : 0u;
      }
    }
    out[0] = 0x06u;
    out[1] = (uint8_t)(9u + nv);
    out[2] = 0u;
    out[3] = 0u;
    out[4] = 0u;
    out[5] = 0u;
    out[6] = (uint8_t)(st->service_sui & 0xffu);
    out[7] = (uint8_t)(st->service_sui >> 8);
    out[8] = (uint8_t)(map & 0xffu);
    out[9] = (uint8_t)((map >> 8) & 0xffu);
    out[10] = (uint8_t)((map >> 16) & 0xffu);
    out[11] = (uint8_t)(map >> 24);
    total = 12u + nv;
  }

  if (arpa_off != (size_t)-1 &&
      piano_awdl_svc_classify(st, st->service_tlvs + arpa_off, &r, &name_len) == PIANO_AWDL_SVC_ARPA &&
      total + 4u < cap) {
    const size_t t = piano_awdl_svc_target(st, r.value, r.value_len, out + total + 4u, cap - total - 4u);
    if (t > 0u) {
      out[total] = 0x10u;
      out[total + 1u] = (uint8_t)((t + 1u) & 0xffu);
      out[total + 2u] = (uint8_t)((t + 1u) >> 8);
      out[total + 3u] = 0x03u;
      total += 4u + t;
    }
  }

  static const uint8_t kPasses[3] PIANO_AWDL_DC = {PIANO_AWDL_RR_PTR, PIANO_AWDL_RR_SRV, PIANO_AWDL_RR_TXT};
  for (unsigned p = 0u; p < 3u; p++) {
    for (size_t cur = 0u; cur + 3u <= st->service_tlvs_len;) {
      const size_t rl = 3u + ((size_t)st->service_tlvs[cur + 1u] | ((size_t)st->service_tlvs[cur + 2u] << 8));
      if (cur + rl > st->service_tlvs_len) break;
      if (piano_awdl_svc_classify(st, st->service_tlvs + cur, &r, &name_len) == PIANO_AWDL_SVC_QUEUED &&
          r.rr == kPasses[p] &&
          piano_awdl_svc_allowed(st->svc_name, name_len)) {
        total += piano_awdl_svc_emit(st, &r, name_len, out + total, cap - total);
      }
      cur += rl;
    }
  }
  (void)ops->set_service_tlvs(ops->ctx, total ? out : NULL, total);
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_service_tlvs_apply(struct piano_awdl_ioctl_state *st,
                                                 const uint8_t *data, size_t data_len,
                                                 int is_delete) {
  if (is_delete && data_len == 0u) {
    st->service_tlvs_len = 0u;
    st->active_service_count = 0u;
    return;
  }
  size_t off = 0u;
  while (off + 3u <= data_len) {
    const uint8_t ttype = data[off];
    const uint16_t tlen = (uint16_t)((uint16_t)data[off + 1u] | ((uint16_t)data[off + 2u] << 8));
    const size_t rec_len = 3u + (size_t)tlen;
    if (off + rec_len > data_len) break;
    const uint8_t *rec = data + off;

    uint8_t *next = st->service_tlvs_scratch;
    const size_t next_cap = sizeof(st->service_tlvs_scratch);
    size_t next_len = 0u;
    size_t cur = 0u;
    while (cur + 3u <= st->service_tlvs_len) {
      const uint16_t clen = (uint16_t)((uint16_t)st->service_tlvs[cur + 1u] |
                                       ((uint16_t)st->service_tlvs[cur + 2u] << 8));
      const size_t crec_len = 3u + (size_t)clen;
      if (cur + crec_len > st->service_tlvs_len) break;
      const int same = (crec_len == rec_len && piano_awdl_memcmp(st->service_tlvs + cur, rec, rec_len) == 0);
      if (!same && next_len + crec_len <= next_cap) {
        piano_awdl_memcpy(next + next_len, st->service_tlvs + cur, crec_len);
        next_len += crec_len;
      }
      cur += crec_len;
    }

    if (!is_delete && (ttype == 0x01u || ttype == 0x02u || ttype == 0x06u)) {
      if (next_len + rec_len <= next_cap) {
        piano_awdl_memcpy(next + next_len, rec, rec_len);
        next_len += rec_len;
      }
    }
    piano_awdl_memcpy(st->service_tlvs, next, next_len);
    st->service_tlvs_len = (uint16_t)next_len;
    off += rec_len;
  }
  st->active_service_count = piano_awdl_count_tlvs(st->service_tlvs, st->service_tlvs_len);
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_refresh_country(struct piano_awdl_ioctl_state *st,
                                              const struct piano_awdl_core_ops *ops,
                                              char out_cc[3]) {
  char cc[3] = { st->country_code[0], st->country_code[1], '\0' };
  if (!st->country_explicit && ops && ops->country_get) {
    char live[3] = { 'X', 'X', '\0' };
    ops->country_get(ops->ctx, live);
    if (piano_awdl_cc_is_alpha2(live) && (live[0] != cc[0] || live[1] != cc[1])) {
      st->country_code[0] = live[0];
      st->country_code[1] = live[1];
      st->country_code[2] = '\0';
      cc[0] = live[0];
      cc[1] = live[1];
      uint32_t m = st->master_chan, s = st->sec_master_chan;
      uint8_t seq[16];
      piano_awdl_country_defaults(cc, &m, &s, seq, NULL);
      if (!st->custom_master_chan) {
        st->master_chan = m;
        st->sec_master_chan = s;
      }
      if (!st->custom_chanseq) piano_awdl_memcpy(st->chanseq, seq, sizeof(seq));
    }
  }
  if (!piano_awdl_cc_is_alpha2(cc)) {
    cc[0] = 'X';
    cc[1] = 'X';
    cc[2] = '\0';
  }
  if (out_cc) {
    out_cc[0] = cc[0];
    out_cc[1] = cc[1];
    out_cc[2] = '\0';
  }
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_handle_sleep(struct piano_awdl_ioctl_state *st,
                                           const struct piano_awdl_core_ops *ops) {
  if (!st || !ops) return;
  if (!st->sleeping) st->power_before_sleep = st->power_on;
  st->sleeping = 1u;
  st->power_on = 0u;
  st->sync_enabled = 0u;
  st->sync_requested = 0u;
  st->oper_mode = PIANO_AWDL_OPER_MODE_AUTO;
  piano_awdl_clear_traffic_and_services(st, ops, 1, 0);
  st->sleep_acks++;
  if (ops->sleep_quiesce) ops->sleep_quiesce(ops->ctx);
  if (ops->wake_worker) ops->wake_worker(ops->ctx);
  if (ops->set_link) ops->set_link(ops->ctx, 0);
  if (ops->post_event) {
    uint32_t avail = 0u;
    ops->post_event(ops->ctx, PIANO_A80211_EV_POWER_CHANGED, NULL, 0u);
    ops->post_event(ops->ctx, PIANO_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
}

static inline int piano_awdl_want_active(const struct piano_awdl_ioctl_state *st) {
  if (!st->power_on || st->sleeping || st->oper_mode == PIANO_AWDL_OPER_MODE_SUSPENDED) {
    return 0;
  }
  if (st->sync_requested ||
      st->explicit_awdl_active > 0u ||
      st->active_service_count > 0u ||
      st->userspace_service_count > 0u) {
    return 1;
  }
  if (st->infra_airplay_active > 0u) {
    return 0;
  }
  return (st->peer_traffic_active > 0u || st->active_advertiser_count > 0u) ? 1 : 0;
}

static inline PIANO_AWDL_NOINLINE void piano_awdl_sync_hardware(struct piano_awdl_ioctl_state *st,
                                            const struct piano_awdl_core_ops *ops) {
  const int want = piano_awdl_want_active(st);
  if ((uint8_t)want == st->sync_enabled) {
    if (want && ops->wake_worker) ops->wake_worker(ops->ctx);
    return;
  }
  st->sync_enabled = (uint8_t)want;
  const uint32_t drv_mode = want ? 1u : 0u;
  if (ops->configure) ops->configure(ops->ctx, want, drv_mode, st->mac);
  if (want && (st->service_tlvs_len > 0u || st->service_params_len >= 12u)) {
    piano_awdl_push_service_tlvs(st, ops);
  }
  if (ops->wake_worker) ops->wake_worker(ops->ctx);
  if (ops->set_link) ops->set_link(ops->ctx, want);
  if (ops->post_event) {
    uint32_t ev = want ? 2u : 0u;
    ops->post_event(ops->ctx, PIANO_A80211_EV_AWDL_SYNC_STATE, &ev, sizeof(ev));
  }
}

static inline void piano_awdl_handle_wake(struct piano_awdl_ioctl_state *st,
                                          const struct piano_awdl_core_ops *ops) {
  if (!st || !ops) return;
  st->sleeping = 0u;
  if (st->power_before_sleep) st->power_on = 1u;
  if (ops->post_event) {
    uint32_t avail = 1u;
    ops->post_event(ops->ctx, PIANO_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
  piano_awdl_sync_hardware(st, ops);
}

static inline void piano_awdl_handle_radio_power(struct piano_awdl_ioctl_state *st,
                                                 const struct piano_awdl_core_ops *ops,
                                                 int on) {
  if (!st || !ops) return;
  if (!on) {
    piano_awdl_handle_sleep(st, ops);
    st->power_before_sleep = 0u;
    return;
  }
  st->sleeping = 0u;
  st->power_on = 1u;
  st->power_before_sleep = 1u;
  if (ops->post_event) {
    uint32_t avail = 1u;
    ops->post_event(ops->ctx, PIANO_A80211_EV_POWER_CHANGED, NULL, 0u);
    ops->post_event(ops->ctx, PIANO_A80211_EV_DRIVER_AVAILABLE, &avail, sizeof(avail));
  }
  piano_awdl_sync_hardware(st, ops);
}

static inline uint32_t piano_awdl_default_tx_freq(const struct piano_awdl_ioctl_state *st) {
  uint32_t f = piano_awdl_chan_to_freq_mhz((uint8_t)st->master_chan);
  if (!f) f = piano_awdl_chan_to_freq_mhz((uint8_t)st->sec_master_chan);
  return f ? f : 2437u;
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_try_tx_oob_payload(
    const struct piano_awdl_ioctl_state *st,
    const struct piano_awdl_core_ops *ops,
    const uint8_t *buf, size_t len) {
  static const uint8_t kBcast[6] PIANO_AWDL_DC = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
  if (!buf || len < 16u || !ops || !ops->tx_action) return 0;
  size_t scan_limit = len > 16u ? (len - 16u) : 0u;
  if (scan_limit > 64u) scan_limit = 64u;
  for (size_t pos = 0u; pos <= scan_limit; pos++) {
    if (buf[pos] == 0x7fu && buf[pos + 1u] == 0x00u &&
        buf[pos + 2u] == 0x17u && buf[pos + 3u] == 0xf2u &&
        buf[pos + 4u] == 0x08u && buf[pos + 5u] != 0x00u) {
      const uint8_t *dst = kBcast;
      uint32_t freq = piano_awdl_default_tx_freq(st);
      if (pos >= 10u && !piano_awdl_is_zero_mac(buf + 4u)) {
        dst = buf + 4u;
      }
      if (pos >= 22u) {
        const uint16_t ch = (uint16_t)((uint16_t)buf[20u] | ((uint16_t)buf[21u] << 8));
        if (ch <= 255u) {
          const uint16_t f = piano_awdl_chan_to_freq_mhz((uint8_t)ch);
          if (f) freq = f;
        }
      }
      (void)ops->tx_action(ops->ctx, dst, freq, buf + pos, len - pos);
      return 1;
    }
  }
  return 0;
}

static inline PIANO_AWDL_NOINLINE int piano_awdl_handle_ioctl(struct piano_awdl_ioctl_state *st,
                                          const struct piano_awdl_core_ops *ops,
                                          const struct piano_awdl_errnos *err,
                                          int is_set, int32_t req_type,
                                          int32_t *req_val, uint32_t *req_len,
                                          uint8_t *buf, uint32_t buf_cap) {
  if (!st || !ops || !err || !req_val || !req_len) return 22;

  if (piano_awdl_is_nan_ioctl(req_type)) {
    st->nan_rejects++;
    return err->err_opnotsupp;
  }
  if (req_type == PIANO_A80211_LLW_IF_CREATE) {
    return err->err_opnotsupp;
  }

  struct piano_awdl_status *hw = &st->hw_scratch;
  piano_awdl_memset(hw, 0, sizeof(*hw));
  if (ops->status_get) ops->status_get(ops->ctx, hw);

  uint32_t len = *req_len;
  if (len > buf_cap) len = buf_cap;

  if (is_set) {
    if (req_type >= 300) {
      static const uint16_t kSetHighNoop[] PIANO_AWDL_DC = {
        PIANO_A80211_DISPLAY_STATE, PIANO_A80211_P2P_COEX_PROTECTION,
        PIANO_A80211_AWDL_PEER_SVC_NOTIFY,
        PIANO_A80211_AWDL_PEER_PARAMS, PIANO_A80211_AWDL_CONFIG,
        PIANO_A80211_AWDL_GATEWAY_MAC, PIANO_A80211_WOW_LPAS_CONFIG,
        PIANO_A80211_AWDL_DYNAMIC_SDB, PIANO_A80211_HAS_BATTERY,
        PIANO_A80211_POWER_STATUS, PIANO_A80211_P2P_STATE,
      };
      if (req_type == PIANO_A80211_AWDL_PEER_PRESENCE) {
        if (!buf || len != PIANO_AWDL_PPP_DONE_BYTES) return err->err_inval;
        if (ops->presence_done) ops->presence_done(ops->ctx, buf + 4u);
        return 0;
      }
      if (req_type == PIANO_A80211_AWDL_OOB_SEC_PAYLOAD) {
        if (buf && len > 0u) (void)piano_awdl_try_tx_oob_payload(st, ops, buf, len);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
        return 0;
      }
      if (req_type == PIANO_A80211_USERSPACE_P2P_OPTIONS) {
        if (!buf || len < 16u) return err->err_inval;
        piano_awdl_memcpy(&st->p2p_options_flags, buf + 8u, 8u);
        return 0;
      }
      if (req_type == PIANO_A80211_AWDL_UPDATE_SVC_COUNT) {
        uint32_t cnt = (uint32_t)(*req_val);
        if (buf && len >= 8u) piano_awdl_memcpy(&cnt, buf + 4u, 4u);
        else if (buf && len >= 4u) piano_awdl_memcpy(&cnt, buf, 4u);
        st->userspace_service_count = cnt;
        piano_awdl_sync_hardware(st, ops);
        return 0;
      }
      if (req_type == PIANO_A80211_AWDL_MI_BITMAP) {
        if (!buf || len < 8u) return err->err_inval;
        piano_awdl_memcpy(&st->mi_bitmap, buf + 4u, 4u);
        return 0;
      }
      if (req_type == PIANO_A80211_AWDL_MAC_IN_USE) {
        uint32_t v = (*req_val != 0) ? 1u : 0u;
        if (buf && len >= 8u) piano_awdl_memcpy(&v, buf + 4u, 4u);
        else if (buf && len >= 4u) piano_awdl_memcpy(&v, buf, 4u);
        st->mac_in_use = (uint8_t)(v != 0u);
        return 0;
      }
      if (req_type == PIANO_A80211_VIRTUAL_IF_STATE) {
        if (!buf || len != PIANO_AWDL_VIRTUAL_IF_STATE_BYTES) return err->err_inval;
        return 0;
      }
      if (piano_awdl_in_u16_list(req_type, kSetHighNoop, sizeof(kSetHighNoop) / sizeof(kSetHighNoop[0]))) {
        return 0;
      }
      st->unknown_ioctls++;
      return err->err_opnotsupp;
    }
    switch (req_type) {
    case PIANO_A80211_POWER: {
      uint32_t on = (*req_val != 0) ? 1u : 0u;
      if (buf && len >= 12u) {
        uint32_t w2 = 0u;
        piano_awdl_memcpy(&w2, buf + 8u, 4u);
        on = (w2 != 0u) ? 1u : 0u;
      }
      piano_awdl_handle_radio_power(st, ops, (int)on);
      return 0;
    }
    case PIANO_A80211_COUNTRY_CODE: {
      if (!buf || len < 2u) return err->err_inval;
      char c0 = (char)buf[0], c1 = (char)buf[1];
      if (c0 >= 'a' && c0 <= 'z') c0 = (char)(c0 - ('a' - 'A'));
      if (c1 >= 'a' && c1 <= 'z') c1 = (char)(c1 - ('a' - 'A'));
      char cc[3] = { c0, c1, '\0' };
      if (!piano_awdl_cc_is_alpha2(cc)) return err->err_inval;
      st->country_code[0] = cc[0];
      st->country_code[1] = cc[1];
      st->country_code[2] = '\0';
      st->country_explicit = 1u;
      uint16_t freqs[16];
      uint32_t m = st->master_chan, s = st->sec_master_chan;
      uint8_t seq[16];
      piano_awdl_country_defaults(cc, &m, &s, seq, freqs);
      if (!st->custom_master_chan) {
        st->master_chan = m;
        st->sec_master_chan = s;
      }
      if (!st->custom_chanseq) {
        piano_awdl_memcpy(st->chanseq, seq, sizeof(seq));
        if (ops->set_chanseq) (void)ops->set_chanseq(ops->ctx, freqs, 16u);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
      }
      if (ops->post_event) ops->post_event(ops->ctx, PIANO_A80211_EV_COUNTRY_CODE, cc, 3u);
      return 0;
    }
    case PIANO_A80211_VIRTUAL_IF_CREATE: {
      uint32_t role = (uint32_t)(*req_val);
      if (buf && len >= 16u) piano_awdl_memcpy(&role, buf + 12u, 4u);
      return (role == PIANO_AWDL_VIRT_ROLE_AWDL) ? 0 : err->err_opnotsupp;
    }
    case PIANO_A80211_VIRTUAL_IF_DELETE:
      return 0;
    case PIANO_A80211_AWDL_OPER_MODE: {
      uint32_t mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&mode, buf + 4u, 4u);
      else if (buf && len >= 4u) piano_awdl_memcpy(&mode, buf, 4u);
      if (mode > PIANO_AWDL_OPER_MODE_SUSPENDED) return err->err_inval;
      st->oper_mode = mode;
      piano_awdl_sync_hardware(st, ops);
      return 0;
    }
    case PIANO_A80211_AWDL_SYNC_ENABLED: {
      uint32_t en = (*req_val != 0) ? 1u : 0u;
      if (buf && len >= 12u) piano_awdl_memcpy(&en, buf + 8u, 4u);
      else if (buf && len >= 8u) piano_awdl_memcpy(&en, buf + 4u, 4u);
      else if (buf && len >= 4u) piano_awdl_memcpy(&en, buf, 4u);
      if (en != 0u) {
        st->sync_requested = 1u;
      } else {
        st->sync_requested = 0u;
        piano_awdl_clear_traffic_and_services(st, ops, 1, 1);
      }
      piano_awdl_sync_hardware(st, ops);
      return 0;
    }
    case PIANO_A80211_AWDL_SYNC_CHANSEQ: {
      if (!buf || len < 4u) return err->err_inval;
      uint16_t freqs[16];
      uint8_t chans[16];
      piano_awdl_memset(freqs, 0, sizeof(freqs));
      piano_awdl_memset(chans, 0, sizeof(chans));
      size_t count = 0u;
      uint32_t ver = 0u;
      piano_awdl_memcpy(&ver, buf, 4u);
      if (len >= 24u && ver == 1u && buf[5] >= 1u && buf[5] <= 32u &&
          (12u + (uint32_t)buf[5] * 12u) <= len) {
        size_t c = buf[5];
        if (c > 16u) c = 16u;
        for (size_t i = 0u; i < c; i++) {
          uint32_t ch = 0u, flags = 0u;
          piano_awdl_memcpy(&ch, buf + 12u + i * 12u + 4u, 4u);
          piano_awdl_memcpy(&flags, buf + 12u + i * 12u + 8u, 4u);
          uint16_t f = 0u;
          if (flags != 0u) f = (uint16_t)piano_awdl_channel_mhz(ch, flags);
          if (!f && ch <= 255u) f = piano_awdl_chan_to_freq_mhz((uint8_t)ch);
          freqs[i] = f;
          chans[i] = f ? (uint8_t)piano_awdl_channel_number(f) : 0u;
        }
        count = c;
      } else if (len >= 16u && len < 24u) {
        for (size_t i = 0u; i < 16u; i++) {
          freqs[i] = piano_awdl_chan_to_freq_mhz(buf[i]);
          chans[i] = freqs[i] ? buf[i] : 0u;
        }
        count = 16u;
      } else if (len >= 24u) {
        uint32_t c = 0u;
        piano_awdl_memcpy(&c, buf + 4u, 4u);
        if (c == 0u || c > 16u) c = 16u;
        for (size_t i = 0u; i < c && (8u + i) < len; i++) {
          freqs[i] = piano_awdl_chan_to_freq_mhz(buf[8u + i]);
          chans[i] = freqs[i] ? buf[8u + i] : 0u;
        }
        count = c;
      } else {
        for (size_t i = 0u; i < len; i++) {
          freqs[i] = piano_awdl_chan_to_freq_mhz(buf[i]);
          chans[i] = freqs[i] ? buf[i] : 0u;
        }
        count = len;
      }
      int has_any = 0;
      for (size_t i = 0u; i < count; i++) {
        if (freqs[i] != 0u) { has_any = 1; break; }
      }
      if (count > 0u && has_any) {
        piano_awdl_memcpy(st->chanseq, chans, sizeof(st->chanseq));
        st->custom_chanseq = 1u;
        if (ops->set_chanseq) {
          const int rc = ops->set_chanseq(ops->ctx, freqs, count);
          if (rc < 0) return err->err_inval;
          if (ops->wake_worker) ops->wake_worker(ops->ctx);
        }
        if (ops->post_event) ops->post_event(ops->ctx, PIANO_A80211_EV_AWDL_CHAN_SEQ, NULL, 0u);
      }
      return 0;
    }
    case PIANO_A80211_AWDL_PEER_TRAFFIC: {
      if (!buf || len < PIANO_AWDL_PEER_TRAFFIC_ACTIVE_OFF + 4u) return err->err_inval;
      const size_t take = len < sizeof(st->peer_traffic_blob) ? len : sizeof(st->peer_traffic_blob);
      piano_awdl_memcpy(st->peer_traffic_blob, buf, take);
      st->peer_traffic_len = (uint16_t)take;

      uint32_t uid_len = 0u, active = 0u;
      uint8_t peer_mac[6];
      piano_awdl_memcpy(peer_mac, buf + PIANO_AWDL_PEER_TRAFFIC_ADDR_OFF, 6u);
      piano_awdl_memcpy(&uid_len, buf + PIANO_AWDL_PEER_TRAFFIC_UID_LEN_OFF, 4u);
      piano_awdl_memcpy(&active, buf + PIANO_AWDL_PEER_TRAFFIC_ACTIVE_OFF, 4u);
      if (uid_len > 128u) return err->err_inval;
      const char *uid = (const char *)(buf + PIANO_AWDL_PEER_TRAFFIC_UID_OFF);
      if (uid_len == 0u) {
        while (uid_len < 128u && uid[uid_len] != '\0') uid_len++;
      }
      piano_awdl_traffic_update(st, uid, uid_len, peer_mac, active != 0u ? 1 : 0);
      piano_awdl_sync_hardware(st, ops);
      return 0;
    }
    case PIANO_A80211_AWDL_SERVICE_PARAMS: {
      if (!buf || len < 4u) return err->err_inval;
      const size_t take = len < sizeof(st->service_params) ? len : sizeof(st->service_params);
      piano_awdl_memcpy(st->service_params, buf, take);
      st->service_params_len = (uint16_t)take;
      if (take >= 6u) st->service_sui = (uint16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
      piano_awdl_push_service_tlvs(st, ops);
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case PIANO_A80211_AWDL_PEER_SVC_REQ: {
      if (!buf || len < PIANO_AWDL_PEER_SVC_REQ_HDR_BYTES) return err->err_inval;
      uint16_t data_len = 0u;
      piano_awdl_memcpy(&data_len, buf + 16u, 2u);
      if ((uint32_t)PIANO_AWDL_PEER_SVC_REQ_HDR_BYTES + (uint32_t)data_len > len) {
        return err->err_inval;
      }
      const uint8_t *peer = buf + 4u;
      const int is_delete = (buf[10u] != 0u);
      const uint8_t *tlv_data = buf + PIANO_AWDL_PEER_SVC_REQ_HDR_BYTES;
      const int is_local = piano_awdl_is_zero_mac(peer);

      if (is_local || is_delete) {
        piano_awdl_service_tlvs_apply(st, tlv_data, data_len, is_delete);
        int has_response = (is_delete && data_len == 0u);
        for (size_t o = 0u; o + 3u <= data_len;) {
          if (tlv_data[o] == 0x02u) has_response = 1;
          o += 3u + ((size_t)tlv_data[o + 1u] | ((size_t)tlv_data[o + 2u] << 8));
        }
        if (has_response) st->service_sui++;
        piano_awdl_push_service_tlvs(st, ops);
      }
      piano_awdl_sync_hardware(st, ops);

      if (!is_delete && !is_local && data_len >= 3u &&
          (size_t)data_len <= sizeof(st->service_tlvs_scratch) - 16u && ops->tx_action) {
        uint8_t *af = st->service_tlvs_scratch;
        piano_awdl_memset(af, 0, 16u);
        af[0] = 0x7fu; af[1] = 0x00u; af[2] = 0x17u; af[3] = 0xf2u;
        af[4] = 0x08u; af[5] = 0x10u; af[6] = 0x03u; af[7] = 0x00u;
        piano_awdl_memcpy(af + 16u, tlv_data, data_len);
        (void)ops->tx_action(ops->ctx, peer, 0u, af, 16u + (size_t)data_len);
        if (ops->wake_worker) ops->wake_worker(ops->ctx);
      }
      return 0;
    }
    case PIANO_A80211_AWDL_ADVERTISERS: {
      if (!buf || len != PIANO_AWDL_ADVERTISER_BYTES) return err->err_inval;
      const uint8_t *addr = buf + 38u;
      if (piano_awdl_is_zero_mac(addr)) {
        piano_awdl_memset(st->advertisers, 0, sizeof(st->advertisers));
        piano_awdl_memset(st->advertiser_used, 0, sizeof(st->advertiser_used));
        st->active_advertiser_count = 0u;
      } else {
        int found = -1, free_slot = -1;
        for (size_t i = 0u; i < PIANO_AWDL_ADVERTISERS_MAX; i++) {
          if (st->advertiser_used[i] && piano_awdl_memcmp(st->advertisers[i], addr, 6u) == 0) {
            found = (int)i;
            break;
          }
          if (!st->advertiser_used[i] && free_slot < 0) free_slot = (int)i;
        }
        const int slot = (found >= 0) ? found : (free_slot >= 0 ? free_slot : 0);
        piano_awdl_memcpy(st->advertisers[slot], addr, 6u);
        st->advertiser_used[slot] = 1u;
        uint32_t cnt = 0u;
        for (size_t i = 0u; i < PIANO_AWDL_ADVERTISERS_MAX; i++) {
          if (st->advertiser_used[i]) cnt++;
        }
        st->active_advertiser_count = cnt;
      }
      piano_awdl_sync_hardware(st, ops);
      return 0;
    }
    case PIANO_A80211_AWDL_OOB_REQ:
    case PIANO_A80211_AWDL_OOB_AUTO_REQ: {
      if (buf && len > 0u) (void)piano_awdl_try_tx_oob_payload(st, ops, buf, len);
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case PIANO_A80211_AWDL_SYNC_TEMPLATE: {
      if (buf && len > 0u) {
        const size_t take = len < sizeof(st->sync_template) ? len : sizeof(st->sync_template);
        piano_awdl_memcpy(st->sync_template, buf, take);
        st->sync_template_len = (uint16_t)take;
        if (st->active_service_count == 0u && ops->set_service_tlvs) {
          uint8_t *extracted = st->service_tlvs_scratch;
          const size_t ext_cap = sizeof(st->service_tlvs_scratch);
          size_t ext_len = 0u;
          size_t off = 0u;
          if (take >= 16u && buf[0] == 0x7fu && buf[1] == 0x00u &&
              buf[2] == 0x17u && buf[3] == 0xf2u && buf[4] == 0x08u) {
            off = 16u;
          }
          while (off + 3u <= take) {
            const uint8_t tt = buf[off];
            const uint16_t tl = (uint16_t)((uint16_t)buf[off + 1u] | ((uint16_t)buf[off + 2u] << 8));
            const size_t rl = 3u + (size_t)tl;
            if (off + rl > take) break;
            if ((tt == 0x01u || tt == 0x02u || tt == 0x06u) && ext_len + rl <= ext_cap) {
              piano_awdl_memcpy(extracted + ext_len, buf + off, rl);
              ext_len += rl;
            }
            off += rl;
          }
          if (ext_len > 0u) (void)ops->set_service_tlvs(ops->ctx, extracted, ext_len);
        }
      }
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case PIANO_A80211_AWDL_SERVICES: {
      if (buf && len >= 16u && len <= 1500u) (void)piano_awdl_try_tx_oob_payload(st, ops, buf, len);
      if (ops->wake_worker) ops->wake_worker(ops->ctx);
      return 0;
    }
    case PIANO_A80211_AWDL_ELECTION_ID:
      st->election_id = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->election_id, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_ELECTION_METRIC:
      st->election_metric = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->election_metric, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_GUARD_TIME:
      st->guard_time = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->guard_time, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_PRESENCE_MODE:
      st->presence_mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->presence_mode, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_STRATEGY:
      st->strategy = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->strategy, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_MASTER_CHAN:
      st->master_chan = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->master_chan, buf + 4u, 4u);
      st->custom_master_chan = 1u;
      return 0;
    case PIANO_A80211_AWDL_SEC_MASTER_CHAN:
      st->sec_master_chan = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->sec_master_chan, buf + 4u, 4u);
      st->custom_master_chan = 1u;
      return 0;
    case PIANO_A80211_AWDL_PREF_CHANNELS:
      if (buf && len >= 12u) {
        piano_awdl_memcpy(&st->master_chan, buf + 4u, 4u);
        piano_awdl_memcpy(&st->sec_master_chan, buf + 8u, 4u);
        st->custom_master_chan = 1u;
      }
      return 0;
    case PIANO_A80211_AWDL_SOCIAL_SLOTS:
      st->social_slots = (uint32_t)(*req_val) & 0xffu;
      if (buf && len >= 5u) st->social_slots = buf[4];
      return 0;
    case PIANO_A80211_AWDL_BTLE_STATE:
      st->btle_state = (uint8_t)((*req_val != 0) ? 1u : 0u);
      if (buf && len >= 8u) { uint32_t v = 0u; piano_awdl_memcpy(&v, buf + 4u, 4u); st->btle_state = (uint8_t)(v != 0u); }
      return 0;
    case PIANO_A80211_AWDL_AF_TX_MODE:
      st->af_tx_mode = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->af_tx_mode, buf + 4u, 4u);
      return 0;
    case PIANO_A80211_AWDL_ENCRYPTION_TYPE:
      st->encryption_type = (uint32_t)(*req_val);
      if (buf && len >= 8u) piano_awdl_memcpy(&st->encryption_type, buf + 4u, 4u);
      return 0;
    default: {
      static const uint16_t kSetLowNoop[] PIANO_AWDL_DC = {
        PIANO_A80211_CHANNEL, PIANO_A80211_AWDL_SYNC_PARAMS,
        PIANO_A80211_AWDL_EXT_SM_PARAMS, PIANO_A80211_AWDL_CONT_ELECTION,
        PIANO_A80211_AWDL_BSSID, PIANO_A80211_AWDL_AW_AP_ALIGN,
        PIANO_A80211_AWDL_ELECTION_RSSI_THRESH, PIANO_A80211_AWDL_ELECTION_PARAMS,
        PIANO_A80211_GET_DEBUG_INFO, PIANO_A80211_RESET_CHIP,
      };
      if (piano_awdl_in_u16_list(req_type, kSetLowNoop, sizeof(kSetLowNoop) / sizeof(kSetLowNoop[0]))) {
        return 0;
      }
      st->unknown_ioctls++;
      return err->err_opnotsupp;
    }
    }
  }

  /* ---- GET requests ---- */
  if (req_type >= 300) {
    static const uint16_t kGetHighStub[] PIANO_AWDL_DC = {
      PIANO_A80211_AWDL_LOW_LATENCY_STATS, PIANO_A80211_LOW_LATENCY_STATS,
      PIANO_A80211_AWDL_PEER_PRESENCE, PIANO_A80211_AWDL_CONFIG,
      PIANO_A80211_AWDL_GATEWAY_MAC, PIANO_A80211_AWDL_CHAN_MAP,
      PIANO_A80211_WOW_LPAS_CONFIG, PIANO_A80211_AWDL_DYNAMIC_SDB,
      PIANO_A80211_P2P_DEVICE_CAP, PIANO_A80211_P2P_STATE,
    };
    if (req_type == PIANO_A80211_USERSPACE_P2P_OPTIONS) {
      if (!buf || len < 16u) return err->err_inval;
      const uint32_t ver = 1u, pad = 0u;
      piano_awdl_memcpy(buf, &ver, 4u);
      piano_awdl_memcpy(buf + 4u, &pad, 4u);
      piano_awdl_memcpy(buf + 8u, &st->p2p_options_flags, 8u);
      *req_len = 16u;
      return 0;
    }
    if (req_type == PIANO_A80211_AWDL_MI_BITMAP) {
      if (!buf || len < 8u) return err->err_inval;
      const uint32_t w[2] = { 1u, st->mi_bitmap };
      piano_awdl_memcpy(buf, w, sizeof(w));
      *req_len = 8u;
      return 0;
    }
    if (req_type == PIANO_A80211_AWDL_UPDATE_SVC_COUNT || req_type == PIANO_A80211_AWDL_MAC_IN_USE) {
      const uint32_t v = (req_type == PIANO_A80211_AWDL_UPDATE_SVC_COUNT) ? st->userspace_service_count : st->mac_in_use;
      if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
      const uint32_t w[2] = { 1u, v };
      const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
      piano_awdl_memcpy(buf, w, n);
      *req_len = n;
      return 0;
    }
    if (req_type == PIANO_A80211_AWDL_VHT_CAP) {
      if (!buf || len < 8u) return err->err_inval;
      const uint32_t n = len < 40u ? len : 40u;
      piano_awdl_memset(buf, 0, n);
      const uint32_t w[2] = { 1u, 0x038001b2u };
      piano_awdl_memcpy(buf, w, sizeof(w));
      *req_len = n;
      return 0;
    }
    if (piano_awdl_in_u16_list(req_type, kGetHighStub, sizeof(kGetHighStub) / sizeof(kGetHighStub[0]))) {
      if (!buf || len == 0u) { *req_val = 0; return 0; }
      piano_awdl_memset(buf, 0, len);
      if (len >= 4u) { const uint32_t ver = 1u; piano_awdl_memcpy(buf, &ver, 4u); }
      *req_len = len;
      return 0;
    }
    st->unknown_ioctls++;
    return err->err_opnotsupp;
  }

  switch (req_type) {
  case PIANO_A80211_SSID:
    *req_len = 0u;
    return 0;
  case PIANO_A80211_POWER: {
    const uint32_t w[6] = { 1u, 1u, (uint32_t)(st->power_on && !st->sleeping ? 1u : 0u), 0u, 0u, 0u };
    if (!buf || len == 0u) { *req_val = (int32_t)w[2]; return 0; }
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_STATE: {
    const uint32_t v = (st->power_on && !st->sleeping &&
                        st->oper_mode != PIANO_AWDL_OPER_MODE_SUSPENDED &&
                        (st->sync_enabled || hw->enabled)) ? 4u : 0u;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t w[2] = { 1u, v };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_OP_MODE: {
    const uint32_t v = 0x80u; /* APPLE80211_M_AWDL */
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t w[2] = { 1u, v };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_PHY_MODE: {
    const uint32_t w[3] = { 1u, PIANO_APPLE80211_SUPPORTED_MODES, PIANO_APPLE80211_MODE_11AC };
    if (!buf || len == 0u) { *req_val = (int32_t)w[2]; return 0; }
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_RSSI: {
    uint32_t w[13];
    w[0] = 1u; w[1] = 1u; w[2] = 0u;
    const uint32_t rssi = (uint32_t)(int32_t)(hw->peer_count > 0u ? hw->peers[0].rssi_dbm : -50);
    for (size_t i = 3u; i < 13u; i++) w[i] = rssi;
    if (!buf || len == 0u) { *req_val = (int32_t)rssi; return 0; }
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_CARD_CAPS: {
    if (!buf || len == 0u) return err->err_inval;
    uint8_t caps[PIANO_AWDL_CAPS_BYTES];
    piano_awdl_caps_fill(caps);
    const uint32_t n = len < PIANO_AWDL_CAPS_BYTES ? len : PIANO_AWDL_CAPS_BYTES;
    piano_awdl_memcpy(buf, caps, n);
    *req_len = PIANO_AWDL_CAPS_BYTES;
    return 0;
  }
  case PIANO_A80211_VIRTUAL_IF_ROLE: {
    *req_val = (int32_t)PIANO_AWDL_VIRT_ROLE_AWDL;
    if (buf && len >= 4u) {
      const uint32_t role = PIANO_AWDL_VIRT_ROLE_AWDL;
      piano_awdl_memcpy(buf, &role, 4u);
      *req_len = 4u;
    }
    return 0;
  }
  case PIANO_A80211_VIRTUAL_IF_PARENT: {
    if (!buf || len < 4u) return err->err_inval;
    const char *parent = (st->parent_ifname[0] != '\0') ? st->parent_ifname : "en0";
    size_t plen = 0u;
    while (plen < sizeof(st->parent_ifname) - 1u && parent[plen] != '\0') plen++;
    const uint32_t n = len < 16u ? len : 16u;
    piano_awdl_memset(buf, 0, n);
    const uint32_t copy = (plen + 1u) < (size_t)n ? (uint32_t)(plen + 1u) : (n - 1u);
    if (copy > 0u) piano_awdl_memcpy(buf, parent, copy);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_CHANNEL: {
    if (!buf || len < 16u) return err->err_inval;
    piano_awdl_refresh_country(st, ops, NULL);
    uint32_t freq = hw->current_freq_mhz ? hw->current_freq_mhz : piano_awdl_chan_to_freq_mhz((uint8_t)st->master_chan);
    if (!freq) freq = 5745u;
    const uint32_t ver = 1u;
    struct piano_awdl_channel ch;
    ch.version = 1u;
    ch.channel = piano_awdl_channel_number(freq);
    ch.flags = piano_awdl_channel_flags(freq);
    piano_awdl_memcpy(buf, &ver, 4u);
    piano_awdl_memcpy(buf + 4u, &ch, sizeof(ch));
    *req_len = 16u;
    return 0;
  }
  case PIANO_A80211_SUPPORTED_CHANNELS:
  case PIANO_A80211_HW_SUPPORTED_CHANS: {
    if (!buf || len < 8u) return err->err_inval;
    static const uint16_t kAwdlFreqs[] PIANO_AWDL_DC = {
      2437u, 5180u, 5200u, 5220u, 5240u, 5745u, 5765u, 5785u, 5805u, 5825u
    };
    const uint32_t max_entries = (len - 8u) / (uint32_t)sizeof(struct piano_awdl_channel);
    uint32_t count = (uint32_t)(sizeof(kAwdlFreqs) / sizeof(kAwdlFreqs[0]));
    if (count > max_entries) count = max_entries;
    const uint32_t hdr[2] = { 1u, count };
    piano_awdl_memcpy(buf, hdr, 8u);
    for (uint32_t i = 0u; i < count; i++) {
      struct piano_awdl_channel ch;
      ch.version = 1u;
      ch.channel = piano_awdl_channel_number(kAwdlFreqs[i]);
      ch.flags = piano_awdl_channel_flags(kAwdlFreqs[i]) | PIANO_APPLE80211_C_FLAG_ACTIVE;
      piano_awdl_memcpy(buf + 8u + i * sizeof(ch), &ch, sizeof(ch));
    }
    *req_len = 8u + count * (uint32_t)sizeof(struct piano_awdl_channel);
    return 0;
  }
  case PIANO_A80211_CHANNELS_INFO: {
    if (!buf || len < 16u) return err->err_inval;
    const uint32_t hdr[4] = { 1u, 0u, 0u, 0u };
    piano_awdl_memcpy(buf, hdr, sizeof(hdr));
    *req_len = sizeof(hdr);
    return 0;
  }
  case PIANO_A80211_DRIVER_VERSION:
  case PIANO_A80211_HARDWARE_VERSION: {
    static const char kDrvVer[] PIANO_AWDL_DC = "PianoWifi-AWDL 1";
    static const char kHwVer[]  PIANO_AWDL_DC = "WCN7860";
    if (!buf || len == 0u) return err->err_inval;
    const char *s = (req_type == PIANO_A80211_DRIVER_VERSION) ? kDrvVer : kHwVer;
    const size_t slen = piano_awdl_strlen(s) + 1u;
    piano_awdl_memset(buf, 0, len);
    const size_t copy = slen < len ? slen : len - 1u;
    piano_awdl_memcpy(buf, s, copy);
    *req_len = (uint32_t)slen;
    return 0;
  }
  case PIANO_A80211_COUNTRY_CODE: {
    if (!buf || len < 2u) return err->err_inval;
    char cc[3];
    piano_awdl_refresh_country(st, ops, cc);
    const uint32_t n = len < 3u ? len : 3u;
    piano_awdl_memcpy(buf, cc, n);
    *req_len = 3u;
    return 0;
  }
  case PIANO_A80211_BSSID: {
    if (!buf || len < 6u) return err->err_inval;
    piano_awdl_memcpy(buf, kPianoAwdlBssid, 6u);
    *req_len = 6u;
    return 0;
  }
  case PIANO_A80211_AWDL_BSSID: {
    if (!buf || len < 10u) return err->err_inval;
    const uint32_t ver = 1u;
    const uint32_t n = len < 12u ? len : 12u;
    piano_awdl_memset(buf, 0, n);
    piano_awdl_memcpy(buf, &ver, 4u);
    piano_awdl_memcpy(buf + 4u, kPianoAwdlBssid, 6u);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_OPER_MODE: {
    const uint32_t v = st->oper_mode;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t w[2] = { 1u, v };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_SYNC_ENABLED: {
    const uint32_t v = (st->oper_mode != PIANO_AWDL_OPER_MODE_SUSPENDED &&
                        (st->sync_enabled || hw->enabled)) ? 1u : 0u;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t w[3] = { 1u, 0u, v };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_SYNC_STATE: {
    uint32_t v = 0u;
    if (st->oper_mode != PIANO_AWDL_OPER_MODE_SUSPENDED) {
      if (st->sync_enabled) v = (hw->enabled && !hw->is_master) ? 1u : 2u;
      else if (hw->enabled) v = hw->is_master ? 2u : 1u;
    }
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t w[6] = { 1u, v, 0u, 0u, 0u, 0u };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_ELECTION_ID:
  case PIANO_A80211_AWDL_ELECTION_METRIC:
  case PIANO_A80211_AWDL_GUARD_TIME:
  case PIANO_A80211_AWDL_PRESENCE_MODE:
  case PIANO_A80211_AWDL_CONT_ELECTION:
  case PIANO_A80211_AWDL_STRATEGY:
  case PIANO_A80211_AWDL_MASTER_CHAN:
  case PIANO_A80211_AWDL_SEC_MASTER_CHAN:
  case PIANO_A80211_AWDL_SOCIAL_SLOTS:
  case PIANO_A80211_AWDL_BTLE_STATE:
  case PIANO_A80211_AWDL_AF_TX_MODE:
  case PIANO_A80211_AWDL_ENCRYPTION_TYPE: {
    piano_awdl_refresh_country(st, ops, NULL);
    uint32_t v = 0u;
    uint32_t max_bytes = 8u;
    if (req_type == PIANO_A80211_AWDL_ELECTION_ID) v = st->election_id;
    else if (req_type == PIANO_A80211_AWDL_ELECTION_METRIC) {
      v = hw->self_metric ? hw->self_metric : st->election_metric;
      max_bytes = 12u;
    } else if (req_type == PIANO_A80211_AWDL_GUARD_TIME) v = st->guard_time;
    else if (req_type == PIANO_A80211_AWDL_PRESENCE_MODE) v = st->presence_mode ? st->presence_mode : 4u;
    else if (req_type == PIANO_A80211_AWDL_CONT_ELECTION) v = 1u;
    else if (req_type == PIANO_A80211_AWDL_STRATEGY) { v = st->strategy; max_bytes = 24u; }
    else if (req_type == PIANO_A80211_AWDL_MASTER_CHAN) v = st->master_chan;
    else if (req_type == PIANO_A80211_AWDL_SEC_MASTER_CHAN) v = st->sec_master_chan;
    else if (req_type == PIANO_A80211_AWDL_SOCIAL_SLOTS) v = st->social_slots & 0xffu;
    else if (req_type == PIANO_A80211_AWDL_BTLE_STATE) { v = st->btle_state; max_bytes = 28u; }
    else if (req_type == PIANO_A80211_AWDL_AF_TX_MODE) v = st->af_tx_mode;
    else if (req_type == PIANO_A80211_AWDL_ENCRYPTION_TYPE) v = st->encryption_type;
    if (!buf || len == 0u) { *req_val = (int32_t)v; return 0; }
    const uint32_t n = len < max_bytes ? len : max_bytes;
    piano_awdl_memset(buf, 0, n);
    const uint32_t w[2] = { 1u, v };
    piano_awdl_memcpy(buf, w, n < sizeof(w) ? n : sizeof(w));
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_SYNC_CHANSEQ: {
    if (!buf || len < 24u) return err->err_inval;
    piano_awdl_refresh_country(st, ops, NULL);
    uint8_t seq[16];
    int hw_has = 0;
    for (size_t i = 0u; i < 16u; i++) {
      if (hw->chanseq[i] != 0u) { hw_has = 1; break; }
    }
    piano_awdl_memcpy(seq, hw_has ? hw->chanseq : st->chanseq, 16u);
    if (len >= PIANO_AWDL_CHANSEQ_WIRE_BYTES) {
      piano_awdl_memset(buf, 0, PIANO_AWDL_CHANSEQ_WIRE_BYTES);
      const uint32_t ver = 1u;
      piano_awdl_memcpy(buf, &ver, 4u);
      buf[4] = 3u;
      buf[5] = 16u;
      buf[6] = 1u;
      buf[7] = 0u;
      for (uint32_t i = 0u; i < 16u; i++) {
        const uint16_t freq = piano_awdl_chan_to_freq_mhz(seq[i]);
        if (!freq) continue;
        struct piano_awdl_channel ch;
        ch.version = 1u;
        ch.channel = seq[i];
        ch.flags = piano_awdl_channel_flags(freq);
        piano_awdl_memcpy(buf + 12u + i * sizeof(ch), &ch, sizeof(ch));
      }
      *req_len = PIANO_AWDL_CHANSEQ_WIRE_BYTES;
      return 0;
    }
    const uint32_t hdr[2] = { 1u, 16u };
    piano_awdl_memcpy(buf, hdr, 8u);
    piano_awdl_memcpy(buf + 8u, seq, 16u);
    *req_len = 24u;
    return 0;
  }
  case PIANO_A80211_AWDL_ELECTION_PARAMS: {
    if (!buf || len < 32u) return err->err_inval;
    const uint32_t n = len < PIANO_AWDL_ELECTION_PARAMS_BYTES ? len : PIANO_AWDL_ELECTION_PARAMS_BYTES;
    piano_awdl_memset(buf, 0, n);
    const uint32_t w[6] = {
      1u, (uint32_t)hw->dist_to_master, hw->master_counter,
      hw->self_metric ? hw->self_metric : st->election_metric,
      hw->master_metric ? hw->master_metric : st->election_metric,
      (uint32_t)hw->is_master,
    };
    piano_awdl_memcpy(buf, w, sizeof(w));
    piano_awdl_memcpy(buf + 24u, hw->enabled ? hw->master_mac : st->mac, 6u);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_SYNC_PARAMS: {
    if (!buf || len < 20u) return err->err_inval;
    piano_awdl_refresh_country(st, ops, NULL);
    const uint32_t w[6] = {
      1u, 16u, st->presence_mode ? st->presence_mode : 4u,
      st->master_chan, st->sec_master_chan, 0u,
    };
    const uint32_t n = len < sizeof(w) ? len : (uint32_t)sizeof(w);
    piano_awdl_memcpy(buf, w, n);
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_STATISTICS: {
    if (!buf || len < 32u) return err->err_inval;
    const uint32_t n = len < PIANO_AWDL_STATISTICS_MAX_BYTES ? len : PIANO_AWDL_STATISTICS_MAX_BYTES;
    piano_awdl_memset(buf, 0, n);
    const uint32_t w[8] = { 1u, hw->tx_psf, hw->tx_mif, hw->rx_psf, hw->rx_mif, hw->tx_data, hw->rx_data, hw->rx_dropped };
    piano_awdl_memcpy(buf, w, sizeof(w));
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_PEER_DB: {
    if (!buf || len < 8u) return err->err_inval;
    const uint32_t cap = len < PIANO_AWDL_PEER_DB_MAX_BYTES ? len : PIANO_AWDL_PEER_DB_MAX_BYTES;
    const uint32_t hdr[2] = { 1u, hw->peer_count };
    piano_awdl_memcpy(buf, hdr, 8u);
    const uint32_t avail = (cap - 8u) / 16u;
    const uint32_t n = hw->peer_count < avail ? hw->peer_count : avail;
    for (uint32_t i = 0u; i < n; i++) {
      uint8_t *dst = buf + 8u + i * 16u;
      piano_awdl_memset(dst, 0, 16u);
      piano_awdl_memcpy(dst, hw->peers[i].mac, 6u);
      dst[6] = (uint8_t)hw->peers[i].rssi_dbm;
      dst[7] = hw->peers[i].version;
      const uint32_t freq = hw->peers[i].last_freq_mhz;
      const uint32_t age = hw->peers[i].age_ms;
      piano_awdl_memcpy(dst + 8u, &freq, 4u);
      piano_awdl_memcpy(dst + 12u, &age, 4u);
    }
    *req_len = 8u + n * 16u;
    return 0;
  }
  case PIANO_A80211_AWDL_PREF_CHANNELS: {
    if (!buf || len < 12u) return err->err_inval;
    piano_awdl_refresh_country(st, ops, NULL);
    const uint32_t w[3] = { 1u, st->master_chan, st->sec_master_chan };
    piano_awdl_memcpy(buf, w, sizeof(w));
    *req_len = sizeof(w);
    return 0;
  }
  case PIANO_A80211_AWDL_PEER_TRAFFIC: {
    if (!buf || len < 4u) return err->err_inval;
    const uint32_t n = len < PIANO_AWDL_PEER_TRAFFIC_BYTES ? len : PIANO_AWDL_PEER_TRAFFIC_BYTES;
    piano_awdl_memset(buf, 0, n);
    if (st->peer_traffic_len > 0u) {
      const uint32_t copy = st->peer_traffic_len < n ? st->peer_traffic_len : n;
      piano_awdl_memcpy(buf, st->peer_traffic_blob, copy);
    } else {
      const uint32_t ver = 1u;
      piano_awdl_memcpy(buf, &ver, 4u);
    }
    *req_len = n;
    return 0;
  }
  case PIANO_A80211_AWDL_SYNC_TEMPLATE: {
    if (!buf || len == 0u) return err->err_inval;
    const uint32_t n = st->sync_template_len < len ? st->sync_template_len : len;
    if (n > 0u) piano_awdl_memcpy(buf, st->sync_template, n);
    *req_len = st->sync_template_len;
    return 0;
  }
  case PIANO_A80211_AWDL_SERVICE_PARAMS: {
    if (!buf || len < 4u) return err->err_inval;
    const uint32_t n = len < PIANO_AWDL_SERVICE_PARAMS_BYTES ? len : PIANO_AWDL_SERVICE_PARAMS_BYTES;
    piano_awdl_memset(buf, 0, n);
    if (st->service_params_len > 0u) {
      const uint32_t copy = st->service_params_len < n ? st->service_params_len : n;
      piano_awdl_memcpy(buf, st->service_params, copy);
    } else {
      const uint32_t ver = 1u;
      piano_awdl_memcpy(buf, &ver, 4u);
    }
    *req_len = n;
    return 0;
  }
  default: {
    static const uint16_t kGetLowStub[] PIANO_AWDL_DC = {
      PIANO_A80211_PEER_DATA_STATS, PIANO_A80211_AWDL_EXT_SM_PARAMS,
      PIANO_A80211_AWDL_PEER_SVC_REQ, PIANO_A80211_AWDL_AW_AP_ALIGN,
      PIANO_A80211_AWDL_ELECTION_RSSI_THRESH, PIANO_A80211_AWDL_SERVICES,
    };
    if (piano_awdl_in_u16_list(req_type, kGetLowStub, sizeof(kGetLowStub) / sizeof(kGetLowStub[0]))) {
      if (!buf || len == 0u) { *req_val = 0; return 0; }
      piano_awdl_memset(buf, 0, len);
      if (len >= 4u) { const uint32_t ver = 1u; piano_awdl_memcpy(buf, &ver, 4u); }
      *req_len = len;
      return 0;
    }
    st->unknown_ioctls++;
    return err->err_opnotsupp;
  }
  }
}

#ifdef __cplusplus
}

namespace pianowifi {
namespace awdl {

static constexpr const char kAwdlVirtRole[] = "AirLink";
static constexpr const char kAwdlClassOverride[] = "IO80211P2PInterface";
static constexpr const char kEn0ClassOverride[] = "IO80211Interface";
static constexpr const char kCtrlClassOverride[] = "IO80211Controller";
static constexpr uint32_t kAwdlIfFlagUp = 0x0001u;
static constexpr uint32_t kAwdlIfFlagBroadcast = 0x0002u;
static constexpr uint32_t kAwdlIfFlagRunning = 0x0040u;
static constexpr uint32_t kAwdlIfFlagSimplex = 0x0800u;
static constexpr uint32_t kAwdlIfFlagMulticast = 0x8000u;

inline uint32_t initialAwdlIfFlags()
{
  return kAwdlIfFlagBroadcast | kAwdlIfFlagSimplex | kAwdlIfFlagMulticast;
}

inline bool syncRunningFlagsOnIoctl(uint32_t currentFlags, uint32_t &outSetFlags, uint32_t &outClearMask)
{
  const bool isUp = (currentFlags & kAwdlIfFlagUp) != 0u;
  const bool isRunning = (currentFlags & kAwdlIfFlagRunning) != 0u;
  outSetFlags = isUp ? kAwdlIfFlagRunning : 0u;
  outClearMask = kAwdlIfFlagRunning;
  return isUp != isRunning;
}

inline bool en0WifiIdentityActive(uint32_t shengMode, bool awdlEnabled)
{
  return shengMode != 0u || awdlEnabled;
}

// XNU arm64e ABI for SIOCGIFMEDIA / SIOCGIFMEDIA64 / SIOCGIFXMEDIA / SIOCGIFXMEDIA64:
// - Public <net/if.h> struct ifmediareq (#pragma pack(4)) places int *ifm_ulist at offset 36 (sizeof == 44).
// - KERNEL_PRIVATE struct ifmediareq64 (#pragma pack(4), user64_addr_t __attribute__((aligned(8))))
//   inserts 4 bytes of padding and places ifmu_ulist at offset 40 (sizeof == 48).
#pragma pack(push, 4)
struct IfMediaReqCompat {
  char ifm_name[16];
  int32_t ifm_current;
  int32_t ifm_mask;
  int32_t ifm_status;
  int32_t ifm_active;
  int32_t ifm_count;
  uint64_t ifm_ulist;
};
#pragma pack(pop)

struct IfMediaReq64 {
  char ifm_name[16];
  int32_t ifm_current;
  int32_t ifm_mask;
  int32_t ifm_status;
  int32_t ifm_active;
  int32_t ifm_count;
  uint64_t ifmu_ulist __attribute__((aligned(8)));
};

static_assert(sizeof(IfMediaReqCompat) == 44u, "ifmediareq LP64 pack(4) size");
static_assert(__builtin_offsetof(IfMediaReqCompat, ifm_ulist) == 36u, "ifmediareq ifm_ulist offset");
static_assert(sizeof(IfMediaReq64) == 48u, "ifmediareq64 size");
static_assert(__builtin_offsetof(IfMediaReq64, ifmu_ulist) == 40u, "ifmediareq64 ifmu_ulist offset");

// _IOWR('i', 56/72, struct ifmediareq / struct ifmediareq64) encoded directly for freestanding tests.
static constexpr unsigned long kSiocGIfMediaCompat = 0xc02c6938UL;
static constexpr unsigned long kSiocGIfMedia64 = 0xc0306938UL;
static constexpr unsigned long kSiocGIfXMediaCompat = 0xc02c6948UL;
static constexpr unsigned long kSiocGIfXMedia64 = 0xc0306948UL;
static constexpr int32_t kIfmIeee80211Auto = 0x00000080;  // IFM_IEEE80211 | IFM_AUTO
static constexpr int32_t kIfmAvalid = 0x00000001;         // IFM_AVALID
static constexpr int32_t kIfmActive = 0x00000002;         // IFM_ACTIVE

inline bool isMediaGetIoctl(unsigned long cmd, bool &is64Layout)
{
  if (cmd == kSiocGIfMedia64 || cmd == kSiocGIfXMedia64) {
    is64Layout = true;
    return true;
  }
  if (cmd == kSiocGIfMediaCompat || cmd == kSiocGIfXMediaCompat) {
    is64Layout = false;
    return true;
  }
  is64Layout = false;
  return false;
}

// Populates the media reply fields in-place and returns the userspace pointer to copyout (0 if none needed).
// Returns 0 on success, -1 on invalid arguments (null buffer, unrecognized cmd, or negative ifm_count).
inline int fillMediaIoctlReply(unsigned long cmd, void *data, bool linkActive, int32_t mediaWord,
                               uint64_t &outUserListPtr, int32_t &outMediaWord)
{
  outUserListPtr = 0u;
  outMediaWord = mediaWord;
  bool is64 = false;
  if (!data || !isMediaGetIoctl(cmd, is64)) return -1;
  uint8_t *raw = static_cast<uint8_t *>(data);
  int32_t requested = 0;
  piano_awdl_memcpy(&requested, raw + 32u, sizeof(requested));
  if (requested < 0) return -1;
  const int32_t mask = 0;
  const int32_t status = kIfmAvalid | (linkActive ? kIfmActive : 0);
  const int32_t count = 1;
  piano_awdl_memcpy(raw + 16u, &mediaWord, sizeof(mediaWord));
  piano_awdl_memcpy(raw + 20u, &mask, sizeof(mask));
  piano_awdl_memcpy(raw + 24u, &status, sizeof(status));
  piano_awdl_memcpy(raw + 28u, &mediaWord, sizeof(mediaWord));
  piano_awdl_memcpy(raw + 32u, &count, sizeof(count));
  if (requested > 0) {
    uint64_t ulist = 0u;
    piano_awdl_memcpy(&ulist, raw + (is64 ? 40u : 36u), sizeof(ulist));
    outUserListPtr = ulist;
  }
  return 0;
}

// XNU IFNET_LQM_THRESH_GOOD (100) / IFNET_LQM_THRESH_OFF (-2).
inline int32_t awdlLinkQuality(bool linkUp)
{
  return linkUp ? 100 : -2;
}

// Match Snapdragon-Hackintosh X1EWifiAwdl.cpp:125: Event 48 (AWDL_AF_RX) carries up to ~1500B and
// must go exclusively through the IOUC shared ring rather than BSD kev_post_msg (which drops / EMSGSIZE).
inline bool shouldPostBsdKev(uint32_t eventCode)
{
  return eventCode != PIANO_A80211_EV_AWDL_AF_RX;
}

using AwdlPeerInfo = piano_awdl_peer_info;
using AwdlDpStats = piano_awdl_dp_stats;
using AwdlStatus = piano_awdl_status;
using AwdlActionMeta = piano_awdl_action_meta;
using AwdlActFrmHdr = piano_awdl_act_frm_hdr;
using AwdlIoctlState = piano_awdl_ioctl_state;
using AwdlCoreOps = piano_awdl_core_ops;
using AwdlNodeEvent = piano_awdl_node_event;
using AwdlNode = piano_awdl_node;
using AwdlNodes = piano_awdl_nodes;
using AwdlErrnos = piano_awdl_errnos;

static_assert(sizeof(AwdlActFrmHdr) == PIANO_AWDL_ACT_FRM_HDR_BYTES, "act_frm_hdr must be 0x48 B");

}  // namespace awdl
}  // namespace pianowifi
#endif

#endif /* PIANO_WIFI_AWDL_CORE_H */
