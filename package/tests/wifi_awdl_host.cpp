// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan tests for WCN7850 software AWDL/AirDrop (WifiAwdlCore.h,
// WifiAwdlIoucRing.h, WifiLink.h).
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "WifiAwdlCore.h"

static int gChecks = 0;
#define CHECK(cond) do { \
  ++gChecks; \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::exit(1); \
  } \
} while (0)

struct MockAwdl {
  struct nw_wifi_awdl_status st{};
  char country[3] = { 'C', 'N', 0 };
  int configureCalls = 0;
  int lastEnable = -1;
  uint32_t lastMode = 0;
  int chanseqCalls = 0;
  int sleepCalls = 0;
  int wakeCalls = 0;
  int linkUp = 0;
  int txActionCalls = 0;
  uint32_t lastTxFreq = 0;
  uint8_t lastTxDst[6] = {};
  std::vector<uint8_t> lastTxBody;
  int serviceTlvCalls = 0;
  std::vector<uint8_t> lastServiceTlvs;
  std::vector<uint32_t> events;
  int presenceCalls = 0;
  uint8_t lastPresenceMac[6] = {};
};

static int mConfigure(void *ctx, int enable, uint32_t mode, const uint8_t *mac) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->configureCalls++;
  d->lastEnable = enable;
  d->lastMode = mode;
  d->st.enabled = enable ? 1u : 0u;
  d->st.sync_enabled = enable ? 1u : 0u;
  d->st.oper_mode = enable ? mode : 0u;
  d->st.is_master = enable ? 1u : 0u;
  if (mac) {
    std::memcpy(d->st.self_mac, mac, 6);
    std::memcpy(d->st.master_mac, mac, 6);
  }
  d->st.current_freq_mhz = enable ? 5745u : 0u;
  return 0;
}
static int mSetChanseq(void *ctx, const uint16_t *freqs, size_t count) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->chanseqCalls++;
  std::memset(d->st.chanseq, 0, sizeof d->st.chanseq);
  for (size_t i = 0; i < count && i < 16u; ++i) {
    if (freqs[i] == 2437u) d->st.chanseq[i] = 6u;
    else if (freqs[i] == 5220u) d->st.chanseq[i] = 44u;
    else if (freqs[i] == 5745u) d->st.chanseq[i] = 149u;
  }
  return 0;
}
static void mStatusGet(void *ctx, struct nw_wifi_awdl_status *out) {
  *out = static_cast<MockAwdl *>(ctx)->st;
}
static void mCountryGet(void *ctx, char cc[3]) {
  std::memcpy(cc, static_cast<MockAwdl *>(ctx)->country, 3);
}
static void mSleepQuiesce(void *ctx) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->sleepCalls++;
  d->st.enabled = 0u;
  d->st.sync_enabled = 0u;
  d->st.oper_mode = 0u;
}
static void mPostEvent(void *ctx, uint32_t code, const void *, size_t) {
  static_cast<MockAwdl *>(ctx)->events.push_back(code);
}
static void mSetLink(void *ctx, int up) { static_cast<MockAwdl *>(ctx)->linkUp = up; }
static void mWake(void *ctx) { static_cast<MockAwdl *>(ctx)->wakeCalls++; }
static int mTxAction(void *ctx, const uint8_t *dst, uint32_t freq, const uint8_t *body, size_t len) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->txActionCalls++;
  d->lastTxFreq = freq;
  if (dst) std::memcpy(d->lastTxDst, dst, 6);
  d->lastTxBody.assign(body, body + len);
  return 0;
}
static int mSetServiceTlvs(void *ctx, const uint8_t *tlvs, size_t len) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->serviceTlvCalls++;
  d->lastServiceTlvs.assign(tlvs, tlvs + len);
  return 0;
}
static void mPresenceDone(void *ctx, const uint8_t mac[6]) {
  auto *d = static_cast<MockAwdl *>(ctx);
  d->presenceCalls++;
  std::memcpy(d->lastPresenceMac, mac, 6);
}

static struct sheng_awdl_ops makeOps(MockAwdl *d) {
  return {
    d, mConfigure, mSetChanseq, mStatusGet, mCountryGet, mSleepQuiesce,
    mPostEvent, mSetLink, mWake, mTxAction, mSetServiceTlvs, mPresenceDone,
  };
}

