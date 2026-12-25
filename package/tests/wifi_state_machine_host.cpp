// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for WifiStateMachine.h (Round 1 Wi-Fi control-plane standardization).
// Build & run:
//   c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -Ipackage package/tests/wifi_state_machine_host.cpp -o /tmp/wifi_sm_test && /tmp/wifi_sm_test
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "WifiStateMachine.h"

static int gChecks = 0;
#define CHECK(cond) do { \
  ++gChecks; \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::exit(1); \
  } \
} while (0)

static void test_initial_and_cached_scan() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);
  CHECK(s.radio == WIFI_RADIO_ON);
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK(s.link == WIFI_LINK_IDLE);
  CHECK(s.power_gen == 1);
  CHECK(wifi_sm_radio_reported_on(&s, false));
  CHECK(!wifi_sm_radio_reported_on(&s, true));
  CHECK(!wifi_sm_link_visible(&s));
  CHECK(wifi_sm_power_is_noop(&s, true, false));
  CHECK(!wifi_sm_power_is_noop(&s, true, true));
  CHECK(!wifi_sm_power_is_noop(&s, false, false));

  // Type 3 cached scan with 0 fresh BSS must still schedule 20 ms completion.
  bool goOnAir = true, merged = true;
  CHECK(wifi_sm_scan_begin(&s, true, false, false, false, false, nullptr, 0, 1000, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir && !merged);
  CHECK(s.scan == WIFI_SCAN_CACHED);
  CHECK((a.bits & (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_SCHED_CACHED_TIMER)) ==
        (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_SCHED_CACHED_TIMER));
  CHECK(a.cached_delay_ms == 20);
  const uint64_t tok1 = a.cached_token;
  CHECK(tok1 != 0);

  // Wrong token is dropped without posting scan-done.
  wifi_sm_on_cached_scan_timer(&s, tok1 + 1, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.scan == WIFI_SCAN_CACHED);
  CHECK(s.stale_scan_dropped == 1);

  // Matching token completes cleanly.
  wifi_sm_on_cached_scan_timer(&s, tok1, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);
  CHECK(s.scan == WIFI_SCAN_IDLE);

  // Duplicate timer firing is dropped.
  wifi_sm_on_cached_scan_timer(&s, tok1, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.stale_scan_dropped == 2);
}

static void test_on_air_scan_and_power_generation_isolation() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  const uint32_t chans[2] = {2412, 5180};
  bool goOnAir = false, merged = false;
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, chans, 2, 5000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && !merged);
  CHECK(s.scan == WIFI_SCAN_ON_AIR);
  wifi_sm_scan_on_air_result(&s, 0, merged, chans, 2, 5000);

  // Type 3 cached scan during on-air scan does not disturb on-air scan.
  s.scan_cursor = 7;
  CHECK(wifi_sm_scan_begin(&s, true, false, false, false, true, nullptr, 0, 5100, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.scan == WIFI_SCAN_ON_AIR);
  CHECK(s.scan_cursor == 0);

  // Power OFF mid-scan aborts scan (posting scan-done once) and bumps power_gen.
  bool needDisc = true;
  wifi_sm_power_begin(&s, false, false, 5200, &a, &needDisc);
  CHECK(!needDisc);
  CHECK(s.radio == WIFI_RADIO_POWERING_OFF);
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK((a.bits & WIFI_ACT_POST_SCAN_DONE) != 0);
  CHECK((a.bits & WIFI_ACT_POST_IF_LINK_DOWN) != 0);
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) == 0);
  wifi_sm_power_finish(&s, false, &a);
  CHECK(s.radio == WIFI_RADIO_OFF);
  CHECK(a.bits == WIFI_ACT_POST_POWER);

  // Scan while OFF returns -1 (ENETDOWN).
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, nullptr, 0, 5300, &a, &goOnAir, &merged) == -1);
  // Late hardware scan-done while OFF is dropped.
  wifi_sm_on_hw_scan_done(&s, 5350, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.stale_scan_dropped == 1);

  // Power ON -> pre-power-off BSS age is stale; stale hw scan-done still dropped.
  wifi_sm_power_begin(&s, true, false, 6000, &a, &needDisc);
  CHECK(s.radio == WIFI_RADIO_POWERING_ON);
  wifi_sm_power_finish(&s, true, &a);
  CHECK(s.radio == WIFI_RADIO_ON);
  CHECK(a.bits == WIFI_ACT_POST_POWER);
  CHECK(wifi_sm_is_bss_stale(&s, 2000, 6100));   // heard before power-on clear at 6000
  CHECK(!wifi_sm_is_bss_stale(&s, 50, 6100));    // heard after power-on clear

  wifi_sm_on_hw_scan_done(&s, 6150, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.stale_scan_dropped == 2);

  // Fresh on-air scan completes cleanly, and failure rolls back cleanly.
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, chans, 2, 6200, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && !merged);
  wifi_sm_scan_on_air_result(&s, -1, merged, chans, 2, 6200);
  CHECK(s.scan == WIFI_SCAN_IDLE);

  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, chans, 2, 6300, &a, &goOnAir, &merged) == 0);
  wifi_sm_scan_on_air_result(&s, 0, merged, chans, 2, 6300);
  wifi_sm_on_hw_scan_done(&s, 7000, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK(s.last_hw_scan_done_ms == 7000);
}

