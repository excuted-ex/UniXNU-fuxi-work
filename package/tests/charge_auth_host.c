/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for ShengChargeAuth.c (single-cell Xiaomi 13 BP4G + Mac USB host guard):
 *  - Verifies FG1 auth goes directly to ChargeCheckPdVerified (NEVER probes 0xa5 SlaveAuthentic).
 *  - Verifies non-PPS PDO2 (Mac USB-C / fixed PDO) NEVER enters ChargeHostRole (no SET_UOR).
 *  - Verifies PPS APDO PDO2 ((pdo2 >> 30) == 3) enters ChargeHostRole on SVID retry 3 and aborts
 *    cleanly without disrupting USB when host_ready == -16 (-EBUSY).
 *  - Verifies diagnostic properties use XM_PROP_PPS_PTF (0xde) and never OOB 0xe7 or dual-CP 0x1c/0x1e/0x31. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ShengChargeAuth.h"

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void fake_random(void *buf, uint32_t n) { memset(buf, 0x5a, n); }
static void fake_hmac(const uint8_t *k, uint32_t kl, const uint8_t *m, uint32_t ml, uint8_t out[32]) {
    (void)k; (void)kl; (void)m; (void)ml;
    memset(out, 0xa5, 32);
}

static void reply_scalar(ShengChargeAuth *a, uint32_t op, uint32_t prop, uint32_t val, int32_t rc, uint64_t now) {
    uint8_t rsp[24];
    put32(rsp + 0, 32778u);
    put32(rsp + 4, 1u);
    put32(rsp + 8, op);
    put32(rsp + 12, prop);
    put32(rsp + 16, val);
    put32(rsp + 20, (uint32_t)rc);
    assert(sheng_charge_auth_receive(a, rsp, sizeof(rsp), now) == 1);
}

int main(void) {
    const ShengChargeCrypto crypto = { fake_random, fake_hmac };

    /* 1. Non-PPS PDO2 (Mac USB-C host: fixed 5V PDO = 0x08019096, bits 31:30 == 0):
     *    Must NOT probe 0xa5 and must NEVER enter ChargeHostRole even when SVID == 0. */
    ShengChargeAuth a;
    sheng_charge_auth_init(&a, &crypto);
    uint64_t now = 1000;
    sheng_charge_auth_observe(&a, 1, 6, now);

    int saw_pps_ptf_0xde = 0;
    for (unsigned step = 0; step < 64; ++step) {
        uint8_t req[SHENG_CHARGE_REQUEST_BYTES];
        uint32_t n = sheng_charge_auth_next(&a, now, req);
        if (!n) {
            assert(a.state != ChargeHostRole);
            uint32_t w = sheng_charge_auth_wait_ms(&a, now);
            if (!w) break;
            now += w;
            continue;
        }
        const uint32_t op = get32(req + 8);
        const uint32_t prop = get32(req + (n == 24 ? 16 : 12));
        /* Single-cell Xiaomi 13 invariants: never probe slave FG 0xa5, OOB 0xe7, dual-CP 0x1c/0x1e, or 0x31 */
        assert(prop != 0xa5u && prop != 0xe7u && prop != 0x1cu && prop != 0x1eu && prop != 0x31u);
        if (prop == 0xdeu) saw_pps_ptf_0xde = 1;
        uint32_t val = 0;
        if (prop == 0x03u) val = 1u;          /* FG1 already authentic */
        else if (prop == 0x19u) val = 0x08019096u; /* Fixed 5V PDO (NOT PPS APDO) */
        else if (prop == 0x17u) val = 0u;     /* No Xiaomi SVID on Mac USB port */
        reply_scalar(&a, op, prop, val, 0, now);
    }
    assert(a.state == ChargeDone);
    assert(a.host_role_tried == 0);
    assert(saw_pps_ptf_0xde == 1);

    /* 2. PPS APDO PDO2 ((pdo2 >> 30) == 3, e.g. 0xC901903C) with SVID == 0 enters ChargeHostRole on retry 3
     *    and cleanly aborts to ChargeDiagnostics/ChargeFailed when host_ready == -16 (-EBUSY). */
    sheng_charge_auth_init(&a, &crypto);
    now = 1000;
    sheng_charge_auth_observe(&a, 1, 6, now);
    int entered_host_role = 0;
    for (unsigned step = 0; step < 64; ++step) {
        if (a.state == ChargeHostRole) {
            entered_host_role = 1;
            a.host_ready = -16; /* USB host guard -EBUSY */
        }
        uint8_t req[SHENG_CHARGE_REQUEST_BYTES];
        uint32_t n = sheng_charge_auth_next(&a, now, req);
        if (!n) {
            uint32_t w = sheng_charge_auth_wait_ms(&a, now);
            if (!w) break;
            now += w;
            continue;
        }
        const uint32_t op = get32(req + 8);
        const uint32_t prop = get32(req + (n == 24 ? 16 : 12));
        assert(prop != 0xa5u);
        uint32_t val = 0;
        if (prop == 0x03u) val = 1u;
        else if (prop == 0x19u) val = 0xC901903Cu; /* USB-PD 3.0 PPS APDO */
        else if (prop == 0x17u) val = 0u;
        reply_scalar(&a, op, prop, val, 0, now);
    }
    assert(entered_host_role == 1);
    assert(a.state == ChargeFailed && a.result == -16);

    printf("PASS: charge_auth_host (single-cell FG1, PPS-gated HostRole, -EBUSY abort, 0xde PTF)\n");
    return 0;
}