static void testMacAndCountry() {
  const uint8_t prim[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  uint8_t awdl[6] = {};
  sheng_awdl_derive_mac(prim, awdl);
  CHECK((awdl[0] & 0x01u) == 0u);  // unicast
  CHECK((awdl[0] & 0x02u) != 0u);  // locally administered
  CHECK(awdl[0] == 0x06u);
  CHECK(std::memcmp(awdl + 1, prim + 1, 5) == 0);

  uint32_t master = 0, sec = 0;
  uint8_t seq[16] = {};
  uint16_t freqs[16] = {};
  sheng_awdl_country_defaults("CN", &master, &sec, seq, freqs);
  CHECK(master == 149u && sec == 6u);
  CHECK(freqs[0] == 2437u || freqs[0] == 5745u);
  sheng_awdl_country_defaults("DE", &master, &sec, seq, freqs);
  CHECK(master == 44u && sec == 6u);
  sheng_awdl_country_defaults("US", &master, &sec, seq, freqs);
  CHECK(master == 44u && sec == 149u && seq[8] == 6u);
  sheng_awdl_country_defaults("XX", &master, &sec, seq, freqs);
  CHECK(master == 149u && sec == 6u);
}

static void testIoctlAndSleep() {
  MockAwdl d{};
  struct sheng_awdl_ops ops = makeOps(&d);
  const struct sheng_awdl_errnos err = { EINVAL, EOPNOTSUPP };
  struct sheng_awdl_ioctl_state st{};
  const uint8_t prim[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
  sheng_awdl_state_init(&st, prim);

  // CARD_CAPS: bit 32 (AWDL) = 1, bit 72 (NAN) = 0.
  uint8_t caps[SHENG_AWDL_CAPS_BYTES] = {};
  int32_t val = 0;
  uint32_t len = sizeof caps;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 0, SHENG_A80211_CARD_CAPS, &val, &len, caps, sizeof caps) == 0);
  CHECK((caps[SHENG_AWDL_CAP_AWDL_BIT / 8u] & (1u << (SHENG_AWDL_CAP_AWDL_BIT % 8u))) != 0u);
  CHECK((caps[SHENG_AWDL_CAP_NAN_BIT / 8u] & (1u << (SHENG_AWDL_CAP_NAN_BIT % 8u))) == 0u);
  CHECK(sheng_awdl_is_nan_ioctl(SHENG_A80211_LLW_IF_CREATE) == 0);

  // Enable sync + AUTO mode via wifip2pd wire payloads.
  uint8_t syncOn[8] = {};
  uint32_t one = 1u;
  std::memcpy(syncOn, &one, 4);
  std::memcpy(syncOn + 4, &one, 4);
  len = sizeof syncOn;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_SYNC_ENABLED, &val, &len, syncOn, sizeof syncOn) == 0);
  CHECK(d.configureCalls >= 1 && d.lastEnable == 1 && d.linkUp == 1);

  // Suspend via OPER_MODE = 2 must disable AWDL (never treat 2 as active).
  uint8_t susp[8] = {};
  uint32_t modeSusp = SHENG_AWDL_OPER_MODE_SUSPENDED;
  std::memcpy(susp, &one, 4);
  std::memcpy(susp + 4, &modeSusp, 4);
  len = sizeof susp;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, susp, sizeof susp) == 0);
  CHECK(d.lastEnable == 0);

  // Resume AUTO mode = 0, then synchronous sleep quiesce <50 ms.
  uint32_t modeAuto = SHENG_AWDL_OPER_MODE_AUTO;
  std::memcpy(susp + 4, &modeAuto, 4);
  len = sizeof susp;
  CHECK(sheng_awdl_handle_ioctl(&st, &ops, &err, 1, SHENG_A80211_AWDL_OPER_MODE, &val, &len, susp, sizeof susp) == 0);
  CHECK(d.lastEnable == 1);

  auto t0 = std::chrono::steady_clock::now();
  sheng_awdl_handle_sleep(&st, &ops);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(ms < 50);
  CHECK(d.sleepCalls == 1 && d.linkUp == 0);
  sheng_awdl_handle_wake(&st, &ops);
  CHECK(d.lastEnable == 1);
}