static void test_join_connected_disconnect_and_stale_callbacks() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  // Start a cached scan, then issue join: cached scan must be cancelled and completed.
  bool goOnAir = false, merged = false;
  CHECK(wifi_sm_scan_begin(&s, true, false, false, false, true, nullptr, 0, 10000, &a, &goOnAir, &merged) == 0);
  const uint64_t oldCachedTok = a.cached_token;

  uint32_t assocGen = 0;
  CHECK(wifi_sm_join_begin(&s, true, true, 1, 0x20, true, 10100, &a, &assocGen) == 0);
  CHECK(s.link == WIFI_LINK_JOINING);
  CHECK(wifi_sm_link_visible(&s));
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK((a.bits & (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_POST_SCAN_DONE)) ==
        (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_POST_SCAN_DONE));
  CHECK(s.join_pending);
  CHECK(s.keyed);
  CHECK(wifi_sm_effective_apple_state(&s, 0) == 2);  // AUTH while lower is still IDLE
  CHECK(wifi_sm_effective_apple_state(&s, 3) == 3);  // ASSOC once lower reaches ASSOC
  uint32_t al = 0, au = 0;
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 1 && au == 0x20);

  // Stale cached timer from before join is dropped.
  wifi_sm_on_cached_scan_timer(&s, oldCachedTok, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.stale_scan_dropped == 1);

  // Bogus OK without raw_sta_up is rejected.
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, false, -50, 10500, &a);
  CHECK(a.bits == WIFI_ACT_NONE);
  CHECK(s.link == WIFI_LINK_JOINING);
  CHECK(s.stale_assoc_dropped == 1);

  // Real connect completion transitions to CONNECTED.
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -49, 10600, &a);
  CHECK(s.link == WIFI_LINK_CONNECTED);
  CHECK(!s.join_pending);
  CHECK(s.assoc_result == WIFI_ASSOC_OK);
  CHECK(s.link_up_ms == 10600);
  CHECK(wifi_sm_effective_apple_state(&s, 4) == 4);
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 1 && au == 0x20);
  CHECK((a.bits & WIFI_ACT_POST_LINK_UP) != 0);
  CHECK((a.bits & WIFI_ACT_POST_ASSOC_DONE) != 0);
  CHECK((a.bits & WIFI_ACT_POST_LINK_METRICS) != 0);
  CHECK(a.assoc_modern && a.assoc_result == WIFI_ASSOC_OK && a.link_rssi_dbm == -49);

  // Scan within 6s settle window with fresh BSS is answered from cache (350 ms).
  const uint32_t ch = 2462;
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, &ch, 1, 15000, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir);
  CHECK(s.scan == WIFI_SCAN_CACHED);
  CHECK(a.cached_delay_ms == 350);
  wifi_sm_abort_scan(&s, &a);
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK((a.bits & (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_POST_SCAN_DONE)) ==
        (WIFI_ACT_CANCEL_CACHED_TIMER | WIFI_ACT_POST_SCAN_DONE));

  // Passive background scan (mark_air=false) after settle window must not suppress a follow-up active scan.
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, nullptr, 0, 20000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir);
  wifi_sm_scan_on_air_result_ex(&s, 0, merged, nullptr, 0, 20000, false);
  wifi_sm_on_hw_scan_done(&s, 21000, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, &ch, 1, 22000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir);
  wifi_sm_scan_on_air_result(&s, 0, merged, &ch, 1, 22000);
  wifi_sm_on_hw_scan_done(&s, 22500, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);

  // Scan after 10s rescan window goes on air again.
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, &ch, 1, 33000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir);
  wifi_sm_scan_on_air_result(&s, 0, merged, &ch, 1, 33000);
  wifi_sm_on_hw_scan_done(&s, 33500, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);

  // RSSI link update while connected works; invalid positive RSSI ignored.
  wifi_sm_on_link_update(&s, true, -52, &a);
  CHECK(a.bits == WIFI_ACT_POST_LINK_METRICS && a.link_rssi_dbm == -52);
  wifi_sm_on_link_update(&s, true, 0, &a);
  CHECK(a.bits == WIFI_ACT_NONE);

  // Explicit disconnect enters DISCONNECTING -> link hidden, scans return -2 (EBUSY),
  // late link_lost & connect_done are dropped, finish returns to IDLE.
  bool proceed = false;
  const uint32_t discGen = wifi_sm_disconnect_begin(&s, &a, &proceed);
  CHECK(proceed);
  CHECK(s.link == WIFI_LINK_DISCONNECTING);
  CHECK(!wifi_sm_link_visible(&s));
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) != 0 && !a.link_down_involuntary);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, nullptr, 0, 31000, &a, &goOnAir, &merged) == -2);

  wifi_sm_on_link_lost(&s, 3, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.stale_link_dropped == 1);
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -50, 31100, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.stale_assoc_dropped == 2);

  wifi_sm_disconnect_finish(&s, discGen);
  CHECK(s.link == WIFI_LINK_IDLE);
  CHECK(!wifi_sm_link_visible(&s));
  CHECK(wifi_sm_effective_apple_state(&s, 0) == 0);
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 0 && au == 0);
}

static void test_involuntary_disconnect_auto_reconnect() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  uint32_t assocGen = 0;
  CHECK(wifi_sm_join_begin(&s, true, true, 1, 0x20, true, 1000, &a, &assocGen) == 0);
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -48, 1500, &a);
  CHECK(s.link == WIFI_LINK_CONNECTED && wifi_sm_link_visible(&s));

  // AP deauths station (e.g. reason 8): transitions to IDLE and enables wpa_supplicant auto-reconnect.
  wifi_sm_on_link_lost(&s, 8, &a);
  CHECK(s.link == WIFI_LINK_IDLE);
  CHECK(!wifi_sm_link_visible(&s));
  CHECK(s.allow_auto_reconnect);
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) != 0 && a.link_down_involuntary && a.link_down_reason == 8);
  CHECK((a.bits & WIFI_ACT_POST_ASSOC_DONE) == 0);
  uint32_t al = 99, au = 99;
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 0 && au == 0);

  // A failed auto-reconnect attempt stays IDLE without disturbing allow_auto_reconnect.
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_FAILED, false, 0, 5000, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.link == WIFI_LINK_IDLE && s.allow_auto_reconnect);

  // Successful wpa_supplicant auto-reconnect restores CONNECTED, auth type, and posts LINK_UP (not ASSOC_DONE).
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -45, 14000, &a);
  CHECK(s.link == WIFI_LINK_CONNECTED);
  CHECK(wifi_sm_link_visible(&s));
  CHECK(!s.allow_auto_reconnect);
  CHECK((a.bits & (WIFI_ACT_POST_LINK_UP | WIFI_ACT_POST_LINK_METRICS)) ==
        (WIFI_ACT_POST_LINK_UP | WIFI_ACT_POST_LINK_METRICS));
  CHECK((a.bits & WIFI_ACT_POST_ASSOC_DONE) == 0);
  CHECK(a.link_rssi_dbm == -45);
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 1 && au == 0x20);

  // Explicit disconnect MUST NOT allow auto-reconnect, and must preserve last negative RSSI (never 0 dBm).
  bool proceed = false;
  const uint32_t discGen = wifi_sm_disconnect_begin(&s, &a, &proceed);
  CHECK(proceed && !s.allow_auto_reconnect);
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) != 0 && a.link_down_rssi_dbm == -45);
  wifi_sm_disconnect_finish(&s, discGen);
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -44, 15000, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.link == WIFI_LINK_IDLE);

  // Involuntary drop followed by power cycle MUST NOT allow auto-reconnect from previous power_gen.
  CHECK(wifi_sm_join_begin(&s, true, true, 1, 0x10, true, 16000, &a, &assocGen) == 0);
  // Zero RSSI at connect must fall back to negative dBm (never emit 0 dBm to CoreWiFi).
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, 0, 16500, &a);
  CHECK(a.link_rssi_dbm < 0);
  wifi_sm_on_link_update(&s, true, -42, &a);
  CHECK(a.link_rssi_dbm == -42);
  wifi_sm_on_link_lost(&s, 8, &a);
  CHECK(s.allow_auto_reconnect);
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) != 0 && a.link_down_rssi_dbm == -42);
  bool needDisc = false;
  wifi_sm_power_begin(&s, false, false, 17000, &a, &needDisc);
  wifi_sm_power_finish(&s, false, &a);
  CHECK(wifi_sm_power_is_noop(&s, false, true));
  wifi_sm_power_begin(&s, true, false, 18000, &a, &needDisc);
  wifi_sm_power_finish(&s, true, &a);
  CHECK(!s.allow_auto_reconnect);
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -42, 18500, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.link == WIFI_LINK_IDLE);
}