static void testActionFrameAndNodes() {
  // Action frame RX event header layout (68 B header + body).
  struct nw_wifi_awdl_action_meta meta{};
  const uint8_t src[6] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc };
  std::memcpy(meta.src_mac, src, 6);
  std::memcpy(meta.bssid, kShengAwdlBssid, 6);
  meta.rssi_dbm = -48;
  meta.subtype = 3u;
  meta.freq_mhz = 5745u;
  meta.rx_ts_us = 123456789ull;
  uint8_t body[24] = {};
  body[0] = 0x7fu; body[1] = 0x00u; body[2] = 0x17u; body[3] = 0xf2u;
  body[4] = 0x08u; body[5] = 0x10u;  // Apple AWDL OUI type 0x08 + version != 0
  uint8_t out[128] = {};
  size_t outLen = 0;
  CHECK(sheng_awdl_build_af_rx_event(&meta, body, sizeof body, out, sizeof out, &outLen) == 1);
  // Version 0 must be rejected per IO80211AWDLPeerManager::actionFrameHasCorrectOUI.
  uint8_t badBody[24] = {};
  std::memcpy(badBody, body, sizeof badBody);
  badBody[5] = 0x00u;
  CHECK(sheng_awdl_build_af_rx_event(&meta, badBody, sizeof badBody, out, sizeof out, &outLen) == 0);
  CHECK(outLen == SHENG_AWDL_ACT_FRM_HDR_BYTES + sizeof body);
  struct sheng_awdl_act_frm_hdr hdr{};
  std::memcpy(&hdr, out, sizeof hdr);
  CHECK(hdr.chain_rssi_present >= 0);
  CHECK(std::memcmp(out + SHENG_AWDL_ACT_FRM_HDR_BYTES, body, sizeof body) == 0);

  // IPv6 ND6ALT node presence/absence queue.
  struct sheng_awdl_nodes nodes{};
  sheng_awdl_nodes_init(&nodes);
  sheng_awdl_nodes_ppp_done(&nodes, src);
  struct sheng_awdl_node_event evs[SHENG_AWDL_MAX_NODE_EVENTS]{};
  uint32_t n = sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS);
  CHECK(n == 1u && evs[0].kind == SHENG_AWDL_NODE_PRESENT);
  CHECK(std::memcmp(evs[0].mac, src, 6) == 0);

  struct nw_wifi_awdl_status st{};
  st.enabled = 1u;
  st.peer_count = 1u;
  std::memcpy(st.peers[0].mac, src, 6);
  st.peers[0].rssi_dbm = -52;
  sheng_awdl_nodes_update(&nodes, &st);
  CHECK(sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS) == 0u);

  st.peer_count = 0u;
  sheng_awdl_nodes_update(&nodes, &st);
  n = sheng_awdl_nodes_take_events(&nodes, evs, SHENG_AWDL_MAX_NODE_EVENTS);
  CHECK(n == 1u && evs[0].kind == SHENG_AWDL_NODE_ABSENT);
}

static void testIoucEventRing() {
  static_assert(sizeof(struct sheng_awdl_iouc_event_meta) == 0x30u, "IOUCMETADATA wire size");
  std::vector<uint8_t> ring(4096u, 0u);
  struct sheng_awdl_iouc_ring_state state = { 0u, 0u };
  uint16_t seq = 0u;
  const uint8_t payload[5] = { 1, 2, 3, 4, 5 };

  // Write 40 records; verify alignment, wraparound padding, and non-overflow.
  int written = 0;
  for (int i = 0; i < 80; ++i) {
    if (sheng_awdl_iouc_ring_write(ring.data(), static_cast<uint32_t>(ring.size()),
                                   &state, &seq, SHENG_A80211_EV_AWDL_AF_RX, "awdl0",
                                   payload, sizeof payload, 100u, 200u)) {
      written++;
    } else {
      break;
    }
  }
  CHECK(written > 60 && written < 80);  // 4096 / (48+8) = 73 max (1 slot reserved)
  CHECK((state.write_offset & 3u) == 0u);

  // Verify header magic & fields on first entry.
  struct sheng_awdl_iouc_event_meta m0{};
  std::memcpy(&m0, ring.data(), sizeof m0);
  CHECK(m0.state == SHENG_AWDL_IOUC_STATE_VALID);
  CHECK(m0.sequence == 1u);
  CHECK(m0.payload_length == 5u && m0.padding == 3u);
  CHECK(m0.event_code == SHENG_A80211_EV_AWDL_AF_RX);
  CHECK(std::strcmp(m0.ifname, "awdl0") == 0);

  // Advance read_offset to force wraparound with 'P' pad words.
  state.read_offset = 512u;
  CHECK(sheng_awdl_iouc_ring_write(ring.data(), static_cast<uint32_t>(ring.size()),
                                   &state, &seq, SHENG_A80211_EV_AWDL_SYNC_STATE, "awdl0",
                                   payload, sizeof payload, 101u, 202u) == 1);
  CHECK(state.write_offset == 56u);

  // Untrusted/corrupted userspace read_offset must be safely rejected (no OOB write).
  state.read_offset = 4097u;
  CHECK(sheng_awdl_iouc_ring_write(ring.data(), static_cast<uint32_t>(ring.size()),
                                   &state, &seq, SHENG_A80211_EV_AWDL_AF_RX, "awdl0",
                                   payload, sizeof payload, 102u, 203u) == 0);
  state.read_offset = 3u;  // unaligned
  CHECK(sheng_awdl_iouc_ring_write(ring.data(), static_cast<uint32_t>(ring.size()),
                                   &state, &seq, SHENG_A80211_EV_AWDL_AF_RX, "awdl0",
                                   payload, sizeof payload, 102u, 203u) == 0);
}

int main() {
  testMacAndCountry();
  testIoctlAndSleep();
  testActionFrameAndNodes();
  testIoucEventRing();
  std::printf("wifi_awdl_host: PASS (%d checks)\n", gChecks);
  return 0;
}