static void test_link_lost_during_join_and_keep_join() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  uint32_t assocGen = 0;
  CHECK(wifi_sm_join_begin(&s, false, false, 0, 0, true, 5000, &a, &assocGen) == 0);
  uint32_t al = 99, au = 99;
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 1 && au == 0);  // default open network
  wifi_sm_on_link_lost(&s, 7, &a);
  CHECK(s.link == WIFI_LINK_IDLE);
  CHECK(!s.join_pending);
  CHECK((a.bits & WIFI_ACT_POST_LINK_DOWN) != 0 && a.link_down_involuntary && a.link_down_reason == 7 && a.link_down_rssi_dbm == -95);
  CHECK((a.bits & WIFI_ACT_POST_ASSOC_DONE) != 0 && a.assoc_result == WIFI_ASSOC_FAILED && !a.assoc_modern);
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 0 && au == 0);

  // wifi-aj=2 keep_join ignores explicit disconnect.
  wifi_sm_init(&s, true);
  bool proceed = true;
  wifi_sm_disconnect_begin(&s, &a, &proceed);
  CHECK(!proceed);
  CHECK(a.bits == WIFI_ACT_NONE);
}

static void test_watchdogs_and_effective_state() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  // Cached scan reports Apple80211 SCAN (1) and never triggers on-air scan watchdog.
  bool goOnAir = false, merged = false;
  CHECK(wifi_sm_scan_begin(&s, true, false, false, false, false, nullptr, 0, 1000, &a, &goOnAir, &merged) == 0);
  CHECK(wifi_sm_effective_apple_state(&s, 0) == 1);
  CHECK(!wifi_sm_on_scan_watchdog(&s, 50000, 22000, &a));
  wifi_sm_abort_scan(&s, &a);
  CHECK(wifi_sm_effective_apple_state(&s, 0) == 0);

  // On-air scan watchdog: does not fire early, merges keep original start timestamp, fires at timeout.
  const uint32_t ch = 5180;
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, &ch, 1, 10000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && !merged);
  wifi_sm_scan_on_air_result(&s, 0, merged, &ch, 1, 10000);
  CHECK(wifi_sm_effective_apple_state(&s, 0) == 1);
  CHECK(!wifi_sm_on_scan_watchdog(&s, 31999, 22000, &a));
  // Merging a second on-air scan keeps scan_started_ms = 10000.
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, &ch, 1, 20000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && merged);
  CHECK(s.scan_started_ms == 10000);
  CHECK(wifi_sm_on_scan_watchdog(&s, 32000, 22000, &a));
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK(s.scan_timeouts == 1);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);
  // Late hw scan-done after watchdog is dropped as stale.
  wifi_sm_on_hw_scan_done(&s, 32500, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.stale_scan_dropped == 1);

  // Join watchdog: default keyed auth (1 / 0x10), does not fire early, fires at 35000 ms.
  uint32_t assocGen = 0;
  CHECK(wifi_sm_join_begin(&s, true, true, 0, 0, true, 40000, &a, &assocGen) == 0);
  uint32_t al = 0, au = 0;
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 1 && au == 0x10);
  CHECK(!wifi_sm_on_join_watchdog(&s, 74999, 35000, &a));
  CHECK(wifi_sm_on_join_watchdog(&s, 75000, 35000, &a));
  CHECK(s.link == WIFI_LINK_IDLE);
  CHECK(s.join_timeouts == 1);
  CHECK(s.assoc_result == WIFI_ASSOC_TIMEOUT);
  CHECK((a.bits & WIFI_ACT_POST_IF_LINK_DOWN) != 0);
  CHECK((a.bits & WIFI_ACT_POST_ASSOC_DONE) != 0);
  CHECK(a.assoc_result == WIFI_ASSOC_TIMEOUT && a.assoc_modern);
  wifi_sm_auth_type(&s, &al, &au);
  CHECK(al == 0 && au == 0);
  // Late connect-done after join watchdog is dropped as stale.
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -50, 76000, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.stale_assoc_dropped == 1);
}

static void test_cooldown_and_display_sleep_suppression() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  const uint32_t ch = 2462;
  bool goOnAir = false, merged = false;
  CHECK(wifi_sm_scan_cooldown_ms(&s, 1000, FUXI_WIFI_SCAN_COOLDOWN_MS) == 0);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, false, &ch, 1, 1000, &a, &goOnAir, &merged) == 0);
  wifi_sm_scan_on_air_result(&s, 0, merged, &ch, 1, 1000);
  wifi_sm_on_hw_scan_done(&s, 2000, &a);
  // Back-to-back scan 11 ms later requires 69 ms cooldown; >= 80 ms requires 0 ms.
  CHECK(wifi_sm_scan_cooldown_ms(&s, 2011, FUXI_WIFI_SCAN_COOLDOWN_MS) == 69);
  CHECK(wifi_sm_scan_cooldown_ms(&s, 2080, FUXI_WIFI_SCAN_COOLDOWN_MS) == 0);

  // Display sleep while idle rate-limits non-directed scans with fresh BSS for 30 s.
  wifi_sm_set_display_power(&s, false);
  CHECK(s.display_asleep);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, true, &ch, 1, 10000, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir && s.scan == WIFI_SCAN_CACHED && s.sleep_scans_suppressed == 1);
  wifi_sm_abort_scan(&s, &a);
  // Directed SSID probe during sleep is never suppressed.
  CHECK(wifi_sm_scan_begin(&s, false, true, false, false, true, &ch, 1, 10100, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);
  wifi_sm_on_hw_scan_done(&s, 10500, &a);
  // Idle scan after 30 s sleep interval goes on air.
  CHECK(wifi_sm_scan_begin(&s, false, false, false, false, true, &ch, 1, 41000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);
  wifi_sm_on_hw_scan_done(&s, 41500, &a);

  // Connected + display sleep suppresses non-directed background scans even well past settle window.
  uint32_t assocGen = 0;
  CHECK(wifi_sm_join_begin(&s, true, true, 1, 0x10, true, 42000, &a, &assocGen) == 0);
  wifi_sm_on_connect_done(&s, WIFI_ASSOC_OK, true, -40, 42500, &a);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, &ch, 1, 100000, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir && s.sleep_scans_suppressed == 2);
  wifi_sm_abort_scan(&s, &a);

  // Display wake immediately restores normal on-air scanning.
  wifi_sm_set_display_power(&s, true);
  CHECK(!s.display_asleep);
  CHECK(wifi_sm_scan_begin(&s, false, false, false, true, true, &ch, 1, 100100, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);
}

static void test_passive_bg_coalescing_and_on_air_abort() {
  WifiControlState s;
  WifiActions a;
  wifi_sm_init(&s, false);

  const uint32_t ch = 2462;
  bool goOnAir = false, merged = false;
  // Initial active scan completes at t=3000.
  CHECK(wifi_sm_scan_begin_ex(&s, false, false, false, false, false, false, &ch, 1, 2000, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);
  wifi_sm_scan_on_air_result(&s, 0, merged, &ch, 1, 2000);
  wifi_sm_on_hw_scan_done(&s, 3000, &a);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);

  // Passive background scan (type 2) 18 ms later while disconnected with fresh BSS is served from cache.
  CHECK(wifi_sm_scan_begin_ex(&s, false, false, true, false, false, true, nullptr, 0, 3018, &a, &goOnAir, &merged) == 0);
  CHECK(!goOnAir && s.scan == WIFI_SCAN_CACHED);
  CHECK(a.cached_delay_ms == 350);
  wifi_sm_abort_scan(&s, &a);
  CHECK(s.scan == WIFI_SCAN_IDLE);

  // Active scan (type 1) right away still goes on-air immediately.
  CHECK(wifi_sm_scan_begin_ex(&s, false, false, false, false, false, true, &ch, 1, 3100, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);

  // Aborting an in-flight on-air scan immediately releases wifid and drops late hw scan-done.
  wifi_sm_abort_scan(&s, &a);
  CHECK(s.scan == WIFI_SCAN_IDLE);
  CHECK(a.bits == WIFI_ACT_POST_SCAN_DONE);
  wifi_sm_on_hw_scan_done(&s, 4500, &a);
  CHECK(a.bits == WIFI_ACT_NONE && s.stale_scan_dropped == 1);

  // Passive background scan after 8 s cooldown goes on-air normally.
  CHECK(wifi_sm_scan_begin_ex(&s, false, false, true, false, false, true, nullptr, 0, 11500, &a, &goOnAir, &merged) == 0);
  CHECK(goOnAir && s.scan == WIFI_SCAN_ON_AIR);
}

int main() {
  test_initial_and_cached_scan();
  test_on_air_scan_and_power_generation_isolation();
  test_join_connected_disconnect_and_stale_callbacks();
  test_involuntary_disconnect_auto_reconnect();
  test_link_lost_during_join_and_keep_join();
  test_watchdogs_and_effective_state();
  test_cooldown_and_display_sleep_suppression();
  test_passive_bg_coalescing_and_on_air_abort();
  std::printf("wifi_state_machine_host: PASS (%d checks)\n", gChecks);
  return 0;
}
