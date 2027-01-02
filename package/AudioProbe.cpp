// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel audio & haptics backend for Xiaomi 13 (fuxi, SM8550):
//   - NativeIOA2Audio (IOAudio2Device: Speaker, Receiver, HPMic, Actuator -> CoreAudio / CoreHaptics)
//   - QcomCs35l41Audio (dual CS35L41 amps on QUP2 SE0 0x42/0x40, reset eGPIO 182/183, GPIO 68 earpiece switch)
//   - QcomPmicHaptics (PM8550B HAP525_HV LRA wired directly via NativeIOA2ActuatorOps)
//   - AudioReach GPR playback/capture + VCPM cellular voice call callbacks (QcomSdx70Baseband)
//   - WCD9385 TX SoundWire microphone bring-up (AMIC1 / MICBIAS1 / ldob15 + bobb1)
//   - Shared FastRPC GLINK channel ("fastrpcglink-apps-dsp") hosting audiopd & QcomQshSensors
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/sched.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "GeniI2c.h"
#include "TouchBoard.h"
#include "SmmuBypass.h"
#include "QcomRpmh.h"
#include "NativeIOA2Audio.h"
#include "QcomCs35l41.h"
#include "QcomFuxiAudioRt.h"
#include "QcomPmicHapticsActuator.h"
#include "QcomSdx70Baseband.h"
#include "FuxiAudioCapture.h"
}
#include "AppsSmmuLock.h"
#include "FuxiVoiceGraphData.h"
#include "FuxiVoiceAltData.h"

extern "C" bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t) __attribute__((weak_import));
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void *parameter, integer_t priority, thread_t *new_thread);
extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));

extern "C" {
volatile int32_t native_audio_stats[16];
volatile int32_t native_audio_service[10];
volatile int32_t native_audio_passed;
volatile uint32_t native_audio_amps[QCOM_CS35L41_AMP_COUNT][4];
volatile int32_t native_mic_stats[16];
volatile uint32_t native_mic_regs[16];
volatile int32_t native_mic_capture[8];
volatile uint64_t native_audio_pa;
volatile uint32_t sheng_audio_mic_active;
volatile uint32_t sheng_audio_muted;
extern char native_adsp_text[96];
volatile unsigned fuxi_call_mics = 1;     // kern.fuxi_call_mics: 0 leaves the microphones of a call unconnected, from the next call on
extern unsigned long gPhysBase, gPhysSize;
extern uint64_t kvtophys(uint64_t va);
extern int native_ram_block_gpu_addon(const uint8_t **, uint64_t *) __attribute__((weak_import));
}

namespace {
constexpr uint32_t kIntentSize = 512, kIntentCount = 20, kRing = 64, kMessage = 256;
constexpr uint32_t kPort = 0x2001;
constexpr uint32_t kVoicePort = 0x2011;
constexpr uint32_t kRate = NATIVE_IOA2_RATE;
constexpr uint32_t kChannels = 2u;
// AID8023 VPVX uplink_built_in_mic_hardware.dspg splits the built-in HPMic into 4
// channel paths (ChannelSplitterBox MicSplit); the hardware stream must be 4ch or
// every CS call fails with "MicSplit input has 1 channels but output has 4 channels".
// WCD9385 AMIC1 is mono, so each captured sample is duplicated across all 4 channels.
constexpr uint32_t kMicChannels = 4u;
constexpr uint32_t kPeriodFrames = 480u;                  // 10 ms @ 48 kHz
constexpr uint32_t kPeriodBytes = kPeriodFrames * kChannels * 2u;
constexpr uint32_t kReadLagFrames = 1440u;                // 30 ms steady read lag behind CoreAudio write frontier
constexpr uint32_t kSlots = 12u;
constexpr uint32_t kBufferBytes = 64u * 1024u;
constexpr uint32_t kInFlight = 6u;
constexpr uint32_t kKeepMs = 5000u;
constexpr uint32_t kCapBytes = kPeriodFrames * 2u;
// Capture slots live in 0x6000..0x7dff, disjoint from the voice OOB scratch
// window at 0x8000..0xffff.  At 0x8000 an in-flight capture read completion
// could overwrite the ACDB graph payload APM is fetching (TX graph open
// returned status=1 right after capture was quiesced).
constexpr uint32_t kCapOffset = 24u * 1024u;
constexpr uint32_t kCapSlots = 8u;
const uint32_t kMicUp[2] = {AR_SG_MIC, AR_SG_CAPTURE};
const uint32_t kMicDown[2] = {AR_SG_CAPTURE, AR_SG_MIC};

constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSmmu = 0x15000000ULL;
constexpr uint64_t kSeQup2Se0 = QCOM_CS35L41_I2C_SE_BASE;
constexpr uint32_t kVote1 = 0x52008, kVote1Bits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 27);
constexpr uint32_t kVote2 = 0x52010, kVote2Bits = 0x1fu;
constexpr uint32_t kHalts[] = {0x2327c, 0x23280, 0x23284, 0x23294, 0x1861c, 0x233cc, 0x233d0, 0x233d4, 0x23004, 0x1e004};
constexpr uint32_t kRcgQup2Se0 = 0x1e010;
constexpr unsigned kI2sPins[] = {121, 122, 123, 124};
constexpr unsigned kI2cPins[] = {QCOM_CS35L41_I2C_SDA_GPIO, QCOM_CS35L41_I2C_SCL_GPIO};
constexpr unsigned kResetPins[] = {QCOM_CS35L41_RST_GPIO_TOP, QCOM_CS35L41_RST_GPIO_BOTTOM};
constexpr uint16_t kStreams[] = {0x1001, 0x1081, 0x1061};
constexpr uint32_t kSclCounters = (5u << 20) | (11u << 10) | 22u, kClkCfg = (2u << 4) | 1u;
constexpr uint64_t kLowBuffer = 0xd0000000ULL;

constexpr uint64_t kLpassTlmm = 0x06e80000ULL, kLpassSlew = 0x07250000ULL + 0xa000,
                   kTxMacro = 0x06ae0000ULL, kVaMacro = 0x06d44000ULL, kSwrTx = 0x06d30000ULL;
constexpr unsigned kWcdResetPin = 108;
/* The capture region (0x8000..0x10000, 32 KiB) is quiesced while cellular
 * voice owns the DSP, so it doubles as the APM out-of-band payload scratch for
 * GRAPH_OPEN / SET_CFG / REGISTER_CFG / GRAPH_CLOSE. Each command copies one
 * payload, sends it, and synchronously waits for its APM basic result before
 * reusing the buffer. */
constexpr uint32_t kVoiceOobBase = 0x8000u;
constexpr uint32_t kVoiceOobBytes = 0x8000u;
constexpr unsigned kTxVariantCount = 17u;
static_assert(FUXI_VOICE_GRAPH_MAX_BLOB_BYTES <= kVoiceOobBytes, "voice graph payload exceeds OOB window");

struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };
bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t granule = PAGE_SIZE;
    const uint64_t offset = phys & (granule - 1u);
    const uint64_t span = (length + offset + granule - 1u) & ~(granule - 1u);
    IODeviceMemory *memory = IODeviceMemory::withRange(phys - offset, span);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress() + offset) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len; a < end; a += line)
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
void zeroDevice(volatile uint8_t *dst, size_t len) {
    for (; len && ((uintptr_t)dst & 7); --len) *dst++ = 0;
    for (; len >= 8; len -= 8, dst += 8) *reinterpret_cast<volatile uint64_t *>(dst) = 0;
    for (; len; --len) *dst++ = 0;
    __asm__ volatile("dsb sy" ::: "memory");
}
void copyToDevice(volatile uint8_t *dst, const void *srcPtr, size_t len) {
    const uint8_t *src = static_cast<const uint8_t *>(srcPtr);
    for (; len && ((uintptr_t)dst & 7); --len) *dst++ = *src++;
    for (; len >= 8; len -= 8, dst += 8, src += 8) {
        uint64_t word;
        memcpy(&word, src, sizeof word);
        *reinterpret_cast<volatile uint64_t *>(dst) = word;
    }
    for (; len; --len) *dst++ = *src++;
}
uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
uint32_t smmuRd(void *ctx, unsigned o) { return rd32(reinterpret_cast<uintptr_t>(ctx), o); }
void smmuWr(void *ctx, unsigned o, uint32_t v) { wr32(reinterpret_cast<uintptr_t>(ctx), o, v); }
uint64_t nowMs() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }
void fail(int step) { native_audio_stats[0] = -step; }
void stage(int step) { native_audio_stats[0] = step; }

struct Audio {
    Region gccLow, gcc18, gcc1e, gcc23, gccVote, smmu, se;
    Region txMacro;
    Region pins[16];
    unsigned pinCount;
    Region rcvSwitchPin;
    Region resetPins[2];
    GeniI2c bus;
    QcomCs35l41Controller amps;
    QcomFuxiAudioRt rt;
    NativeIOA2SharedState *ioa2;
    Region low;
    uint8_t *bufferVa;
    uint64_t bufferPa;
    uint64_t dspAddr;
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    struct { uint32_t length; uint64_t host; uint8_t data[kMessage]; } ring[kRing];
    uint32_t ringHead, ringCount, token, handle;
    volatile uint32_t up;
    volatile uint32_t wakeSeq;
    volatile uint32_t sleepRequested, sleepSeq, sleepAcked;
    volatile uint32_t serving;
    uint32_t mode;
    bool running, statusRead, micReady, capturing, micGraphsOpen;
    int selftestRc, selftestIdleRc, selftestSnapSt1;
    uint32_t selftestSnapRx, selftestSnapTx;
    int selftestRc2, selftestIdleRc2, selftestSnapSt1b;
    uint32_t selftestSnapRx2, selftestSnapTx2;
    uint8_t txOpenVariant;    /* TX GRAPH_OPEN payload transform selected for live calls */
    uint8_t txDiagVariant;    /* transform requested by boot selftest candidate loop */
    uint8_t txDiagOverride;
    uint64_t selftestReportAt;
    bool selftestReportPending;
    bool wantOutput, dmaLatched, fadeInPending, fadeOutPending;
    uint32_t activeRoute;
    uint32_t outActiveEpoch;
    uint32_t inActiveEpoch;
    uint32_t pacedStreak;
    uint64_t outAnchorHost, inAnchorHost, lastWriteDoneHost, pacedMinTicks;
    uint64_t next, done, first, readPos;
    uint64_t stopAsked;
    uint32_t inFlight;
    uint64_t capNext, capDone, capPos;
    uint32_t capInFlight;
    FuxiCapStream capStream;
};
Audio *gAudioPtr;
#define gAudio (*gAudioPtr)

void wakeLoop() {
    if (!gAudioPtr) return;
    __atomic_fetch_add(&gAudio.wakeSeq, 1u, __ATOMIC_ACQ_REL);
    thread_wakeup((event_t)&gAudio.ringCount);
}

void dspState(void *, int up) {
    __atomic_store_n(&gAudio.up, up ? 1u : 0u, __ATOMIC_RELEASE);
    wakeLoop();
}
void dspReceive(void *, const uint8_t *data, uint32_t length) {
    const uint64_t rxHost = mach_absolute_time();
    IOSimpleLockLock(gAudio.ringLock);
    if (gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length < kMessage ? length : kMessage;
        slot.host = rxHost;
        memcpy(slot.data, data, slot.length);
        gAudio.ringCount++;
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    thread_wakeup((event_t)&gAudio.ringCount);
}

bool nextAnswer(ArAnswer &a, uint32_t ms, const uint32_t *seenWake = nullptr, uint64_t *outHost = nullptr) {
    const uint64_t end = nowMs() + ms;
    for (;;) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        uint64_t rxHost = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            rxHost = slot.host;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            if (outHost) *outHost = rxHost ? rxHost : mach_absolute_time();
            return true;
        }
        if (seenWake && __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE) != *seenWake) return false;
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        assert_wait_deadline((event_t)&gAudio.ringCount, THREAD_UNINT, deadline);
        IOSimpleLockLock(gAudio.ringLock);
        const bool pending = (gAudio.ringCount != 0u) ||
            (seenWake && __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE) != *seenWake);
        IOSimpleLockUnlock(gAudio.ringLock);
        if (pending) clear_wait(current_thread(), THREAD_AWAKENED);
        else (void)thread_block(THREAD_CONTINUE_NULL);
        if (seenWake && __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE) != *seenWake) return false;
    }
}

bool sendPkt(const uint8_t *packet, uint32_t length) {
    return length && gAudio.channel && sheng_adsp_send && sheng_adsp_send(gAudio.channel, packet, length) == 0;
}

void handle(const ArAnswer &a, uint64_t rxHost);
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    if (!sendPkt(packet, length)) return false;
    ArAnswer a;
    uint64_t rxHost = 0;
    const uint64_t end = nowMs() + 2000;
    while (nowMs() < end) {
        if (!nextAnswer(a, 2000, nullptr, &rxHost)) break;
        if (a.opcode == AR_OP_MEM_MAP_DONE && opcode == AR_OP_MEM_MAP) {
            gAudio.handle = a.handle;
            native_audio_stats[3] = (int32_t)a.handle;
            return true;
        }
        if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == opcode) {
            native_audio_stats[1] = (int32_t)a.status;
            return a.status == 0;
        }
        if ((a.opcode == AR_OP_PRM_REQUEST_DONE && opcode == AR_OP_PRM_REQUEST) ||
            (a.opcode == AR_OP_PRM_RELEASE_DONE && opcode == AR_OP_PRM_RELEASE)) {
            native_mic_stats[1] = (int32_t)a.status;
            return a.status == 0;
        }
        if (gAudio.serving && (a.opcode == AR_OP_WRITE_DONE || a.opcode == AR_OP_READ_DONE)) {
            handle(a, rxHost);
            native_audio_passed = native_audio_passed + 1;
        }
    }
    native_audio_stats[1] = -60;
    return false;
}

void recoverBus() {
    const uintptr_t se = gAudio.se.va;
    auto waitBit = [se](uint32_t bit) {
        for (unsigned i = 0; i < 500; ++i) { if (rd32(se, GENI_M_IRQ_STATUS) & bit) return true; IODelay(20); }
        return false;
    };
    wr32(se, GENI_M_CMD_CTRL, GENI_CMD_CTRL_CANCEL);
    if (!waitBit(GENI_M_CMD_CANCEL)) {
        wr32(se, GENI_M_CMD_CTRL, GENI_CMD_CTRL_ABORT);
        (void)waitBit(GENI_M_CMD_ABORT);
    }
    wr32(se, GENI_M_IRQ_CLEAR, 0xffffffffu);
    gAudio.bus.phase = GeniIdle;
}

int cs35I2cXfer(void *, uint8_t addr, const uint8_t *tx, uint32_t txLen, uint8_t *rx, uint32_t rxLen) {
    GeniI2c &g = gAudio.bus;
    g.address = addr;
    const int started = rxLen ? geni_i2c_start_read_bytes(&g, tx, txLen, rxLen)
                              : geni_i2c_start_write_bytes(&g, tx, txLen);
    if (started) return -1;
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) {
                if (rx && rxLen) {
                    for (uint32_t b = 0; b < rxLen && b < 4u; ++b) {
                        rx[b] = static_cast<uint8_t>((g.rx >> (b * 8u)) & 0xffu);
                    }
                }
                return 0;
            }
            if (r == GeniFailed) {
                native_audio_stats[13] = native_audio_stats[13] + 1;
                recoverBus();
                return -1;
            }
            IODelay(20);
        }
        if (geni_i2c_timeout(&g) != GeniPending) break;
        --stageLeft;
    }
    native_audio_stats[13] = native_audio_stats[13] + 1;
    recoverBus();
    return -1;
}

int cs35GpioSet(void *, uint32_t gpio, bool high) {
    if (gpio == QCOM_CS35L41_RCV_SWITCH_GPIO && gAudio.rcvSwitchPin.va) {
        wr32(gAudio.rcvSwitchPin.va, 4, high ? (1u << 1) : 0u);
        return 0;
    }
    if (gpio == QCOM_CS35L41_RST_GPIO_TOP && gAudio.resetPins[0].va) {
        wr32(gAudio.resetPins[0].va, 4, high ? (1u << 1) : 0u);
        return 0;
    }
    if (gpio == QCOM_CS35L41_RST_GPIO_BOTTOM && gAudio.resetPins[1].va) {
        wr32(gAudio.resetPins[1].va, 4, high ? (1u << 1) : 0u);
        return 0;
    }
    return -1;
}

void cs35DelayMs(void *, uint32_t ms) { IOSleep(ms); }

bool waitVoiceGraphResult(uint32_t opcode, uint32_t token, int *out_status);
static volatile int gVoiceStartFail;
int rtGprSend(void *, const uint8_t *pkt, uint32_t len) {
    const bool ok = sendPkt(pkt, len);
    if (!ok || len < 24u) return ok ? 0 : -1;
    uint32_t op = 0, token = 0;
    for (unsigned i = 0; i < 4; ++i) {
        op |= (uint32_t)pkt[20u + i] << (8u * i);
        token |= (uint32_t)pkt[16u + i] << (8u * i);
    }
    if (op != AR_OP_WRITE && op != AR_OP_READ) {
        if (op == AR_OP_SET_CFG && len >= 48u)
            IOLog("[fuxi-voice] gpr tx tok=%u op=%#x iid=%u pid=%#x len=%u\n", token, op,
                  (unsigned)(pkt[40] | pkt[41] << 8 | pkt[42] << 16 | pkt[43] << 24),
                  (unsigned)(pkt[44] | pkt[45] << 8 | pkt[46] << 16 | pkt[47] << 24), len);
        else
            IOLog("[fuxi-voice] gpr tx tok=%u op=%#x len=%u\n", token, op, len);
        if (op == AR_OP_SET_CFG && len >= 64u) {
            auto le32 = [pkt](unsigned off) -> uint32_t {
                return (uint32_t)pkt[off] | ((uint32_t)pkt[off + 1u] << 8) |
                       ((uint32_t)pkt[off + 2u] << 16) | ((uint32_t)pkt[off + 3u] << 24);
            };
            const uint32_t iid = le32(40u), pid = le32(44u);
            if (pid == QCOM_VCPM_PID_VSID)
                IOLog("[fuxi-voice] gpr vsid tok=%u vsid=%#x\n", token, le32(56u));
            else if (pid == QCOM_VCPM_PID_VOICE_TX_CH)
                IOLog("[fuxi-voice] gpr txch tok=%u vsid=%#x ch=%u\n", token, le32(56u), le32(60u));
            else if (pid == QCOM_VCPM_PID_CAL_KEYS)
                IOLog("[fuxi-voice] gpr calkeys tok=%u vsid=%#x n=%u\n", token, le32(56u), le32(60u));
            else if (pid == QCOM_AR_PID_MFC_OUTPUT_MEDIA_FMT)
                IOLog("[fuxi-voice] gpr mfcfmt tok=%u iid=%u rate=%u bits=%u ch=%u map=%#x\n",
                      token, iid, le32(56u), le32(60u) & 0xFFFFu, (le32(60u) >> 16) & 0xFFFFu,
                      len >= 68u ? le32(64u) : 0u);
            else if (pid == QCOM_AR_PID_HW_EP_MF)
                IOLog("[fuxi-voice] gpr hwepmf tok=%u iid=%u rate=%u bits=%u ch=%u fmt=%u\n",
                      token, iid, le32(56u), le32(60u) & 0xFFFFu, (le32(60u) >> 16) & 0xFFFFu,
                      le32(64u));
        }
    }
    /* Serialize in-band APM commands like GSL: wait for each basic result before
     * the next command (PREPARE -> wait -> START etc.) and log the status. */
    if ((op & 0xffff0000u) == 0x01000000u) {
        int status = -1;
        bool got = waitVoiceGraphResult(op, token, &status);
        if (got)
            IOLog("[fuxi-voice] gpr sx tok=%u op=%#x status=%d\n", token, op, status);
        else
            IOLog("[fuxi-voice] gpr sx tok=%u op=%#x timeout\n", token, op);
        /* APM intermittently returns EFAILURE(1) for the first GRAPH_START after
         * PREPARE even with serialized commands (latch17 probe showed an
         * immediate retry with a fresh token returns 0). Retry a failed START
         * up to twice so the graph actually starts on live calls. */
        if (op == QCOM_AR_OP_GRAPH_START && (!got || status != 0)) {
            for (unsigned attempt = 1; attempt <= 2u && (!got || status != 0); ++attempt) {
                IOSleep(5);
                uint8_t retry[128];
                const uint32_t retryLen = len < sizeof retry ? len : (uint32_t)sizeof retry;
                memcpy(retry, pkt, retryLen);
                static uint32_t retrySeq;
                const uint32_t retryTok = 0x75000000u + (++retrySeq);
                for (unsigned i = 0; i < 4; ++i)
                    retry[16u + i] = (uint8_t)(retryTok >> (8u * i));
                if (!sendPkt(retry, retryLen)) {
                    got = false;
                    IOLog("[fuxi-voice] gpr start retry=%u tok=%u send failed\n", attempt, retryTok);
                    break;
                }
                status = -1;
                got = waitVoiceGraphResult(op, retryTok, &status);
                if (got && status == 0) {
                    IOLog("[fuxi-voice] gpr start retry=%u tok=%u op=%#x status=0\n",
                          attempt, retryTok, op);
                    break;
                }
                IOLog("[fuxi-voice] gpr start retry=%u tok=%u op=%#x %sstatus=%d\n",
                      attempt, retryTok, op, got ? "" : "timeout ", status);
            }
        }
        if (op == QCOM_AR_OP_GRAPH_START && (!got || status != 0))
            gVoiceStartFail = got ? status : -1;
    }
    return 0;
}

void logBasicResult(const ArAnswer &a) {
    if (a.status) native_audio_stats[1] = (int32_t)a.status;
    if (a.status || a.result_opcode == QCOM_AR_OP_GRAPH_OPEN ||
        a.result_opcode == QCOM_AR_OP_GRAPH_PREPARE ||
        a.result_opcode == QCOM_AR_OP_GRAPH_START ||
        a.result_opcode == QCOM_AR_OP_GRAPH_STOP ||
        a.result_opcode == QCOM_AR_OP_GRAPH_CLOSE ||
        a.result_opcode == QCOM_AR_OP_SET_CFG ||
        a.result_opcode == QCOM_AR_OP_REGISTER_CFG) {
        IOLog("[fuxi-voice] gpr rsp tok=%u op=%#x status=%u\n",
              a.token, a.result_opcode, a.status);
    }
}

/* Wait synchronously for one out-of-band command's APM basic result while the
 * audio worker thread owns GPR. Other control results are logged in order;
 * playback/capture completions (if any) are dispatched normally. */
bool waitVoiceGraphResult(uint32_t opcode, uint32_t token, int *out_status) {
    const uint64_t end = nowMs() + 5000u;
    while (nowMs() < end) {
        ArAnswer a;
        uint64_t rxHost = 0;
        if (!nextAnswer(a, 20, nullptr, &rxHost)) continue;
        if (a.opcode == AR_OP_WRITE_DONE || a.opcode == AR_OP_READ_DONE) {
            handle(a, rxHost);
            continue;
        }
        if (a.opcode == GPR_OP_BASIC_RESULT) {
            logBasicResult(a);
            if (a.result_opcode == opcode && a.token == token) {
                if (out_status) *out_status = (int)a.status;
                return true;
            }
        }
    }
    return false;
}

/* In-band APM graph management command with a synchronous basic-result wait
 * (diagnostic/selftest path; identical wire format to QcomFuxiAudioRt). */
int sendVoiceGraphListSync(uint32_t opcode, const uint32_t *sgs, unsigned n, const char *label) {
    uint8_t pkt[256];
    if (!gAudio.channel || !sgs || !n || n > 16u) return -2;
    const uint32_t body = 4u + 4u * n;
    const uint32_t aligned = (body + 7u) & ~7u;
    const uint32_t total = 24u + 16u + 16u + aligned;
    if (total > sizeof pkt) return -2;
    memset(pkt, 0, total);
    static uint32_t seq;
    const uint32_t token = 0x76000000u + (++seq);
    auto w32 = [&pkt](uint32_t off, uint32_t v) {
        pkt[off] = (uint8_t)v; pkt[off + 1u] = (uint8_t)(v >> 8);
        pkt[off + 2u] = (uint8_t)(v >> 16); pkt[off + 3u] = (uint8_t)(v >> 24);
    };
    w32(0u, (0u & 0xfu) | ((24u / 4u) << 4) | (total << 8));
    w32(4u, 2u | (3u << 8));
    w32(8u, gAudio.rt.gpr_src_port ? gAudio.rt.gpr_src_port : kVoicePort);
    w32(12u, 1u);
    w32(16u, token);
    w32(20u, opcode);
    w32(36u, 16u + aligned);
    w32(40u, 1u);
    w32(44u, QCOM_AR_PID_SG_LIST);
    w32(48u, body);
    w32(52u, 0u);
    w32(56u, n);
    for (unsigned i = 0; i < n; ++i) w32(60u + 4u * i, sgs[i]);
    if (!sendPkt(pkt, total)) {
        IOLog("[fuxi-voice] sync %s op=%#x send failed\n", label, opcode);
        return -1;
    }
    int status = -1;
    if (!waitVoiceGraphResult(opcode, token, &status)) {
        IOLog("[fuxi-voice] sync %s op=%#x timeout\n", label, opcode);
        return -1;
    }
    IOLog("[fuxi-voice] sync %s op=%#x status=%d\n", label, opcode, status);
    return status == 0 ? 0 : -1;
}

/* TX voice GRAPH_OPEN payload transforms.
 * RX ACDB graphs open cleanly while both TX graphs return APM status=1.
 * TX blobs differ by carrying two non-APM VCPM config params inside the APM
 * command stream and by MODULE_CONN links to module instances from other
 * voice graphs.  The boot selftest tries these transforms in order and caches
 * the first one APM accepts for live calls. */
constexpr unsigned kMaxOpenParams = 96u;
constexpr unsigned kMaxOpenMods = 160u;
constexpr uint32_t kOpenXformCap = 8192u;
struct VoiceOpenSpan { uint32_t off, step, iid, pid, psz; };
uint8_t sOpenOut[kOpenXformCap];
uint8_t sOpenConn[1024];
uint8_t sOpenVcpm[512];
uint8_t sSanConn[1024];
uint8_t sSanLink[1024];

uint32_t rawRd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
void rawWr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
bool parseOpenSpans(const uint8_t *src, uint32_t size, VoiceOpenSpan *sp, unsigned *count) {
    uint32_t off = 0; unsigned n = 0;
    while (off + 16u <= size) {
        if (n >= kMaxOpenParams) return false;
        const uint32_t psz = rawRd32(src + off + 8u);
        const uint32_t step = (16u + psz + 7u) & ~7u;
        if (step < 16u || step > size - off) return false;
        sp[n].off = off; sp[n].step = step; sp[n].iid = rawRd32(src + off);
        sp[n].pid = rawRd32(src + off + 4u); sp[n].psz = psz;
        ++n; off += step;
    }
    if (off != size || !n) return false;
    *count = n; return true;
}
unsigned collectOpenModuleIids(const uint8_t *src, const VoiceOpenSpan *sp, unsigned n,
                               uint32_t *mods, unsigned cap) {
    unsigned out = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (sp[i].iid != 1u || sp[i].pid != 0x08001002u || sp[i].psz < 4u) continue;
        const uint8_t *body = src + sp[i].off + 16u;
        const uint32_t lists = rawRd32(body);
        uint32_t q = 4u;
        for (uint32_t l = 0; l < lists && q + 12u <= sp[i].psz; ++l) {
            const uint32_t nm = rawRd32(body + q + 8u);
            q += 12u;
            if (nm > (sp[i].psz - q) / 8u) break;
            for (uint32_t m = 0; m < nm; ++m) {
                const uint32_t iid = rawRd32(body + q + 4u);
                q += 8u;
                if (out < cap) mods[out++] = iid;
            }
        }
    }
    return out;
}
bool openModPresent(const uint32_t *mods, unsigned n, uint32_t iid) {
    for (unsigned i = 0; i < n; ++i) if (mods[i] == iid) return true;
    return false;
}
/* Variant 16: sanitize a voice GRAPH_OPEN payload for APM's graph validator.
 * The stock Tutu RX/TX open blobs carry connections and control links to module
 * instances that belong to other voice graphs (RX/other profiles), plus several
 * alternative sources wired to the same input port.  APM rejects these with
 * EFAILURE/duplicate: external data connections create boundary ports that do
 * not match the other graph's open (or collide inside one open), duplicate
 * input ports collide, and control links reuse the same (module, port) pair
 * three times.  Keep only data connections and control links whose two
 * endpoints exist in this graph and whose ports are not already used.  The
 * VCPM voice-config params (iid=4) stay in place. */
struct SanPortUse { uint32_t iid, port; };
uint32_t transformGraphOpenSanitize(const uint8_t *src, uint32_t size,
                                 uint8_t *dst, uint32_t cap) {
    if (!src || !dst || size > cap) return 0;
    VoiceOpenSpan sp[kMaxOpenParams]; unsigned nsp = 0;
    if (!parseOpenSpans(src, size, sp, &nsp)) return 0;
    uint32_t mods[kMaxOpenMods];
    const unsigned nmods = collectOpenModuleIids(src, sp, nsp, mods, kMaxOpenMods);
    SanPortUse usedOut[128], usedIn[128], usedCtrl[256];
    unsigned nOut = 0, nIn = 0, nCtrl = 0;
    auto used = [](const SanPortUse *a, unsigned n, uint32_t iid, uint32_t port) {
        for (unsigned i = 0; i < n; ++i)
            if (a[i].iid == iid && a[i].port == port) return true;
        return false;
    };
    auto mark = [](SanPortUse *a, unsigned *n, unsigned cap, uint32_t iid, uint32_t port) {
        if (*n < cap) { a[*n].iid = iid; a[*n].port = port; ++*n; }
    };
    uint32_t out = 0;
    auto emit = [&](const uint8_t *q, uint32_t len) -> bool {
        if (!len) return true;
        if (out + len > cap) return false;
        memcpy(dst + out, q, len);
        out += len;
        return true;
    };
    for (unsigned i = 0; i < nsp; ++i) {
        const VoiceOpenSpan &s = sp[i];
        if (s.iid != 1u || s.pid != 0x08001004u) {
            if (s.iid == 1u && s.pid == 0x08001061u) {
                if (s.psz < 4u) return 0;
                const uint8_t *body = src + s.off + 16u;
                const uint32_t cnt = rawRd32(body);
                memset(sSanLink, 0, sizeof(sSanLink));
                uint32_t q = 4u, kept = 0, written = 0;
                for (uint32_t c = 0; c < cnt; ++c) {
                    const uint32_t start = q;
                    if (q + 20u > s.psz) return 0;
                    const uint32_t p1 = rawRd32(body + q);
                    const uint32_t port1 = rawRd32(body + q + 4u);
                    const uint32_t p2 = rawRd32(body + q + 8u);
                    const uint32_t port2 = rawRd32(body + q + 12u);
                    const uint32_t np = rawRd32(body + q + 16u);
                    q += 20u;
                    for (uint32_t k = 0; k < np; ++k) {
                        if (q + 8u > s.psz) return 0;
                        const uint32_t psz = rawRd32(body + q + 4u);
                        if (psz > s.psz - q - 8u) return 0;
                        q += 8u + psz;
                    }
                    if (q < start || q > s.psz) return 0;
                    if (!openModPresent(mods, nmods, p1) || !openModPresent(mods, nmods, p2)) continue;
                    if (used(usedCtrl, nCtrl, p1, port1) || used(usedCtrl, nCtrl, p2, port2)) continue;
                    const uint32_t len = q - start;
                    if (20u + written + len > sizeof(sSanLink) - 16u) return 0;
                    memcpy(sSanLink + 20u + written, body + start, len);
                    written += len;
                    ++kept;
                    mark(usedCtrl, &nCtrl, 256u, p1, port1);
                    mark(usedCtrl, &nCtrl, 256u, p2, port2);
                }
                if (!kept) continue;
                rawWr32(sSanLink + 0u, 1u);
                rawWr32(sSanLink + 4u, 0x08001061u);
                rawWr32(sSanLink + 8u, 4u + written);
                rawWr32(sSanLink + 12u, 0u);
                rawWr32(sSanLink + 16u, kept);
                const uint32_t step = (16u + 4u + written + 7u) & ~7u;
                if (step > sizeof(sSanLink)) return 0;
                if (!emit(sSanLink, step)) return 0;
                continue;
            }
            if (!emit(src + s.off, s.step)) return 0;
            continue;
        }
        /* MODULE_CONN: keep only connections whose endpoints are both in this graph. */
        if (s.psz < 4u) return 0;
        const uint8_t *body = src + s.off + 16u;
        const uint32_t cnt = rawRd32(body);
        if (4u + 16u * cnt > s.psz) return 0;
        memset(sSanConn, 0, sizeof(sSanConn));
        uint32_t kept = 0;
        for (uint32_t c = 0; c < cnt; ++c) {
            const uint8_t *cp = body + 4u + 16u * c;
            const uint32_t from = rawRd32(cp);
            const uint32_t outPort = rawRd32(cp + 4u);
            const uint32_t to = rawRd32(cp + 8u);
            const uint32_t inPort = rawRd32(cp + 12u);
            if (!openModPresent(mods, nmods, from) || !openModPresent(mods, nmods, to)) continue;
            if (used(usedOut, nOut, from, outPort) || used(usedIn, nIn, to, inPort)) continue;
            if (20u + 16u * kept + 16u > sizeof(sSanConn)) return 0;
            memcpy(sSanConn + 20u + 16u * kept, cp, 16u);
            ++kept;
            mark(usedOut, &nOut, 128u, from, outPort);
            mark(usedIn, &nIn, 128u, to, inPort);
        }
        if (!kept) continue;
        rawWr32(sSanConn + 0u, 1u);
        rawWr32(sSanConn + 4u, 0x08001004u);
        rawWr32(sSanConn + 8u, 4u + 16u * kept);
        rawWr32(sSanConn + 12u, 0u);
        rawWr32(sSanConn + 16u, kept);
        const uint32_t step = (16u + 4u + 16u * kept + 7u) & ~7u;
        if (step > sizeof(sSanConn)) return 0;
        if (!emit(sSanConn, step)) return 0;
    }
    return out;
}
uint32_t transformTxOpenPayload(const uint8_t *src, uint32_t size, unsigned variant,
                                uint8_t *dst, uint32_t cap) {
    if (!variant || !src || !dst || size > cap) return 0;
    if (variant == 16u) return transformGraphOpenSanitize(src, size, dst, cap);
    VoiceOpenSpan sp[kMaxOpenParams]; unsigned nsp = 0;
    if (!parseOpenSpans(src, size, sp, &nsp)) return 0;
    uint32_t mods[kMaxOpenMods];
    const unsigned nmods = collectOpenModuleIids(src, sp, nsp, mods, kMaxOpenMods);
    unsigned pruneMode = 0;   /* 0 none, 1 missing src/dst, 2 missing src only */
    bool moveNonApm = false, canonical = false, stripNonApm = false;
    bool mergeVcpm = false, keepFirstVcpm = false;
    switch (variant) {
    case 1: moveNonApm = true; break;
    case 2: canonical = true; break;
    case 3: pruneMode = 1; break;
    case 4: pruneMode = 1; moveNonApm = true; break;
    case 5: pruneMode = 1; canonical = true; break;
    case 6: pruneMode = 2; moveNonApm = true; break;
    case 7: pruneMode = 2; canonical = true; break;
    case 8: stripNonApm = true; break;
    case 9: stripNonApm = true; canonical = true; break;
    case 10: mergeVcpm = true; break;
    case 11: mergeVcpm = true; moveNonApm = true; break;
    case 12: mergeVcpm = true; canonical = true; break;
    case 13: mergeVcpm = true; pruneMode = 1; canonical = true; break;
    case 14: keepFirstVcpm = true; canonical = true; break;
    case 15: mergeVcpm = true; pruneMode = 1; moveNonApm = true; break;
    default: return 0;
    }
    unsigned vcpmCount = 0, firstVcpm = nsp;
    for (unsigned i = 0; i < nsp; ++i)
        if (sp[i].iid != 1u && sp[i].pid == 0x08001162u) {
            if (!vcpmCount) firstVcpm = i;
            ++vcpmCount;
        }
    uint32_t mergedLen = 0;
    if (mergeVcpm) {
        if (vcpmCount < 2u) return 0;
        uint32_t newpsz = 4u;
        for (unsigned i = 0; i < nsp; ++i)
            if (sp[i].iid != 1u && sp[i].pid == 0x08001162u) {
                if (sp[i].psz < 4u) return 0;
                newpsz += sp[i].psz - 4u;
            }
        const uint32_t step = (16u + newpsz + 7u) & ~7u;
        if (step > sizeof(sOpenVcpm)) return 0;
        memset(sOpenVcpm, 0, step);
        rawWr32(sOpenVcpm + 0u, 4u);
        rawWr32(sOpenVcpm + 4u, 0x08001162u);
        rawWr32(sOpenVcpm + 8u, newpsz);
        rawWr32(sOpenVcpm + 12u, 0u);
        rawWr32(sOpenVcpm + 16u, vcpmCount);
        uint32_t w = 20u;
        for (unsigned i = 0; i < nsp; ++i)
            if (sp[i].iid != 1u && sp[i].pid == 0x08001162u) {
                const uint32_t len = sp[i].psz - 4u;
                memcpy(sOpenVcpm + w, src + sp[i].off + 20u, len);
                w += len;
            }
        mergedLen = step;
    }
    uint32_t out = 0;
    auto emit = [&](const uint8_t *q, uint32_t len) -> bool {
        if (!len) return true;
        if (out + len > cap) return false;
        memcpy(dst + out, q, len);
        out += len;
        return true;
    };
    auto emitSpan = [&](unsigned i) -> bool {
        const VoiceOpenSpan &s = sp[i];
        if (s.iid != 1u) {
            if (stripNonApm) return true;
            if (s.pid == 0x08001162u && mergeVcpm) {
                if (i != firstVcpm) return true;
                return emit(sOpenVcpm, mergedLen);
            }
            if (s.pid == 0x08001162u && keepFirstVcpm && i != firstVcpm) return true;
            return emit(src + s.off, s.step);
        }
        if (pruneMode && s.pid == 0x08001004u) {
            if (s.psz < 4u) return false;
            const uint8_t *body = src + s.off + 16u;
            const uint32_t cnt = rawRd32(body);
            if (4u + 16u * cnt > s.psz) return false;
            const uint32_t maxStep = (16u + 4u + 16u * cnt + 7u) & ~7u;
            if (maxStep > sizeof(sOpenConn)) return false;
            memset(sOpenConn, 0, maxStep);
            uint32_t kept = 0;
            for (uint32_t c = 0; c < cnt; ++c) {
                const uint8_t *cp = body + 4u + 16u * c;
                const uint32_t sid = rawRd32(cp), did = rawRd32(cp + 8u);
                const bool bad = (pruneMode == 1u)
                    ? (!openModPresent(mods, nmods, sid) || !openModPresent(mods, nmods, did))
                    : !openModPresent(mods, nmods, sid);
                if (bad) continue;
                memcpy(sOpenConn + 20u + 16u * kept, cp, 16u);
                ++kept;
            }
            if (!kept) return true;
            const uint32_t fsz = 4u + 16u * kept;
            const uint32_t fstep = (16u + fsz + 7u) & ~7u;
            rawWr32(sOpenConn + 0u, 1u);
            rawWr32(sOpenConn + 4u, 0x08001004u);
            rawWr32(sOpenConn + 8u, fsz);
            rawWr32(sOpenConn + 12u, 0u);
            rawWr32(sOpenConn + 16u, kept);
            return emit(sOpenConn, fstep);
        }
        return emit(src + s.off, s.step);
    };
    if (canonical) {
        static const uint32_t rankPid[] = {0x08001001u, 0x08001000u, 0x08001002u,
                                           0x08001003u, 0x08001004u, 0x08001061u};
        for (unsigned rank = 0; rank < 8u; ++rank) {
            for (unsigned i = 0; i < nsp; ++i) {
                unsigned r;
                if (sp[i].iid != 1u) r = 7u;
                else {
                    r = 6u;
                    for (unsigned k = 0; k < 6u; ++k)
                        if (sp[i].pid == rankPid[k]) { r = k; break; }
                }
                if (r == rank && !emitSpan(i)) return 0;
            }
        }
    } else if (moveNonApm) {
        for (unsigned phase = 0; phase < 2u; ++phase) {
            for (unsigned i = 0; i < nsp; ++i) {
                const bool nonApm = (sp[i].iid != 1u);
                if ((phase == 0u) == nonApm) continue;
                if (!emitSpan(i)) return 0;
            }
        }
    } else {
        for (unsigned i = 0; i < nsp; ++i) if (!emitSpan(i)) return 0;
    }
    return out;
}
void cacheInvalidate(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15u);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1u),
                   end = reinterpret_cast<uintptr_t>(p) + len;
         a < end; a += line)
        __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t vrd32(const volatile uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
bool asciiContains(const char *s, const char *needle) {
    if (!s || !needle) return false;
    for (; *s; ++s) {
        const char *a = s, *b = needle;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (!*b) return true;
    }
    return false;
}
/* APM writes the failing param's error_code back into the out-of-band payload
 * buffer during GRAPH_OPEN parsing.  Read it back after a non-zero status so a
 * rejected TX open names the exact (iid, pid) span instead of only status=1. */
void logVoiceOobErrors(const char *tag, uint32_t size) {
    if (!gAudio.bufferVa || !size || size > kVoiceOobBytes) return;
    const volatile uint8_t *buf = gAudio.bufferVa + kVoiceOobBase;
    cacheInvalidate(const_cast<const uint8_t *>(gAudio.bufferVa + kVoiceOobBase), size);
    const uint32_t first[4] = {vrd32(buf), vrd32(buf + 4u), vrd32(buf + 8u), vrd32(buf + 12u)};
    uint32_t off = 0, spans = 0, bad = 0;
    while (off + 16u <= size && spans < kMaxOpenParams) {
        const uint32_t iid = vrd32(buf + off), pid = vrd32(buf + off + 4u);
        const uint32_t psz = vrd32(buf + off + 8u), err = vrd32(buf + off + 12u);
        ++spans;
        if (err) {
            if (bad < 12u)
                IOLog("[fuxi-voice] ooberr %s off=%u iid=%u pid=%#x psz=%u err=%u\n",
                      tag, off, iid, pid, psz, err);
            ++bad;
        }
        const uint32_t step = (16u + psz + 7u) & ~7u;
        if (step < 16u || step > size - off) break;
        off += step;
    }
    IOLog("[fuxi-voice] ooberr %s spans=%u bad=%u head=%08x/%08x/%08x/%08x\n",
          tag, spans, bad, first[0], first[1], first[2], first[3]);
}
int sendVoiceRawOob(uint32_t opcode, uint32_t token, const uint8_t *payload,
                    uint32_t payloadSize, const char *label) {
    if (!gAudioPtr || !gAudio.channel || !sheng_adsp_send || !gAudio.bufferVa ||
        !payload || !payloadSize || payloadSize > kVoiceOobBytes) return -1;
    if (gAudio.capturing || gAudio.running) {
        IOLog("[fuxi-voice] raw %s called while PCM active\n", label);
        return -1;
    }
    volatile uint8_t *scratch = gAudio.bufferVa + kVoiceOobBase;
    copyToDevice(scratch, payload, payloadSize);
    cacheClean(const_cast<const uint8_t *>(gAudio.bufferVa + kVoiceOobBase), payloadSize);
    const uint64_t addr = gAudio.dspAddr + kVoiceOobBase;
    uint8_t pkt[40];
    auto w32 = [&pkt](unsigned off, uint32_t v) {
        pkt[off + 0u] = (uint8_t)v; pkt[off + 1u] = (uint8_t)(v >> 8);
        pkt[off + 2u] = (uint8_t)(v >> 16); pkt[off + 3u] = (uint8_t)(v >> 24);
    };
    w32(0u, (0u & 0xfu) | ((24u / 4u) << 4) | (sizeof(pkt) << 8));
    w32(4u, 2u | (3u << 8));
    w32(8u, gAudio.rt.gpr_src_port ? gAudio.rt.gpr_src_port : kVoicePort);
    w32(12u, 1u);
    w32(16u, token);
    w32(20u, opcode);
    w32(24u, (uint32_t)addr);
    w32(28u, (uint32_t)(addr >> 32));
    w32(32u, gAudio.handle);
    w32(36u, payloadSize);
    IOLog("[fuxi-voice] raw %s tok=%u op=%#x len=%u addr=%#llx\n",
          label, token, opcode, payloadSize, (unsigned long long)addr);
    if (sheng_adsp_send(gAudio.channel, pkt, sizeof(pkt)) != 0) return -1;
    int status = -1;
    if (!waitVoiceGraphResult(opcode, token, &status)) {
        IOLog("[fuxi-voice] raw %s tok=%u op=%#x timeout\n", label, token, opcode);
        return -1;
    }
    IOLog("[fuxi-voice] raw %s tok=%u op=%#x status=%d\n", label, token, opcode, status);
    if (status != 0) logVoiceOobErrors(label, payloadSize);
    return status == 0 ? 0 : -1;
}
int sendVoiceGraphOob(uint32_t opcode, uint32_t token, uint32_t graph, uint32_t kind) {
    if (!gAudioPtr || !gAudio.channel || !sheng_adsp_send || !gAudio.bufferVa ||
        graph >= FUXI_VOICE_GRAPH_COUNT || kind >= FUXI_VOICE_GRAPH_PAYLOAD_KINDS) return -1;
    const FuxiVoiceGraphBlob &blob =
        kVoiceGraphBlobs[graph * FUXI_VOICE_GRAPH_PAYLOAD_KINDS + kind];
    if (!blob.size) return 0;
    if (blob.offset + blob.size > sizeof(kVoiceGraphBlobData) ||
        blob.size > kVoiceOobBytes) return -1;
    if (gAudio.capturing || gAudio.running) {
        IOLog("[fuxi-voice] graph sel=%u kind=%u called while PCM active (cap=%d run=%d)\n",
              graph, kind, gAudio.capturing ? 1 : 0, gAudio.running ? 1 : 0);
        return -1;
    }
    const uint8_t *payload = kVoiceGraphBlobData + blob.offset;
    uint32_t payloadSize = blob.size;
    unsigned variant = 0;
    if (opcode == QCOM_AR_OP_GRAPH_OPEN) {
        const unsigned active = gAudio.txDiagOverride ? gAudio.txDiagVariant : gAudio.txOpenVariant;
        if (graph >= FUXI_VOICE_GRAPH_TX_HANDSET) {
            variant = active;
        } else if (active >= 16u) {
            /* Sanitized TX graphs are opened only alongside sanitized RX graphs:
             * raw RX opens leave external boundary ports aimed at TX modules. */
            variant = active;
        }
        if (variant) {
            const uint32_t t = transformTxOpenPayload(payload, payloadSize, variant,
                                                      sOpenOut, sizeof(sOpenOut));
            if (t) { payload = sOpenOut; payloadSize = t; }
            else IOLog("[fuxi-voice] open variant=%u transform failed, using stock\n", variant);
        }
    }
    volatile uint8_t *scratch = gAudio.bufferVa + kVoiceOobBase;
    copyToDevice(scratch, payload, payloadSize);
    cacheClean(const_cast<const uint8_t *>(gAudio.bufferVa + kVoiceOobBase), payloadSize);
    const uint64_t addr = gAudio.dspAddr + kVoiceOobBase;
    uint8_t pkt[40];
    auto w32 = [&pkt](unsigned off, uint32_t v) {
        pkt[off + 0u] = (uint8_t)v; pkt[off + 1u] = (uint8_t)(v >> 8);
        pkt[off + 2u] = (uint8_t)(v >> 16); pkt[off + 3u] = (uint8_t)(v >> 24);
    };
    w32(0u, (0u & 0xfu) | ((24u / 4u) << 4) | (sizeof(pkt) << 8));
    w32(4u, 2u | (3u << 8));  /* dst ADSP, src APPS */
    w32(8u, gAudio.rt.gpr_src_port ? gAudio.rt.gpr_src_port : kVoicePort);
    w32(12u, 1u);             /* dst APM port */
    w32(16u, token);
    w32(20u, opcode);
    w32(24u, (uint32_t)addr);
    w32(28u, (uint32_t)(addr >> 32));
    w32(32u, gAudio.handle);
    w32(36u, payloadSize);
    const char *what = kind == FUXI_VOICE_GRAPH_PAYLOAD_OPEN ? "open" :
                       kind == FUXI_VOICE_GRAPH_PAYLOAD_CAL ? "cal" :
                       kind == FUXI_VOICE_GRAPH_PAYLOAD_CLOSE ? "close" : "persist";
    IOLog("[fuxi-voice] graph %s sel=%u kind=%u tok=%u len=%u variant=%u addr=%#llx\n",
          what, graph, kind, token, payloadSize, variant, (unsigned long long)addr);
    if (sheng_adsp_send(gAudio.channel, pkt, sizeof(pkt)) != 0) {
        IOLog("[fuxi-voice] graph %s sel=%u tok=%u send failed\n", what, graph, token);
        return -1;
    }
    int status = -1;
    if (!waitVoiceGraphResult(opcode, token, &status)) {
        IOLog("[fuxi-voice] graph %s sel=%u tok=%u timeout\n", what, graph, token);
        return -1;
    }
    IOLog("[fuxi-voice] graph %s sel=%u kind=%u tok=%u status=%d\n",
          what, graph, kind, token, status);
    if (status != 0) logVoiceOobErrors(what, payloadSize);
    if (status == 0) return 0;
    /* Match GSL: EUNSUPPORTED(3)/ENOTEXIST(19) from calibration/registration/close
     * are benign; only GRAPH_OPEN must succeed strictly. */
    if ((opcode == QCOM_AR_OP_SET_CFG || opcode == QCOM_AR_OP_REGISTER_CFG ||
         opcode == QCOM_AR_OP_GRAPH_CLOSE) && (status == 3 || status == 19)) {
        IOLog("[fuxi-voice] graph %s sel=%u kind=%u tok=%u benign status=%d\n",
              what, graph, kind, token, status);
        return 0;
    }
    return -1;
}
int rtVoiceGraphOpen(void *, uint32_t token, uint32_t graph) {
    return sendVoiceGraphOob(QCOM_AR_OP_GRAPH_OPEN, token, graph, FUXI_VOICE_GRAPH_PAYLOAD_OPEN);
}
int rtVoiceGraphCal(void *, uint32_t token, uint32_t graph) {
    return sendVoiceGraphOob(QCOM_AR_OP_SET_CFG, token, graph, FUXI_VOICE_GRAPH_PAYLOAD_CAL);
}
int rtVoiceGraphClose(void *, uint32_t token, uint32_t graph) {
    return sendVoiceGraphOob(QCOM_AR_OP_GRAPH_CLOSE, token, graph, FUXI_VOICE_GRAPH_PAYLOAD_CLOSE);
}
int rtVoiceGraphPersist(void *, uint32_t token, uint32_t graph, uint32_t index) {
    if (index >= FUXI_VOICE_GRAPH_PERSIST_BLOBS) return -1;
    return sendVoiceGraphOob(QCOM_AR_OP_REGISTER_CFG, token, graph,
                             FUXI_VOICE_GRAPH_PAYLOAD_PERSIST0 + index);
}

void rtWakeLoop(void *) {
    wakeLoop();
}

void stopInput();
void closeMicGraphs();
bool ensureMicGraphs();
bool graphs(uint32_t opcode);
bool micBringUp();
bool voiceMics(bool on);

int rtPcmQuiesce(void *, bool stopPlay, bool stopCap) {
    if (stopPlay && gAudio.running) {
        gAudio.running = false;
        gAudio.stopAsked = 0;
        graphs(AR_OP_GRAPH_STOP);
        if (gAudio.ioa2) __atomic_store_n(&gAudio.ioa2->active_route, NATIVE_IOA2_ROUTE_NONE, __ATOMIC_RELEASE);
        native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
    }
    if (stopCap) {
        if (gAudio.capturing) stopInput();
        else closeMicGraphs();
    }
    return 0;
}

int wcdMicSetPath(void *, bool enabled, uint32_t channelMask) {
    if (enabled && !gAudio.micReady) {
        if (!micBringUp()) return -1;
    }
    if (!gAudio.micReady || !gAudio.txMacro.va) return enabled ? -1 : 0;
    // A call reads TX decimators 1 and 3 (CODEC_DMA mask 0x0a), everything else decimator 0. Without this the other side hears silence.
    const bool call = enabled && fuxi_call_mics && (channelMask & QCOM_FUXI_MIC_MASK_ENDFIRE) != 0;
    if (!voiceMics(call)) IOLog("[fuxi-voice] call microphones %s failed\n", call ? "on" : "off");
    const uint32_t cur = rd32(gAudio.txMacro.va, 0x400);
    wr32(gAudio.txMacro.va, 0x400, enabled ? (cur & ~0x10u) : (cur | 0x10u));
    __atomic_store_n(&sheng_audio_mic_active, enabled ? 1u : 0u, __ATOMIC_RELEASE);
    return 0;
}

bool setupBuffer() {
    uint64_t pa = kLowBuffer;
    PE_parse_boot_argn("audio-pa", &pa, sizeof pa);
    if ((pa & 0xfff) || pa + kBufferBytes > 0x100000000ULL) return false;
    uint64_t addonBytes = 0, addonPa = 0;
    const uint8_t *addon = nullptr;
    if (&native_ram_block_gpu_addon && native_ram_block_gpu_addon(&addon, &addonBytes) && addon)
        addonPa = kvtophys(reinterpret_cast<uint64_t>(addon));
    if ((pa < gPhysBase + gPhysSize && gPhysBase < pa + kBufferBytes) ||
        (addonPa && pa < addonPa + addonBytes && addonPa < pa + kBufferBytes))
        return false;
    if (!mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | (1ULL << 32);
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = pa;
    zeroDevice(gAudio.bufferVa, kBufferBytes);
    return true;
}

bool setupSmmu() {
    if (!mapRegion(kSmmu, TB_APPS_SMMU_SIZE, gAudio.smmu)) return false;
    AppsSmmuLock smmuLock;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    int32_t result = 0;
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gAudio.bufferPa, kBufferBytes);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= 1 << i;
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

bool setupPins() {
    auto pin = [](unsigned gpio) -> uintptr_t {
        if (gAudio.pinCount >= 16 || !mapRegion(kTlmm + tb_tlmm_ctl(gpio), 0x1000, gAudio.pins[gAudio.pinCount])) return 0;
        return gAudio.pins[gAudio.pinCount++].va;
    };
    for (unsigned g : kI2sPins) { uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, (1u << 2) | (3u << 6)); }
    for (unsigned g : kI2cPins) { uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, (2u << 2) | 3u); }
    for (unsigned i = 0; i < 2; ++i) {
        if (!mapRegion(kTlmm + tb_tlmm_ctl(kResetPins[i]), 0x1000, gAudio.resetPins[i])) return false;
        wr32(gAudio.resetPins[i].va, 4, 0);
        wr32(gAudio.resetPins[i].va, 0, (1u << 12) | (1u << 9)); // eGPIO enable + output
    }
    if (mapRegion(kTlmm + tb_tlmm_ctl(QCOM_CS35L41_RCV_SWITCH_GPIO), 0x1000, gAudio.rcvSwitchPin)) {
        wr32(gAudio.rcvSwitchPin.va, 4, 0);        // default speaker mode (LOW)
        wr32(gAudio.rcvSwitchPin.va, 0, 1u << 9);  // GPIO output
    }
    IOSleep(2);
    for (unsigned i = 0; i < 2; ++i) wr32(gAudio.resetPins[i].va, 4, 1u << 1);
    IOSleep(3);
    return true;
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gAudio.gccLow) || !mapRegion(kGcc + 0x18000, 0x1000, gAudio.gcc18) ||
        !mapRegion(kGcc + 0x1e000, 0x1000, gAudio.gcc1e) || !mapRegion(kGcc + 0x23000, 0x1000, gAudio.gcc23) ||
        !mapRegion(kGcc + 0x52000, 0x1000, gAudio.gccVote)) return false;
    auto upd = [](uintptr_t base, uint32_t off, uint32_t bits) -> bool {
        if (&sm8550_gcc_update32) return sm8550_gcc_update32(reinterpret_cast<volatile uint32_t *>(base + off), 0, bits);
        wr32(base, off, rd32(base, off) | bits);
        return true;
    };
    if (!upd(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, 1u)) return false;
    for (unsigned i = 0; i < 10000 && !(rd32(gAudio.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    if (!upd(gAudio.gccVote.va, kVote1 & 0xfff, kVote1Bits)) return false;
    if (!upd(gAudio.gccVote.va, kVote2 & 0xfff, kVote2Bits)) return false;
    auto halt = [](uint32_t reg) -> uint32_t {
        const uintptr_t page = (reg >> 12) == 0x18 ? gAudio.gcc18.va : (reg >> 12) == 0x1e ? gAudio.gcc1e.va : gAudio.gcc23.va;
        return rd32(page, reg & 0xfff);
    };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) { const uint32_t v = halt(reg); if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) ok = false; }
        if (!ok) IODelay(10);
    }
    return ok;
}

bool setupBus() {
    if (!mapRegion(kSeQup2Se0, TB_SE_SIZE, gAudio.se)) return false;
    const uintptr_t se = gAudio.se.va;
    const uintptr_t rcg = gAudio.gcc1e.va + (kRcgQup2Se0 & 0xfff);
    unsigned level = 0xff;
    for (unsigned l = 0; l < TB_DFS_LEVELS && level == 0xff; ++l) {
        const uint64_t hz = tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l)));
        if (hz == 19200000ULL) level = l;
    }
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_audio_stats[11] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);
        wr32(se, 0x24, 0x7fu);
        wr32(se, 0x20, 1u);
        wr32(se, 0xe18, 0);
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&gAudio.bus, &io, 0x40, &config)) return false;
    native_audio_stats[11] = (int32_t)config;
    return true;
}

bool setupAmps() {
    IOSleep(10);
    const QcomCs35l41BusOps busOps = {cs35I2cXfer, cs35GpioSet, cs35DelayMs};
    const int rc = qcom_cs35l41_init(&gAudio.amps, &busOps, nullptr);
    int32_t found = 0;
    for (unsigned a = 0; a < QCOM_CS35L41_AMP_COUNT; ++a) {
        native_audio_amps[a][0] = gAudio.amps.devid[a];
        native_audio_amps[a][1] = gAudio.amps.revid[a];
        if (gAudio.amps.devid[a] == CS35L41_CHIP_ID) found |= 1 << a;
    }
    native_audio_stats[6] = found;
    return rc == 0 || found != 0;
}

void readAmpStatus() {
    int32_t locked = 0, errors = 0;
    for (unsigned a = 0; a < QCOM_CS35L41_AMP_COUNT; ++a) {
        if (!(native_audio_stats[6] & (1 << a))) continue;
        uint32_t irq1 = 0, irq3 = 0;
        if (qcom_cs35l41_read_status(&gAudio.amps, a, &irq1, &irq3) == 0) {
            native_audio_amps[a][2] = irq1;
            native_audio_amps[a][3] = irq3;
            if (irq3 & CS35L41_IRQ3_PLL_LOCK) locked |= 1 << a;
            if (irq1 & CS35L41_IRQ1_ERROR_MASK) errors |= 1 << a;
        }
    }
    native_audio_stats[7] = locked;
    native_audio_stats[8] = errors;
}

bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) {
        if (nowMs() >= end) return false;
        IOSleep(10);
    }
    return true;
}

bool dspReady() {
    uint8_t b[GPR_MAX_PACKET];
    for (unsigned query = 0; query < 100; ++query) {
        const GprPacket q = {.dst_domain = GPR_DOMAIN_ADSP, .src_domain = GPR_DOMAIN_APPS, .src_port = kPort,
                             .dst_port = GPR_PORT_APM, .token = ++gAudio.token, .opcode = GPR_OP_APM_GET_SPF_STATE};
        if (sendPkt(b, gpr_encode(b, sizeof b, &q, nullptr, 0))) {
            const uint64_t end = nowMs() + 1000;
            ArAnswer a;
            while (nowMs() < end && nextAnswer(a, 1000)) {
                if (a.opcode == GPR_OP_APM_SPF_STATE) { native_audio_stats[1] = (int32_t)a.status; if (a.status == 1) return true; break; }
                if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == GPR_OP_APM_GET_SPF_STATE) { native_audio_stats[1] = (int32_t)a.status; break; }
            }
        }
        IOSleep(100);
    }
    fail(51);
    return false;
}

bool openGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, kChannels};
    if (!command(ar_open_speaker_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) { fail(54); return false; }
    if (!command(ar_config_speaker_device(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) { fail(55); return false; }
    if (!command(ar_open_playback_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) { fail(56); return false; }
    if (!command(ar_config_playback_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) { fail(57); return false; }
    if (!command(ar_config_playback_shmem(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) { fail(58); return false; }
    if (!command(ar_map(b, sizeof b, kPort, ++gAudio.token, gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) { fail(53); return false; }
    return true;
}

bool graphs(uint32_t opcode) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t first = opcode == AR_OP_GRAPH_STOP ? AR_SG_PLAY : AR_SG_SPEAKER;
    const uint32_t second = first == AR_SG_PLAY ? AR_SG_SPEAKER : AR_SG_PLAY;
    const bool a = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, first), b, opcode);
    const bool c = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, second), b, opcode);
    return a && c;
}

uint64_t framesSinceAnchor(uint64_t anchor, uint64_t now) {
    if (now <= anchor) return 0;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(now - anchor, &ns);
    return (ns / 1000000ULL) * (kRate / 1000ULL) + ((ns % 1000000ULL) * (kRate / 1000ULL)) / 1000000ULL;
}

void resetOutputSync(bool alreadyRunning) {
    gAudio.outActiveEpoch = gAudio.ioa2 ? __atomic_load_n(&gAudio.ioa2->output_epoch, __ATOMIC_ACQUIRE) : 0u;
    const uint64_t anchor = gAudio.ioa2
        ? ((gAudio.activeRoute == NATIVE_IOA2_ROUTE_RECEIVER)
           ? __atomic_load_n(&gAudio.ioa2->receiver_anchor_host, __ATOMIC_ACQUIRE)
           : __atomic_load_n(&gAudio.ioa2->speaker_anchor_host, __ATOMIC_ACQUIRE))
        : 0ULL;
    gAudio.outAnchorHost = anchor ? anchor : mach_absolute_time();
    gAudio.readPos = 0;
    gAudio.lastWriteDoneHost = 0;
    gAudio.pacedStreak = alreadyRunning ? 2u : 0u;
    gAudio.dmaLatched = false;
    gAudio.fadeInPending = true;
    gAudio.fadeOutPending = false;
}

bool submit(uint64_t n, bool silence, bool fadeIn, bool fadeOut) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t slot = (uint32_t)(n % kSlots);
    volatile uint8_t *dst = gAudio.bufferVa + slot * kPeriodBytes;
    int16_t period[kPeriodFrames * kChannels];
    memset(period, 0, sizeof period);

    const bool voiceIdle = qcom_fuxi_audio_get_voice_phase(&gAudio.rt) == VOICE_PHASE_IDLE;
    if (!silence || !voiceIdle) {
        const uint32_t route = gAudio.activeRoute;
        const int16_t *ring = gAudio.ioa2
                              ? ((route == NATIVE_IOA2_ROUTE_RECEIVER) ? gAudio.ioa2->receiver_ring : gAudio.ioa2->speaker_ring)
                              : nullptr;
        const uint32_t ringCh = (route == NATIVE_IOA2_ROUTE_RECEIVER) ? 1u : kChannels;
        const uint32_t vol = gAudio.ioa2
                             ? ((route == NATIVE_IOA2_ROUTE_RECEIVER)
                                ? __atomic_load_n(&gAudio.ioa2->receiver_volume, __ATOMIC_RELAXED)
                                : __atomic_load_n(&gAudio.ioa2->speaker_volume, __ATOMIC_RELAXED))
                             : 0u;
        const uint32_t volQ15 = gAudio.ioa2 ? native_ioa2_volume_q15(vol) : 0u;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        qcom_fuxi_audio_render_period(&gAudio.rt, ring, ringCh, NATIVE_IOA2_RING_FRAMES,
                                      gAudio.readPos, volQ15, period, kPeriodFrames);
        if (!silence && voiceIdle) {
            if (fadeIn) {
                for (uint32_t i = 0; i < kPeriodFrames; ++i) {
                    const int32_t num = static_cast<int32_t>(i);
                    period[2u * i] = static_cast<int16_t>((static_cast<int32_t>(period[2u * i]) * num) / static_cast<int32_t>(kPeriodFrames));
                    period[2u * i + 1u] = static_cast<int16_t>((static_cast<int32_t>(period[2u * i + 1u]) * num) / static_cast<int32_t>(kPeriodFrames));
                }
            } else if (fadeOut) {
                for (uint32_t i = 0; i < kPeriodFrames; ++i) {
                    const int32_t rem = static_cast<int32_t>(kPeriodFrames - 1u - i);
                    period[2u * i] = static_cast<int16_t>((static_cast<int32_t>(period[2u * i]) * rem) / static_cast<int32_t>(kPeriodFrames));
                    period[2u * i + 1u] = static_cast<int16_t>((static_cast<int32_t>(period[2u * i + 1u]) * rem) / static_cast<int32_t>(kPeriodFrames));
                }
            }
            if (ring) {
                const uint32_t startIdx = (uint32_t)(gAudio.readPos % NATIVE_IOA2_RING_FRAMES);
                const uint32_t head = (NATIVE_IOA2_RING_FRAMES - startIdx < kPeriodFrames)
                                      ? (NATIVE_IOA2_RING_FRAMES - startIdx) : kPeriodFrames;
                memset(const_cast<int16_t *>(ring) + startIdx * ringCh, 0, head * ringCh * sizeof(int16_t));
                if (head < kPeriodFrames)
                    memset(const_cast<int16_t *>(ring), 0, (kPeriodFrames - head) * ringCh * sizeof(int16_t));
            }
            if (gAudio.ioa2) gAudio.readPos += kPeriodFrames;
        }
    }

    copyToDevice(dst, period, kPeriodBytes);
    cacheClean(const_cast<const uint8_t *>(gAudio.bufferVa + slot * kPeriodBytes), kPeriodBytes);
    if (!sendPkt(b, ar_write(b, sizeof b, kPort, (uint32_t)n, gAudio.dspAddr + slot * kPeriodBytes, gAudio.handle, kPeriodBytes)))
        return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.inFlight++;
    return true;
}

void pumpOutput(bool wantAudio) {
    if (!gAudio.running) return;
    if (wantAudio && gAudio.ioa2 &&
        __atomic_load_n(&gAudio.ioa2->output_epoch, __ATOMIC_ACQUIRE) != gAudio.outActiveEpoch) {
        resetOutputSync(true);
    }
    while (gAudio.running && gAudio.inFlight < kInFlight) {
        if (!wantAudio) {
            if (gAudio.fadeOutPending && gAudio.dmaLatched) {
                if (!submit(gAudio.next, false, false, true)) break;
                gAudio.fadeOutPending = false;
                gAudio.dmaLatched = false;
            } else {
                if (!submit(gAudio.next, true, false, false)) break;
            }
            gAudio.next++;
            continue;
        }
        const uint64_t submitHost = (gAudio.inFlight + 1u == kInFlight && gAudio.lastWriteDoneHost)
            ? gAudio.lastWriteDoneHost : mach_absolute_time();
        const uint64_t elapsed = framesSinceAnchor(gAudio.outAnchorHost, submitHost);
        if (!gAudio.dmaLatched) {
            if (elapsed < kReadLagFrames || (gAudio.pacedStreak < 2u && elapsed < 19200u)) {
                if (!submit(gAudio.next, true, false, false)) break;
                gAudio.next++;
                continue;
            }
            // Latch from frame 0 for fresh streams so short UI clicks/swipes keep their attack.
            gAudio.readPos = (elapsed <= kReadLagFrames + 960u) ? 0ULL : (elapsed - kReadLagFrames);
            gAudio.dmaLatched = true;
            gAudio.fadeInPending = true;
        } else if (elapsed > kReadLagFrames) {
            // Bounded drift resync: recover cleanly after any transient >40 ms DSP/CPU stall.
            const uint64_t targetPos = elapsed - kReadLagFrames;
            const uint64_t drift = (targetPos >= gAudio.readPos)
                ? (targetPos - gAudio.readPos) : (gAudio.readPos - targetPos);
            if (drift > 1920ULL) {
                gAudio.readPos = targetPos;
                gAudio.fadeInPending = true;
            }
        }
        if (!submit(gAudio.next, false, gAudio.fadeInPending, false)) break;
        gAudio.fadeInPending = false;
        gAudio.fadeOutPending = true;
        gAudio.next++;
        native_ioa2_on_output_dma(gAudio.activeRoute, gAudio.readPos + (kReadLagFrames - kPeriodFrames), submitHost);
    }
}

void startOutput(uint32_t route) {
    if (gAudio.running) {
        if (route != gAudio.activeRoute) {
            gAudio.activeRoute = route;
            (void)qcom_cs35l41_set_route(&gAudio.amps,
                route == NATIVE_IOA2_ROUTE_RECEIVER ? QCOM_CS35L41_ROUTE_EARPIECE_HANDSET : QCOM_CS35L41_ROUTE_SPEAKER_STEREO);
            if (gAudio.ioa2) __atomic_store_n(&gAudio.ioa2->active_route, route, __ATOMIC_RELEASE);
            resetOutputSync(true);
        }
        pumpOutput(true);
        return;
    }
    gAudio.activeRoute = route;
    (void)qcom_cs35l41_set_route(&gAudio.amps,
        route == NATIVE_IOA2_ROUTE_RECEIVER ? QCOM_CS35L41_ROUTE_EARPIECE_HANDSET : QCOM_CS35L41_ROUTE_SPEAKER_STEREO);
    if (!graphs(AR_OP_GRAPH_PREPARE) || !graphs(AR_OP_GRAPH_START)) {
        (void)qcom_cs35l41_set_route(&gAudio.amps, QCOM_CS35L41_ROUTE_OFF);
        return;
    }
    gAudio.next = gAudio.done = gAudio.first = 0;
    gAudio.inFlight = 0;
    gAudio.statusRead = false;
    gAudio.running = true;
    resetOutputSync(false);
    if (gAudio.ioa2) __atomic_store_n(&gAudio.ioa2->active_route, route, __ATOMIC_RELEASE);
    pumpOutput(true);
    native_audio_stats[14] = native_audio_stats[14] + 1;
}

void stopOutput() {
    if (!gAudio.running) return;
    gAudio.running = false;
    graphs(AR_OP_GRAPH_STOP);
    (void)qcom_cs35l41_set_route(&gAudio.amps, QCOM_CS35L41_ROUTE_OFF);
    if (gAudio.ioa2) __atomic_store_n(&gAudio.ioa2->active_route, NATIVE_IOA2_ROUTE_NONE, __ATOMIC_RELEASE);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
}

uint32_t nextToken() {
    if (++gAudio.token == 0u) gAudio.token = 1u;
    return gAudio.token;
}

void resetInputSync() {
    gAudio.inActiveEpoch = gAudio.ioa2 ? __atomic_load_n(&gAudio.ioa2->input_epoch, __ATOMIC_ACQUIRE) : 0u;
    const uint64_t anchor = gAudio.ioa2 ? __atomic_load_n(&gAudio.ioa2->mic_anchor_host, __ATOMIC_ACQUIRE) : 0ULL;
    const uint64_t now = mach_absolute_time();
    gAudio.inAnchorHost = anchor ? anchor : now;
    if (gAudio.ioa2 && gAudio.ioa2->mic_ring) {
        memset(gAudio.ioa2->mic_ring, 0, size_t(NATIVE_IOA2_RING_FRAMES) * kMicChannels * sizeof(int16_t));
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }
    gAudio.capPos = framesSinceAnchor(gAudio.inAnchorHost, now);
}

bool askCapture(uint64_t n) {
    (void)n;
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t tok = nextToken();
    uint32_t slot = 0;
    if (!fuxi_cap_reserve(&gAudio.capStream, tok, &slot)) return false;
    if (!sendPkt(b, ar_read(b, sizeof b, kPort, tok, gAudio.dspAddr + kCapOffset + slot * kCapBytes, gAudio.handle, kCapBytes))) {
        fuxi_cap_cancel(&gAudio.capStream, slot);
        gAudio.capInFlight = gAudio.capStream.pending;
        return false;
    }
    gAudio.capInFlight = gAudio.capStream.pending;
    return true;
}

bool ensureMicGraphs() {
    if (gAudio.micGraphsOpen) return true;
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, 1};
    if (!command(ar_open_mic_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {
        IOLog("[fuxi-voice] open normal mic graph failed\n");
        return false;
    }
    if (!command(ar_config_mic_device(b, sizeof b, kPort, ++gAudio.token, &f, 1), b, AR_OP_SET_CFG)) {
        IOLog("[fuxi-voice] config normal mic graph failed\n");
        return false;
    }
    if (!command(ar_open_capture_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {
        IOLog("[fuxi-voice] open normal capture graph failed\n");
        return false;
    }
    if (!command(ar_config_capture_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {
        IOLog("[fuxi-voice] config normal capture graph failed\n");
        return false;
    }
    gAudio.micGraphsOpen = true;
    IOLog("[fuxi-voice] normal mic/capture graphs opened\n");
    return true;
}

void closeMicGraphs() {
    if (!gAudio.micGraphsOpen) return;
    uint8_t b[GPR_MAX_PACKET];
    bool ok = true;
    for (uint32_t sg : kMicDown) {
        if (!command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_CLOSE, sg), b, AR_OP_GRAPH_CLOSE))
            ok = false;
    }
    gAudio.micGraphsOpen = false;
    IOLog("[fuxi-voice] normal mic/capture graphs closed ok=%d\n", ok ? 1 : 0);
}

void startInput() {
    if (gAudio.capturing || !gAudio.micReady) return;
    if (!ensureMicGraphs()) return;
    fuxi_cap_retire(&gAudio.capStream);
    gAudio.capInFlight = 0;
    uint8_t b[GPR_MAX_PACKET];
    for (uint32_t sg : kMicUp) command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE);
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) return;
    if (!fuxi_cap_begin(&gAudio.capStream, gAudio.dspAddr + kCapOffset, kCapBytes, kCapSlots, gAudio.handle, AR_IID_CAP_SHMEM))
        return;
    gAudio.capNext = gAudio.capDone = 0;
    gAudio.capInFlight = 0;
    resetInputSync();
    gAudio.capturing = true;
    __atomic_store_n(&sheng_audio_mic_active, 1u, __ATOMIC_RELEASE);
    while (gAudio.capInFlight < kInFlight && askCapture(gAudio.capNext)) gAudio.capNext++;
    native_audio_stats[14] = native_audio_stats[14] + (1 << 8);
}

void stopInput() {
    if (gAudio.capturing) {
        gAudio.capturing = false;
        fuxi_cap_retire(&gAudio.capStream);
        gAudio.capInFlight = 0;
        if (!gAudio.rt.mic_hw_enabled) __atomic_store_n(&sheng_audio_mic_active, 0u, __ATOMIC_RELEASE);
        uint8_t b[GPR_MAX_PACKET];
        for (uint32_t sg : kMicDown) command(ar_graph_command(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP);
        native_audio_stats[14] = native_audio_stats[14] + (1 << 24);
    }
    closeMicGraphs();
}

void captured(const ArAnswer &a, uint64_t rxHost) {
    uint32_t slot = 0;
    const int res = fuxi_cap_complete(&gAudio.capStream, &a, &slot);
    native_mic_capture[6] = (int32_t)gAudio.capStream.rejected;
    if (res == 0) return;
    gAudio.capInFlight = gAudio.capStream.pending;
    if (res < 0) {
        native_audio_stats[1] = (int32_t)a.status;
        if (gAudio.capturing) while (gAudio.capInFlight < kInFlight && askCapture(gAudio.capNext)) gAudio.capNext++;
        return;
    }
    const uint32_t offset = a.offset;
    const uint32_t bytes = a.data_bytes;
    const volatile int16_t *src = reinterpret_cast<const volatile int16_t *>(gAudio.bufferVa + kCapOffset + slot * kCapBytes + offset);
    const uint32_t count = bytes / 2u;
    const uint32_t take = count < kPeriodFrames ? count : kPeriodFrames;
    int16_t samples[kPeriodFrames];
    for (uint32_t i = 0; i < take; ++i) samples[i] = src[i];
    native_mic_capture[4] = (int32_t)bytes;
    native_mic_capture[5] = fuxi_cap_peak_i16(samples, take);
    if (gAudio.ioa2 && gAudio.ioa2->mic_ring && take) {
        if (__atomic_load_n(&gAudio.ioa2->input_epoch, __ATOMIC_ACQUIRE) != gAudio.inActiveEpoch) {
            resetInputSync();
        }
        const uint64_t elapsed = framesSinceAnchor(gAudio.inAnchorHost, rxHost);
        int didResync = 0;
        const uint64_t t = fuxi_cap_resync(gAudio.ioa2->mic_ring, NATIVE_IOA2_RING_FRAMES,
                                           kMicChannels, gAudio.capPos, elapsed, take,
                                           FUXI_CAP_DRIFT_MAX_FRAMES, &didResync);
        (void)didResync;
        fuxi_cap_write_mono_frames(gAudio.ioa2->mic_ring, NATIVE_IOA2_RING_FRAMES,
                                   kMicChannels, t, samples, take);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        gAudio.capPos = t + take;
        native_ioa2_on_input_dma(gAudio.capPos, rxHost);
    }
    gAudio.capDone++;
    native_mic_capture[3] = native_mic_capture[3] + 1;
    if (gAudio.capturing) while (gAudio.capInFlight < kInFlight && askCapture(gAudio.capNext)) gAudio.capNext++;
}

void handle(const ArAnswer &a, uint64_t rxHost) {
    if (a.opcode == AR_OP_WRITE_DONE) {
        native_audio_stats[5] = native_audio_stats[5] + 1;
        if (a.status) native_audio_stats[1] = (int32_t)a.status;
        if (gAudio.inFlight) gAudio.inFlight--;
        gAudio.done++;
        if (gAudio.lastWriteDoneHost != 0 && rxHost >= gAudio.lastWriteDoneHost &&
            (rxHost - gAudio.lastWriteDoneHost) >= gAudio.pacedMinTicks) {
            if (gAudio.pacedStreak < 8u) gAudio.pacedStreak++;
        } else if (gAudio.lastWriteDoneHost != 0) {
            gAudio.pacedStreak = 0;
        }
        gAudio.lastWriteDoneHost = rxHost;
        if (gAudio.running) {
            pumpOutput(gAudio.wantOutput);
        }
    } else if (a.opcode == AR_OP_READ_DONE) {
        captured(a, rxHost);
    } else if (a.opcode == GPR_OP_BASIC_RESULT) {
        logBasicResult(a);
    }
}

void onEndpointActive(void *, uint32_t epMask, bool running) {
    (void)qcom_fuxi_audio_post_endpoint_active(&gAudio.rt, epMask, running);
}

// ---- WCD9385 TX SoundWire Microphone Bring-up ----
struct Swr { Region r; uint8_t id; };
Swr gSwr;
void micStage(int s) { native_mic_stats[0] = s; }
void micFail(int s) { native_mic_stats[0] = -s; }
void capStage(int s) { native_mic_capture[0] = s; }
uint32_t swrPack(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg) {
    return reg | ((uint32_t)id << 16) | ((uint32_t)dev << 20) | ((uint32_t)data << 24);
}
uint8_t nextSwrId() { gSwr.id = gSwr.id < 14 ? gSwr.id + 1 : 0; return gSwr.id; }
bool swrWrite(uint8_t dev, uint16_t reg, uint8_t value) {
    for (unsigned i = 0; i < 100 && ((rd32(gSwr.r.va, 0x5050) >> 8) & 0x1f) >= 8; ++i) IODelay(50);
    wr32(gSwr.r.va, 0x5020, swrPack(value, dev, nextSwrId(), reg));
    return true;
}
bool swrRead(uint8_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t id = nextSwrId();
    wr32(gSwr.r.va, 0x5024, swrPack(1, dev, id, reg));
    for (unsigned i = 0; i < 200; ++i) {
        if ((rd32(gSwr.r.va, 0x5050) >> 16) & 0x1f) {
            const uint32_t v = rd32(gSwr.r.va, 0x5040);
            if (((v >> 8) & 0xf) == id) { *value = (uint8_t)v; return true; }
            wr32(gSwr.r.va, 0x308, 1);
            break;
        }
        IODelay(50);
    }
    native_mic_stats[14] = native_mic_stats[14] + 1;
    return false;
}
bool swrUpdate(uint8_t dev, uint16_t reg, uint8_t mask, uint8_t value) {
    uint8_t v = 0;
    if (!swrRead(dev, reg, &v)) return false;
    return swrWrite(dev, reg, (uint8_t)((v & ~mask) | (value & mask)));
}

bool micRail() {
    constexpr size_t kDbSize = 0x20000;
    struct CmdDbCopy { uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kDbSize)); ~CmdDbCopy() { if (bytes) IOFreeData(bytes, kDbSize); } } copy;
    uint8_t *const db = copy.bytes;
    if (!db) return false;
    Region dbw, rsc;
    if (!mapRegion(0x81c60000ULL, kDbSize, dbw)) return false;
    for (size_t i = 0; i < kDbSize; i += 4) { const uint32_t w = rd32(dbw.va, (uint32_t)i); memcpy(db + i, &w, 4); }
    QcomRpmhResource res;
    if (qcom_cmd_db_find(db, kDbSize, "ldob15", &res)) return false;
    native_mic_stats[2] = 1;
    if (!mapRegion(0x17a20000ULL, 0x10000, rsc)) return false;
    const QcomRscLayout layout = qcom_rsc_layout(rd32(rsc.va, 0));
    AppsSmmuLock tcsOwner;
    auto sendRpmh = [&](uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&layout, 2, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) wr32(rsc.va, 0xd00 + writes[i].offset, writes[i].value);
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&layout, 2, writes, 16);
        for (unsigned i = 0; i < m; ++i) wr32(rsc.va, 0xd00 + writes[i].offset, writes[i].value);
    };
    sendRpmh(res.address + 8, 7);
    sendRpmh(res.address, 1800);
    sendRpmh(res.address + 4, 1);
    native_mic_stats[2] = 3;
    QcomRpmhResource bob;
    if (!qcom_cmd_db_find(db, kDbSize, "bobb1", &bob)) {
        sendRpmh(bob.address + 8, 6);
        sendRpmh(bob.address, 3300);
        sendRpmh(bob.address + 4, 1);
        native_mic_stats[2] = 7;
    }
    return true;
}

bool micPrm() {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t statuses = 0;
    auto run = [&](uint32_t n) {
        native_mic_stats[1] = -1;
        const bool done = command(n, b, AR_OP_PRM_REQUEST);
        return done ? 0u : native_mic_stats[1] == -1 ? 0xffu : ((uint32_t)native_mic_stats[1] & 0xffu ? (uint32_t)native_mic_stats[1] & 0xffu : 0xfeu);
    };
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_HW_MACRO, 1));
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_HW_DCODEC, 1)) << 8;
    static const struct { uint32_t hz, attribute; } clocks[] = {{19200000, 1}, {9600000, 1}, {19200000, 0}};
    uint32_t taken = 0, clock = 0;
    for (unsigned i = 0; i < 3 && !taken; ++i) {
        clock = run(ar_prm_clock_attr(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_CLK_TX_CORE_MCLK, clocks[i].hz, clocks[i].attribute));
        if (!clock) taken = i + 1;
    }
    statuses |= (clock << 16) | (taken << 24);
    native_mic_stats[1] = (int32_t)statuses;
    return (statuses & 0xffffu) == 0;
}

bool micStream(uint8_t dev, uintptr_t tx, uintptr_t m) {
    capStage(1);
    bool ok = swrUpdate(dev, 0x3103, 0x0e, 0x0e) && swrUpdate(dev, 0x3103, 0x80, 0x80);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x3103, 0x40, 0x40);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x312a, 0x10, 0) && swrUpdate(dev, 0x3029, 0xf0, 0x80) && swrUpdate(dev, 0x3001, 0x80, 0x80) &&
         swrUpdate(dev, 0x3001, 0x40, 0x40);
    IOSleep(10);
    ok = ok && swrUpdate(dev, 0x3001, 0x40, 0) && swrUpdate(dev, 0x345b, 0x02, 0x02) && swrUpdate(dev, 0x31e1, 0xff, 0x14) &&
         swrUpdate(dev, 0x31df, 0x1f, 0x08);
    static const uint8_t fb[5] = {0x55, 0x44, 0x11, 0, 0};
    for (unsigned i = 0; i < 5 && ok; ++i) ok = swrWrite(dev, (uint16_t)(0x34d0 + i), fb[i]);
    for (uint16_t r : (const uint16_t[]){0x306b, 0x306e, 0x3071, 0x3074}) ok = ok && swrUpdate(dev, r, 0xe0, 0xe0);
    ok = ok && swrUpdate(dev, 0x308f, 0x01, 0);
    if (!ok) { capStage(-1); return false; }
    capStage(2);
    ok = swrUpdate(dev, 0x3022, 0x3f, 0x23) && swrUpdate(dev, 0x3409, 0xf0, 0xf0) && swrUpdate(dev, 0x3408, 0x10, 0x10) &&
         swrUpdate(dev, 0x3417, 0x01, 0x01) && swrUpdate(dev, 0x3022, 0xc0, 0x40) && swrUpdate(dev, 0x345a, 0x01, 0x01) &&
         swrUpdate(dev, 0x3408, 0x18, 0x18) && swrUpdate(dev, 0x3457, 0x03, 0x02) && swrUpdate(dev, 0x300f, 0x40, 0x40) &&
         swrUpdate(dev, 0x3410, 0x0f, 0x03) && swrUpdate(dev, 0x3409, 0x10, 0x10) && swrUpdate(dev, 0x300f, 0x40, 0) &&
         swrUpdate(dev, 0x300e, 0x1f, 16);
    if (!ok) { capStage(-2); return false; }
    capStage(3);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) && swrWrite(dev, (uint16_t)(0x123 + bank), 0) && swrWrite(dev, (uint16_t)(0x124 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x125 + bank), 0) && swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x128 + bank), 2);
    ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) && swrWrite(dev, 0x105, 0x01);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swrWrite(dev, (uint16_t)(0x120 + bank), 0x01);
    if (!ok) { capStage(-3); return false; }
    for (uint32_t bank = 0; bank < 2; ++bank) {
        wr32(m, 0x1224 + 0x40 * bank, 0x01u | (0x01u << 24));
        wr32(m, 0x1228 + 0x40 * bank, 0x02);
        wr32(m, 0x1234 + 0x40 * bank, 0xf0);
    }
    wr32(m, 0x122c, 0);
    capStage(4);
    wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 1);
    wr32(tx, 0x104, (rd32(tx, 0x104) & ~3u) | 1);
    wr32(tx, 0x404, (rd32(tx, 0x404) & ~((3u << 5) | (3u << 1))) | (2u << 5));
    wr32(tx, 0x400, (rd32(tx, 0x400) & ~0x3fu) | 4 | 0x10);
    wr32(tx, 0x400, rd32(tx, 0x400) | 0x20);
    capStage(5);
    if (!ensureMicGraphs()) { capStage(-6); return false; }
    capStage(6);
    IOSleep(300);
    wr32(tx, 0x400, rd32(tx, 0x400) & ~0x10u);
    capStage(7);
    gAudio.micReady = true;
    return true;
}

// The two microphones of a call, as the stock path handset-dmic-endfire sets them: AMIC1 -> ADC1 -> TX decimator 1, and AMIC5 (bias 4) ->
// ADC4 -> TX decimator 3, both with ADC volume 8 and the decimators at 0 dB. ADC1 is already on master port 2 channel 1 (SWR input 0).
// ADC4 is slave data port 2 channel 2; it gets master port 3 channel 2 (SWR input 5) on lane 1, because ADC1 uses lane 2 with the same
// offset. The codec sequence is the one of wcd938x.c and of UniXNU-marble MarbleVoiceMic.h (same codec, calls work there).
bool voiceMics(bool on) {
    static uint8_t dev = 0;
    static bool active = false, ported = false;
    if (on == active) return true;
    const uintptr_t tx = gAudio.txMacro.va, m = gSwr.r.va;
    if (!tx || !m) return !on;
    constexpr uint32_t kDec[] = {0x480, 0x580};
    if (!on) {
        for (uint32_t d : kDec) {
            wr32(tx, d, rd32(tx, d) | 0x10);
            wr32(tx, d, rd32(tx, d) & ~0x20u);
        }
        active = false;
        return swrUpdate(dev, 0x3411, 0xf0, 0) && swrUpdate(dev, 0x3026, 0xc0, 0) && swrUpdate(dev, 0x300e, 0x1f, 16);
    }
    if (!dev) {
        const uint32_t slaves = rd32(m, 0x1090);
        for (unsigned i = 1; i < 11 && !dev; ++i) if ((slaves >> (2 * i)) & 3) dev = (uint8_t)i;
        if (!dev) return false;
    }
    bool ok = true;
    if (!ported) {
        for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
            ok = swrWrite(dev, (uint16_t)(0x222 + bank), 1) && swrWrite(dev, (uint16_t)(0x223 + bank), 0) &&
                 swrWrite(dev, (uint16_t)(0x224 + bank), 0) && swrWrite(dev, (uint16_t)(0x225 + bank), 0) &&
                 swrWrite(dev, (uint16_t)(0x226 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x228 + bank), 1);
        ok = ok && swrWrite(dev, 0x202, 0) && swrWrite(dev, 0x203, 0) && swrWrite(dev, 0x205, 0x02);
        for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swrWrite(dev, (uint16_t)(0x220 + bank), 0x02);
        for (uint32_t bank = 0; bank < 2 && ok; ++bank) {
            wr32(m, 0x1324 + 0x40 * bank, 0x01u | (0x02u << 24));
            wr32(m, 0x1328 + 0x40 * bank, 0x01);
            wr32(m, 0x1334 + 0x40 * bank, 0xf0);
        }
        if (ok) wr32(m, 0x132c, 0);
        ported = ok;
    }
    ok = ok && swrUpdate(dev, 0x3026, 0x3f, 0x23) && swrUpdate(dev, 0x3127, 0x20, 0) && swrUpdate(dev, 0x345a, 0x08, 0x08) &&
         swrUpdate(dev, 0x3409, 0xf0, 0xf0) && swrUpdate(dev, 0x3026, 0xc0, 0x40) && swrUpdate(dev, 0x3011, 0x20, 0x20) &&
         swrUpdate(dev, 0x3411, 0xf0, 0x30) && swrUpdate(dev, 0x3011, 0x20, 0) && swrUpdate(dev, 0x3011, 0x1f, 8) &&
         swrUpdate(dev, 0x300e, 0x1f, 8);
    // The first microphone alone still carries the call when the second one does not answer.
    const uint32_t input[] = {1, 6};
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t d = kDec[i], mux = 0x100 + 8 * (i ? 3u : 1u);
        wr32(tx, mux, (rd32(tx, mux) & ~0xfu) | input[i]);
        wr32(tx, mux + 4, (rd32(tx, mux + 4) & ~3u) | 1);
        wr32(tx, d + 4, (rd32(tx, d + 4) & ~((3u << 5) | (3u << 1))) | (2u << 5));
        wr32(tx, d, (rd32(tx, d) & ~0x3fu) | 4 | 0x10);
        wr32(tx, d, rd32(tx, d) | 0x20);
        wr32(tx, d + 0xc, rd32(tx, d + 0xc));
    }
    IOSleep(60);
    for (uint32_t d : kDec) wr32(tx, d, rd32(tx, d) & ~0x10u);
    active = true;
    IOLog("[fuxi-voice] call microphones dev=%u second=%d dec1=%#x/%#x dec3=%#x/%#x swr=%#x\n", dev, ok ? 1 : 0, rd32(tx, 0x480), rd32(tx, 0x108),
          rd32(tx, 0x580), rd32(tx, 0x118), rd32(m, 0x200));
    return true;
}

bool micBringUp() {
    const uint64_t t0 = nowMs();
    micStage(1);
    if (!micRail()) { micFail(1); return false; }
    Region reset;
    if (!mapRegion(kTlmm + tb_tlmm_ctl(kWcdResetPin), 0x1000, reset)) { micFail(2); return false; }
    wr32(reset.va, 4, 0);
    wr32(reset.va, 0, (1u << 9) | (7u << 6));
    IOSleep(20);
    wr32(reset.va, 4, 1u << 1);
    IOSleep(20);
    micStage(3);
    if (!micPrm()) { micFail(3); return false; }
    micStage(4);
    Region lpi, slew;
    if (!mapRegion(kLpassTlmm, 0xf000, lpi) || !mapRegion(kLpassSlew & ~0xfffULL, 0x1000, slew)) { micFail(4); return false; }
    static const struct { unsigned pin, slew; uint32_t pull; } pins[] = {{0, 0, 0}, {1, 2, 2}, {2, 4, 2}, {14, 6, 2}};
    uint32_t sv = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    for (auto &p : pins) {
        wr32(lpi.va, p.pin * 0x1000, (1u << 2) | p.pull);
        sv = (sv & ~(3u << p.slew)) | (1u << p.slew);
    }
    wr32(slew.va, (uint32_t)(kLpassSlew & 0xfff), sv);
    micStage(5);
    Region va;
    if (!mapRegion(kVaMacro, 0x1000, va) || (!gAudio.txMacro.va && !mapRegion(kTxMacro, 0x1000, gAudio.txMacro))) { micFail(5); return false; }
    Region &tx = gAudio.txMacro;
    wr32(va.va, 0x0, rd32(va.va, 0x0) | 1);
    wr32(va.va, 0x4, rd32(va.va, 0x4) | 3);
    wr32(va.va, 0x4, (rd32(va.va, 0x4) & ~2u) | 1);
    wr32(va.va, 0x80, rd32(va.va, 0x80) | 2);
    for (uint32_t r = 0xd0; r <= 0xd8; r += 4) wr32(va.va, r, (rd32(va.va, r) & ~0xeeu) | 0xccu);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 2);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 1);
    wr32(va.va, 0x8, rd32(va.va, 0x8) & ~2u);
    wr32(tx.va, 0x90, rd32(tx.va, 0x90) | 1);
    wr32(tx.va, 0x0, rd32(tx.va, 0x0) | 1);
    wr32(tx.va, 0x4, rd32(tx.va, 0x4) | 1);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) | 2);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) | 1);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) & ~2u);
    native_mic_stats[10] = (int32_t)rd32(tx.va, 0x0);
    native_mic_stats[11] = (int32_t)rd32(va.va, 0x0);
    micStage(6);
    if (!mapRegion(kSwrTx, 0x10000, gSwr.r)) { micFail(6); return false; }
    const uintptr_t m = gSwr.r.va;
    native_mic_stats[3] = (int32_t)rd32(m, 0x00);
    if ((rd32(m, 0x00) >> 24) != 2) { micFail(7); return false; }
    wr32(m, 0x008, 1);
    IOSleep(1);
    wr32(m, 0x101c, (1u << 3) | 7u);
    wr32(m, 0x500, 1);
    wr32(m, 0x1048, (rd32(m, 0x1048) & ~(0x1fu << 17)) | (0x1fu << 17));
    wr32(m, 0x018, 1);
    wr32(m, 0x5060, 1);
    wr32(m, 0x314, 7u | (1u << 31));
    wr32(m, 0x004, 1);
    wr32(m, 0x004, 2);
    wr32(m, 0x5008, 0xffffffffu);
    wr32(m, 0x5004, 0x1ffff);
    wr32(m, 0x004, 3);
    for (unsigned i = 0; i < 500 && !(rd32(m, 0x5064) & 1); ++i) IOSleep(1);
    native_mic_stats[4] = (int32_t)rd32(m, 0x5064);
    native_mic_stats[13] = (int32_t)rd32(m, 0x100);
    micStage(7);
    uint32_t slaves = 0;
    for (unsigned i = 0; i < 200 && !((slaves = rd32(m, 0x1090)) & 0x3fffcu); ++i) IOSleep(5);
    native_mic_stats[5] = (int32_t)slaves;
    if (!(slaves & 0x3fffcu)) { micFail(8); return false; }
    unsigned dev = 1;
    while (dev < 11 && ((slaves >> (2 * dev)) & 3) == 0) ++dev;
    micStage(8);
    uint8_t efuse = 0, id0 = 0, id1 = 0;
    if (swrRead((uint8_t)dev, 0x34b0, &efuse)) native_mic_stats[8] = efuse;
    if (swrRead((uint8_t)dev, 0x50, &id0) && swrRead((uint8_t)dev, 0x51, &id1)) native_mic_stats[9] = id0 | (id1 << 8);
    native_mic_stats[15] = (int32_t)(nowMs() - t0);
    micStage(9);
    return micStream((uint8_t)dev, tx.va, m);
}

// ---- Shared FastRPC GLINK channel (audiopd + QcomQshSensors) ----
struct __attribute__((packed)) RpcMsg { uint32_t pid, tid; uint64_t ctx; uint32_t handle, sc; uint64_t addr, size; };
struct __attribute__((packed)) RpcRsp { uint64_t ctx; int32_t ret; uint32_t flags, version; };
constexpr uint64_t kRpcPa = 0xd0010000ULL, kRpcSid = 5;
constexpr uint16_t kRpcStreams[] = {0x1005, 0x1085, 0x1065};
volatile int32_t gRpcUp, gRpcRx, gRpcRet = 0x7fffffff;
ShengAdspChannel *gSharedRpcCh = nullptr;
void (*gSensorRpcRx)(void *, const uint8_t *, uint32_t) = nullptr;

void rpcState(void *, int up) { __atomic_store_n(&gRpcUp, up, __ATOMIC_RELEASE); }
void rpcReceive(void *ctx, const uint8_t *data, uint32_t length) {
    __atomic_fetch_add(&gRpcRx, 1, __ATOMIC_RELAXED);
    auto sfn = __atomic_load_n(&gSensorRpcRx, __ATOMIC_ACQUIRE);
    if (sfn) sfn(ctx, data, length);
    if (length >= sizeof(RpcRsp)) {
        RpcRsp r;
        memcpy(&r, data, sizeof r);
        if (r.ctx == 0x3a3) __atomic_store_n(&gRpcRet, r.ret, __ATOMIC_RELEASE);
    }
}

void startAudioPd() {
    static const ShengAdspClient client = {rpcState, rpcReceive};
    native_audio_stats[10] = 1;
    ShengAdspChannel *ch = nullptr;
    for (int i = 0; i < 300 && !ch; ++i) {
        ch = sheng_adsp_channel ? sheng_adsp_channel("fastrpcglink-apps-dsp", 2048, 24, 0, &client, nullptr) : nullptr;
        if (!ch) IOSleep(100);
    }
    if (!ch) {
        IOLog("[fuxi-audio] startAudioPd: fastrpcglink channel unavailable\n");
        native_audio_stats[10] = -1;
        return;
    }
    native_audio_stats[10] = 2;
    for (int i = 0; i < 300 && !__atomic_load_n(&gRpcUp, __ATOMIC_ACQUIRE); ++i) IOSleep(100);
    if (!__atomic_load_n(&gRpcUp, __ATOMIC_ACQUIRE)) {
        IOLog("[fuxi-audio] startAudioPd: fastrpcglink up timeout\n");
        native_audio_stats[10] = -2;
        return;
    }
    native_audio_stats[10] = 3;
    {
        AppsSmmuLock smmuLock;
        native_audio_stats[10] = 4;
        struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
        for (unsigned i = 0; i < sizeof kRpcStreams / sizeof *kRpcStreams; ++i) {
            struct smmu_plan plan = smmu_plan_bypass(&io, kRpcStreams[i], kRpcPa, 4096);
            (void)(plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kRpcStreams[i]));
        }
    }
    native_audio_stats[10] = 5;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kRpcPa, 4096, kIODirectionInOut);
    IOMemoryMap *map = md ? md->map(kIOMapWriteCombineCache) : nullptr;
    if (map) {
        volatile uint64_t *w = reinterpret_cast<volatile uint64_t *>(map->getVirtualAddress());
        for (unsigned i = 0; i < 512; ++i) w[i] = 0;
        const uint64_t base = kRpcPa | (kRpcSid << 32);
        const uint32_t pid = 1002;
        w[0] = base + 128; w[1] = 12; w[2] = base + 160; w[3] = 8; w[4] = base + 192; w[5] = 16;
        w[6] = 1ull; w[7] = 1ull; w[8] = 1ull;
        w[9] = base; w[10] = 4096;
        w[16] = (uint64_t)pid | ((uint64_t)8 << 32);
        w[17] = 0;
        w[20] = 0x0064706f69647561ull; // "audiopd\0"
        __asm__ volatile("dsb sy" ::: "memory");
        RpcMsg msg = {pid, pid, 0x3a3, 1, (8u << 24) | (3u << 16), base, 4096};
        native_audio_stats[10] = 6;
        (void)sheng_adsp_send(ch, &msg, sizeof msg);
        for (int i = 0; i < 30 && __atomic_load_n(&gRpcRet, __ATOMIC_ACQUIRE) == 0x7fffffff; ++i) IOSleep(100);
        native_audio_stats[10] = 7;
        IOLog("[fuxi-audio] startAudioPd: ret=%d rx=%d\n",
              __atomic_load_n(&gRpcRet, __ATOMIC_ACQUIRE), __atomic_load_n(&gRpcRx, __ATOMIC_ACQUIRE));
        map->release();
    }
    if (md) md->release();
    __atomic_store_n(&gSharedRpcCh, ch, __ATOMIC_RELEASE);
    native_audio_stats[10] = 8;
}

bool publishPureKernelAudio() {
    NativeIOA2Config cfg;
    native_ioa2_config_init_defaults(&cfg);
    // Only apply 19.2 MHz ZTS startup slew when running on raw 19.2 MHz CNTVCT_EL0.
    // With timebase-hz=24000000 (exact 500 ticks/frame @ 48 kHz), slew introduces +17.5% rate error.
    mach_timebase_info_data_t tb = {};
    clock_timebase_info(&tb);
    const uint64_t tbHz = (tb.numer != 0u) ? ((1000000000ULL * tb.denom) / tb.numer) : 24000000ULL;
    if (tbHz < 22000000ULL) {
        native_ioa2_config_set_slew_19_2mhz(&cfg);
    }
    cfg.out_safety_frames = 192u;
    cfg.out_latency_frames = kReadLagFrames + kInFlight * kPeriodFrames;
    cfg.in_latency_frames = FUXI_CAP_IN_LATENCY_FRAMES;   // 960 frames (20 ms)
    cfg.in_safety_frames = FUXI_CAP_IN_SAFETY_FRAMES;     // 1920 frames (40 ms) -> 60 ms total
    cfg.initial_route = NATIVE_IOA2_ROUTE_SPEAKER;
    cfg.endpoint_mask = NATIVE_IOA2_EP_SPEAKER | NATIVE_IOA2_EP_RECEIVER |
                        (gAudio.micReady ? NATIVE_IOA2_EP_MIC : 0u);
    cfg.speaker_channels = kChannels;
    cfg.receiver_channels = 1u;
    cfg.mic_channels = kMicChannels;
    cfg.manufacturer = "Apple";
    cfg.service_counters = native_audio_service;
    cfg.on_endpoint_active = onEndpointActive;
    cfg.on_endpoint_active_ctx = nullptr;
    if (const QcomPmicHapticsActuatorOps *hapOps = qcom_pmic_haptics_actuator_ops()) {
        cfg.enable_actuator = true;
        cfg.publish_ahs_ready = true;
        cfg.actuator_ops = reinterpret_cast<const NativeIOA2ActuatorOps *>(hapOps);
    }
    nanoseconds_to_absolutetime(7000000ULL, &gAudio.pacedMinTicks);
    const int rc = native_ioa2_audio_publish(&cfg);
    if (rc != 0) {
        IOLog("[fuxi-audio] native_ioa2_audio_publish failed rc=%d\n", rc);
        return false;
    }
    gAudio.ioa2 = native_ioa2_audio_state();
    IOLog("[fuxi-audio] published IOA2 tbHz=%llu slew=%u safety=%u lag=%u in_lat=%u in_safe=%u\n",
          (unsigned long long)tbHz, (unsigned)cfg.enable_zts_slew,
          (unsigned)cfg.out_safety_frames, (unsigned)kReadLagFrames,
          (unsigned)cfg.in_latency_frames, (unsigned)cfg.in_safety_frames);
    return gAudio.ioa2 != nullptr;
}

void serve() {
    for (;;) {
        if (gAudio.selftestReportPending && nowMs() >= gAudio.selftestReportAt) {
            gAudio.selftestReportPending = false;
            IOLog("[fuxi-voice] selftest report hs_rc=%d hs_idle=%d hs_rx=%#x hs_tx=%#x hs_st=%d spk_rc=%d spk_idle=%d spk_rx=%#x spk_tx=%#x spk_st=%d variant=%u\n",
                  gAudio.selftestRc, gAudio.selftestIdleRc, gAudio.selftestSnapRx,
                  gAudio.selftestSnapTx, gAudio.selftestSnapSt1,
                  gAudio.selftestRc2, gAudio.selftestIdleRc2, gAudio.selftestSnapRx2,
                  gAudio.selftestSnapTx2, gAudio.selftestSnapSt1b, (unsigned)gAudio.txOpenVariant);
        }
        const uint32_t seenWake = __atomic_load_n(&gAudio.wakeSeq, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&gAudio.sleepRequested, __ATOMIC_ACQUIRE)) {
            if (gAudio.running) stopOutput();
            if (gAudio.capturing) stopInput();
            const uint32_t seq = __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE);
            __atomic_store_n(&gAudio.sleepAcked, seq, __ATOMIC_RELEASE);
            IOSleep(50);
            continue;
        }
        if (gAudio.ioa2) {
            const bool spk = __atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE) != 0;
            const bool rcv = __atomic_load_n(&gAudio.ioa2->receiver_running, __ATOMIC_ACQUIRE) != 0;
            const bool mic = __atomic_load_n(&gAudio.ioa2->mic_running, __ATOMIC_ACQUIRE) != 0;
            QcomFuxiAudioPlan plan;
            const int stepRc = qcom_fuxi_audio_step(&gAudio.rt, spk, rcv, mic, &plan);
            if (stepRc != 0)
                IOLog("[fuxi-voice] step rc=%d phase=%u route=%u\n", stepRc,
                      (unsigned)plan.voice_phase, (unsigned)plan.voice_route);
            static int lastPhase = -1;
            static uint32_t lastRoute = 0xffffffffu;
            if ((int)plan.voice_phase != lastPhase || (uint32_t)plan.voice_route != lastRoute) {
                IOLog("[fuxi-voice] phase %d -> %d route %u vcpm=%d mic=%d\n",
                      lastPhase, (int)plan.voice_phase, (unsigned)plan.voice_route,
                      plan.voice_vcpm_active ? 1 : 0, plan.want_mic_hw ? 1 : 0);
                lastPhase = (int)plan.voice_phase;
                lastRoute = (uint32_t)plan.voice_route;
            }
            gAudio.wantOutput = plan.want_pcm_output;
            // The volume of a call is set in the amplifiers: on latch108c the sound processor never answered the level sent
            // while the call ran (token 78), nor anything after it, and the call was silent. The microphones are the other suspect.
            // iOS keeps 0..100 per endpoint: 0.3 dB for each step below 100. Everything else plays without attenuation.
            uint32_t attenuation = 0;
            if (plan.voice_vcpm_active) {
                const uint32_t v = plan.voice_route == QCOM_VOICE_ROUTE_HANDSET
                                   ? __atomic_load_n(&gAudio.ioa2->receiver_volume, __ATOMIC_ACQUIRE)
                                   : __atomic_load_n(&gAudio.ioa2->speaker_volume, __ATOMIC_ACQUIRE);
                attenuation = v >= 100u ? 0u : (100u - v) * 12u / 5u;
            }
            static uint32_t lastAttenuation = 0, loggedAttenuation = 0;
            if (attenuation != lastAttenuation) {
                const int rc = qcom_cs35l41_set_attenuation(&gAudio.amps, attenuation);
                if (rc == 0 || attenuation != loggedAttenuation) IOLog("[fuxi-voice] amplifier volume route=%u -%u/8 dB rc=%d\n", (unsigned)plan.voice_route, attenuation, rc);
                loggedAttenuation = attenuation;
                if (rc == 0) lastAttenuation = attenuation;
            }
            static uint64_t nextVoiceAmpDiag = 0;
            if (plan.voice_vcpm_active) {
                const uint64_t tnow = nowMs();
                if (tnow >= nextVoiceAmpDiag) {
                    readAmpStatus();
                    IOLog("[fuxi-voice] ampdiag phase=%u route=%u lk=%d errs=%d irq1=%#x/%#x irq3=%#x/%#x adsp=%s\n",
                          (unsigned)plan.voice_phase, (unsigned)plan.voice_route,
                          (int)native_audio_stats[7], (int)native_audio_stats[8],
                          (unsigned)native_audio_amps[0][2], (unsigned)native_audio_amps[1][2],
                          (unsigned)native_audio_amps[0][3], (unsigned)native_audio_amps[1][3], native_adsp_text);
                    nextVoiceAmpDiag = tnow + 2000u;
                }
            } else {
                nextVoiceAmpDiag = 0;
            }
            if (plan.want_pcm_output) {
                const uint32_t wantRoute = (plan.pcm_output_route == QCOM_CS35L41_ROUTE_EARPIECE_HANDSET)
                                           ? NATIVE_IOA2_ROUTE_RECEIVER
                                           : NATIVE_IOA2_ROUTE_SPEAKER;
                gAudio.stopAsked = 0;
                startOutput(wantRoute);
            } else if (plan.voice_vcpm_active) {
                gAudio.stopAsked = 0;
                if (gAudio.running) pumpOutput(false);
            } else if (gAudio.running && !gAudio.stopAsked) {
                gAudio.stopAsked = nowMs();
                if (!gAudio.statusRead && gAudio.done - gAudio.first >= 10u) {
                    readAmpStatus();
                    gAudio.statusRead = true;
                }
                pumpOutput(false);
            } else if (gAudio.running && nowMs() - gAudio.stopAsked >= kKeepMs) {
                gAudio.stopAsked = 0;
                if (!gAudio.statusRead) {
                    readAmpStatus();
                    gAudio.statusRead = true;
                }
                stopOutput();
            } else if (gAudio.running) {
                pumpOutput(false);
            }
            if (plan.want_pcm_input) {
                if (!gAudio.capturing) {
                    startInput();
                } else if (gAudio.ioa2 &&
                           __atomic_load_n(&gAudio.ioa2->input_epoch, __ATOMIC_ACQUIRE) != gAudio.inActiveEpoch) {
                    resetInputSync();
                }
            } else if (gAudio.capturing) {
                stopInput();
            }
            native_ioa2_audio_tick();
        }
        ArAnswer a;
        uint64_t rxHost = 0;
        // 50 ms during a call: the volume keys have no wake-up of their own.
        const bool inCall = qcom_fuxi_audio_get_voice_phase(&gAudio.rt) >= VOICE_PHASE_EARLY_MEDIA;
        if (nextAnswer(a, (gAudio.running || gAudio.capturing) ? 10 : inCall ? 50 : 1000, &seenWake, &rxHost)) {
            handle(a, rxHost);
            while (nextAnswer(a, 0, &seenWake, &rxHost)) handle(a, rxHost);
        }
    }
}

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fuxi-audio");
    const uint64_t start = nowMs();
    stage(10);
    if (!setupBuffer()) { fail(10); return; }
    if (!setupSmmu()) { fail(11); return; }
    stage(20);
    if (!setupPins()) { fail(20); return; }
    stage(30);
    if (!setupClocks()) { fail(30); return; }
    if (!setupBus()) { fail(31); return; }
    stage(40);
    if (!setupAmps()) { fail(40); return; }
    const QcomFuxiAudioTransportOps rtOps = {
        rtGprSend, wcdMicSetPath, rtWakeLoop, rtPcmQuiesce,
        rtVoiceGraphOpen, rtVoiceGraphCal, rtVoiceGraphClose, rtVoiceGraphPersist,
        nullptr, nullptr
    };
    (void)qcom_fuxi_audio_rt_init(&gAudio.rt, &gAudio.amps, &rtOps, nullptr, kVoicePort);
    (void)qcom_fuxi_audio_rt_set_external_pcm_graphs(&gAudio.rt, true);
    stage(50);
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel ? sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr) : nullptr;
    if (!gAudio.channel) { fail(50); return; }
    startAudioPd();
    if (!waitUp(60000)) { fail(51); return; }
    stage(51);
    if (!dspReady()) return;
    stage(52);
    if (!openGraphs()) return;
    stage(56);
    if (gAudio.mode & 4) micBringUp();
    {
        /* One-shot boot self-test of the complete cellular voice graph bring-up
         * while normal PCM output/capture is active (same preconditions as a call).
         * TX graphs fail stock APM open; try payload transforms in one boot and
         * cache the first accepted variant for live calls. */
        IOLog("[fuxi-voice] selftest begin mic=%d\n", gAudio.micReady ? 1 : 0);
        startOutput(NATIVE_IOA2_ROUTE_RECEIVER);
        startInput();
        IOLog("[fuxi-voice] selftest pcm run=%d cap=%d\n", gAudio.running ? 1 : 0, gAudio.capturing ? 1 : 0);
        /* Normal PCM stays quiesced while the TX GRAPH_OPEN variants are tried. */
        stopOutput();
        stopInput();
        int chosen = -1, lastRc = -1, lastSt = 0;
        uint32_t lastRx = 0, lastTx = 0;
        for (unsigned cand = 0; cand < kTxVariantCount; ++cand) {
            startOutput(NATIVE_IOA2_ROUTE_RECEIVER);
            startInput();
            gAudio.txDiagOverride = 1; gAudio.txDiagVariant = (uint8_t)cand;
            const int rc = qcom_fuxi_audio_voice_set_phase(&gAudio.rt, VOICE_PHASE_DUPLEX, 0u,
                                                           QCOM_VOICE_ROUTE_HANDSET);
            const uint32_t rxSnap = (gAudio.rt.voice_rx_open ? 1u : 0u) | (gAudio.rt.voice_rx_started ? 2u : 0u);
            const uint32_t txSnap = (gAudio.rt.voice_tx_open ? 1u : 0u) | (gAudio.rt.voice_tx_started ? 2u : 0u);
            const int stSnap = (int)native_audio_stats[1];
            IOLog("[fuxi-voice] selftest cand=%u rc=%d phase=%u rx=%#x tx=%#x st=%d\n",
                  cand, rc, (unsigned)gAudio.rt.voice_phase, rxSnap, txSnap, stSnap);
            lastRc = rc; lastRx = rxSnap; lastTx = txSnap; lastSt = stSnap;
            (void)qcom_fuxi_audio_voice_set_phase(&gAudio.rt, VOICE_PHASE_IDLE, 0u, QCOM_VOICE_ROUTE_HANDSET);
            if (rc == 0) {
                chosen = (int)cand;
                gAudio.txOpenVariant = (uint8_t)cand;
                gAudio.selftestRc = 0;
                gAudio.selftestSnapRx = rxSnap;
                gAudio.selftestSnapTx = txSnap;
                gAudio.selftestSnapSt1 = stSnap;
                break;
            }
        }
        if (chosen < 0) {
            /* Diagnostic: open the sanitized TX graph alone (no RX open) to tell
             * whether APM rejects the sanitized TX payload itself or the pairing. */
            gAudio.txDiagOverride = 1; gAudio.txDiagVariant = 16;
            const int txSan = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_OPEN, 0x72000001u,
                                                 FUXI_VOICE_GRAPH_TX_HANDSET, FUXI_VOICE_GRAPH_PAYLOAD_OPEN);
            IOLog("[fuxi-voice] selftest tx16_only open rc=%d\n", txSan);
            if (txSan == 0) {
                const int txSanClose = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_CLOSE, 0x72000002u,
                                                          FUXI_VOICE_GRAPH_TX_HANDSET, FUXI_VOICE_GRAPH_PAYLOAD_CLOSE);
                IOLog("[fuxi-voice] selftest tx16_only close rc=%d\n", txSanClose);
            }
            /* Probe ACDB subgraphs individually and alternate TX GKVs from the
             * same Tutu ACDB, then raw #315 standalone.  Run after the variant
             * loop so any partial open/close state cannot poison candidates. */
            const int txClean = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_CLOSE, 0x72000003u,
                                                  FUXI_VOICE_GRAPH_TX_HANDSET, FUXI_VOICE_GRAPH_PAYLOAD_CLOSE);
            IOLog("[fuxi-voice] probe tx_close_after_fail rc=%d\n", txClean);
            IOLog("[fuxi-voice] probe begin\n");
            for (unsigned pass = 0; pass < 2u; ++pass) {
                for (unsigned ai = 0; ai < FUXI_ALT_TX_COUNT; ++ai) {
                    const FuxiAltVoiceGraph &ag = kFuxiAltVoiceGraphs[ai];
                    const bool isSg = asciiContains(ag.name, "_sg");
                    if ((pass == 0u) != isSg) continue;
                    const uint32_t tok = 0x73000000u + ai * 2u;
                    const int arc = sendVoiceRawOob(QCOM_AR_OP_GRAPH_OPEN, tok,
                                                    kFuxiAltVoiceData + ag.open_offset,
                                                    ag.open_size, ag.name);
                    IOLog("[fuxi-voice] probe %s open rc=%d\n", ag.name, arc);
                    if (arc == 0) {
                        const int crc = sendVoiceRawOob(QCOM_AR_OP_GRAPH_CLOSE, tok + 1u,
                                                        kFuxiAltVoiceData + ag.close_offset,
                                                        ag.close_size, ag.name);
                        IOLog("[fuxi-voice] probe %s close rc=%d\n", ag.name, crc);
                    }
                }
            }
            gAudio.txDiagOverride = 1; gAudio.txDiagVariant = 0;
            const int txRawOnly = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_OPEN, 0x74000001u,
                                                    FUXI_VOICE_GRAPH_TX_HANDSET, FUXI_VOICE_GRAPH_PAYLOAD_OPEN);
            IOLog("[fuxi-voice] probe tx_raw_only open rc=%d\n", txRawOnly);
            if (txRawOnly == 0) {
                const int txRawClose = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_CLOSE, 0x74000002u,
                                                         FUXI_VOICE_GRAPH_TX_HANDSET, FUXI_VOICE_GRAPH_PAYLOAD_CLOSE);
                IOLog("[fuxi-voice] probe tx_raw_only close rc=%d\n", txRawClose);
            }
            IOLog("[fuxi-voice] probe done\n");
        }
        gAudio.txDiagOverride = 0; gAudio.txDiagVariant = 0;
        if (chosen < 0) {
            gAudio.txOpenVariant = 0;
            gAudio.selftestRc = lastRc;
            gAudio.selftestSnapRx = lastRx;
            gAudio.selftestSnapTx = lastTx;
            gAudio.selftestSnapSt1 = lastSt;
        }
        const int st1 = gAudio.selftestRc;
        IOLog("[fuxi-voice] selftest duplex rc=%d rx_open=%d rx_start=%d tx_open=%d tx_start=%d run=%d cap=%d st1=%d variant=%d\n",
              st1, (int)(gAudio.selftestSnapRx & 1u), (int)((gAudio.selftestSnapRx >> 1) & 1u),
              (int)(gAudio.selftestSnapTx & 1u), (int)((gAudio.selftestSnapTx >> 1) & 1u),
              gAudio.running ? 1 : 0, gAudio.capturing ? 1 : 0, gAudio.selftestSnapSt1,
              (int)gAudio.txOpenVariant);
        IOSleep(150);
        const int st2 = qcom_fuxi_audio_voice_set_phase(&gAudio.rt, VOICE_PHASE_IDLE, 0u,
                                                        QCOM_VOICE_ROUTE_HANDSET);
        gAudio.selftestIdleRc = st2;
        IOSleep(100);
        IOLog("[fuxi-voice] selftest idle rc=%d phase=%u rx_open=%d tx_open=%d run=%d cap=%d st1=%d variant=%d\n",
              st2, (unsigned)gAudio.rt.voice_phase, gAudio.rt.voice_rx_open ? 1 : 0,
              gAudio.rt.voice_tx_open ? 1 : 0, gAudio.running ? 1 : 0, gAudio.capturing ? 1 : 0,
              (int)native_audio_stats[1], (int)gAudio.txOpenVariant);
        int st3 = -1, st4 = 0;
        if (chosen >= 0) {
            /* Second pass: speakerphone route exercises the other RX/TX ACDB pair
             * and the close/reopen cycle of the normal MIC/CAPTURE graphs. */
            startOutput(NATIVE_IOA2_ROUTE_SPEAKER);
            startInput();
            st3 = qcom_fuxi_audio_voice_set_phase(&gAudio.rt, VOICE_PHASE_DUPLEX, 0u,
                                                  QCOM_VOICE_ROUTE_SPEAKERPHONE);
            gAudio.selftestRc2 = st3;
            gAudio.selftestSnapRx2 = (gAudio.rt.voice_rx_open ? 1u : 0u) | (gAudio.rt.voice_rx_started ? 2u : 0u);
            gAudio.selftestSnapTx2 = (gAudio.rt.voice_tx_open ? 1u : 0u) | (gAudio.rt.voice_tx_started ? 2u : 0u);
            gAudio.selftestSnapSt1b = (int)native_audio_stats[1];
            IOSleep(150);
            IOLog("[fuxi-voice] selftest spk rc=%d phase=%u rx_open=%d rx_start=%d tx_open=%d tx_start=%d run=%d cap=%d st1=%d variant=%d\n",
                  st3, (unsigned)gAudio.rt.voice_phase, gAudio.rt.voice_rx_open ? 1 : 0,
                  gAudio.rt.voice_rx_started ? 1 : 0, gAudio.rt.voice_tx_open ? 1 : 0,
                  gAudio.rt.voice_tx_started ? 1 : 0, gAudio.running ? 1 : 0, gAudio.capturing ? 1 : 0,
                  (int)native_audio_stats[1], (int)gAudio.txOpenVariant);
            st4 = qcom_fuxi_audio_voice_set_phase(&gAudio.rt, VOICE_PHASE_IDLE, 0u,
                                                  QCOM_VOICE_ROUTE_HANDSET);
            gAudio.selftestIdleRc2 = st4;
        } else {
            gAudio.selftestRc2 = -1;
            gAudio.selftestSnapRx2 = 0;
            gAudio.selftestSnapTx2 = 0;
            gAudio.selftestSnapSt1b = lastSt;
            gAudio.selftestIdleRc2 = 0;
            IOSleep(50);
            IOLog("[fuxi-voice] selftest spk skipped (no TX variant opened)\n");
        }
        gAudio.selftestReportAt = nowMs() + 400u;
        gAudio.selftestReportPending = true;
        IOSleep(100);
        if (gAudio.running) stopOutput();
        if (gAudio.capturing) stopInput();
        IOLog("[fuxi-voice] selftest done run=%d cap=%d rc=%d/%d rc2=%d/%d variant=%d\n",
              gAudio.running ? 1 : 0, gAudio.capturing ? 1 : 0, st1, st2, st3, st4,
              (int)gAudio.txOpenVariant);
        if (gVoiceStartFail) {
            IOLog("[fuxi-voice] probe startfail=%d\n", (int)gVoiceStartFail);
            static const uint32_t kRxHs[5] = {0xB000016Au, 0xB0000045u, 0xB00001D9u, 0xB0000041u, 0xB0000040u};
            static const uint32_t kTxHs[3] = {0xB000003Fu, 0xB00000B1u, 0xB0000039u};
            static const uint32_t kRxSp[5] = {0xB0000002u, 0xB0000043u, 0xB0000042u, 0xB0000041u, 0xB0000040u};
            static const uint32_t kTxSp[3] = {0xB000003Fu, 0xB00000AFu, 0xB0000003u};
            gAudio.txDiagOverride = 1; gAudio.txDiagVariant = 0;
            auto probeOpen = [](uint32_t graph, uint32_t tok) -> int {
                int rc = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_OPEN, tok, graph, FUXI_VOICE_GRAPH_PAYLOAD_OPEN);
                if (rc != 0) { IOLog("[fuxi-voice] probe open g=%u rc=%d\n", graph, rc); return rc; }
                rc = sendVoiceGraphOob(QCOM_AR_OP_SET_CFG, tok + 1u, graph, FUXI_VOICE_GRAPH_PAYLOAD_CAL);
                if (rc == 0) rc = sendVoiceGraphOob(QCOM_AR_OP_REGISTER_CFG, tok + 2u, graph, FUXI_VOICE_GRAPH_PAYLOAD_PERSIST0);
                if (rc == 0) rc = sendVoiceGraphOob(QCOM_AR_OP_REGISTER_CFG, tok + 3u, graph, FUXI_VOICE_GRAPH_PAYLOAD_PERSIST0 + 1u);
                if (rc == 0) rc = sendVoiceGraphOob(QCOM_AR_OP_REGISTER_CFG, tok + 4u, graph, FUXI_VOICE_GRAPH_PAYLOAD_PERSIST0 + 2u);
                return rc;
            };
            auto probeClose = [](uint32_t graph, uint32_t tok) {
                const int rc = sendVoiceGraphOob(QCOM_AR_OP_GRAPH_CLOSE, tok, graph, FUXI_VOICE_GRAPH_PAYLOAD_CLOSE);
                IOLog("[fuxi-voice] probe close g=%u rc=%d\n", graph, rc);
            };
            if (probeOpen(FUXI_VOICE_GRAPH_RX_HANDSET, 0x71000001u) == 0) {
                IOLog("[fuxi-voice] probe rx_h_only\n");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kRxHs, 5u, "rx_h_only_prep");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kRxHs, 5u, "rx_h_only_start");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kRxHs, 5u, "rx_h_only_stop");
                probeClose(FUXI_VOICE_GRAPH_RX_HANDSET, 0x71000006u);
            }
            if (probeOpen(FUXI_VOICE_GRAPH_TX_HANDSET, 0x71000011u) == 0) {
                IOLog("[fuxi-voice] probe tx_h_only\n");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kTxHs, 3u, "tx_h_only_prep");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kTxHs, 3u, "tx_h_only_start");
                sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kTxHs, 3u, "tx_h_only_stop");
                probeClose(FUXI_VOICE_GRAPH_TX_HANDSET, 0x71000016u);
            }
            if (probeOpen(FUXI_VOICE_GRAPH_RX_HANDSET, 0x71000021u) == 0) {
                if (probeOpen(FUXI_VOICE_GRAPH_TX_HANDSET, 0x71000031u) == 0) {
                    IOLog("[fuxi-voice] probe hs_pair\n");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kRxHs, 5u, "hs_rx_prep");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kTxHs, 3u, "hs_tx_prep");
                    const int rx1 = sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kRxHs, 5u, "hs_rx_start1");
                    const int tx1 = sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kTxHs, 3u, "hs_tx_start1");
                    if (rx1 != 0) sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kRxHs, 5u, "hs_rx_start_retry");
                    if (tx1 != 0) sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kTxHs, 3u, "hs_tx_start_retry");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kTxHs, 3u, "hs_tx_stop");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kRxHs, 5u, "hs_rx_stop");
                    probeClose(FUXI_VOICE_GRAPH_TX_HANDSET, 0x71000036u);
                }
                probeClose(FUXI_VOICE_GRAPH_RX_HANDSET, 0x71000026u);
            }
            if (probeOpen(FUXI_VOICE_GRAPH_RX_SPEAKER, 0x71000041u) == 0) {
                if (probeOpen(FUXI_VOICE_GRAPH_TX_SPEAKER, 0x71000051u) == 0) {
                    IOLog("[fuxi-voice] probe spk_pair\n");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kRxSp, 5u, "spk_rx_prep");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_PREPARE, kTxSp, 3u, "spk_tx_prep");
                    const int tx1 = sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kTxSp, 3u, "spk_tx_start1");
                    const int rx1 = sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kRxSp, 5u, "spk_rx_start1");
                    if (tx1 != 0) sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kTxSp, 3u, "spk_tx_start_retry");
                    if (rx1 != 0) sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_START, kRxSp, 5u, "spk_rx_start_retry");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kRxSp, 5u, "spk_rx_stop");
                    sendVoiceGraphListSync(QCOM_AR_OP_GRAPH_STOP, kTxSp, 3u, "spk_tx_stop");
                    probeClose(FUXI_VOICE_GRAPH_TX_SPEAKER, 0x71000056u);
                }
                probeClose(FUXI_VOICE_GRAPH_RX_SPEAKER, 0x71000046u);
            }
            gAudio.txDiagOverride = 0; gAudio.txDiagVariant = 0;
            IOLog("[fuxi-voice] probe done\n");
        }
    }
    if (!publishPureKernelAudio()) { fail(58); return; }
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    stage(60);
    IOLog("[fuxi-audio] pure-kernel NativeIOA2Audio ready in %d ms (amps=0x%x mic=%d)\n",
          native_audio_stats[15], (unsigned)native_audio_stats[6], gAudio.micReady ? 1 : 0);
    serve();
}

// ---- QcomSdx70Baseband Voice Call Callbacks -> QcomFuxiAudioRt VCPM (thread-safe queue) ----
void voiceOnLocalRingback(void *, uint64_t, unsigned sub, bool active) {
    if (!gAudioPtr) return;
    IOLog("[fuxi-voice] cb local_ringback sub=%u active=%d\n", sub, active ? 1 : 0);
    (void)qcom_fuxi_audio_post_voice_local_ringback(&gAudio.rt, sub, active);
}
void voiceOnEarlyMedia(void *, uint64_t, unsigned sub, uint32_t vsid, bool active) {
    if (!gAudioPtr) return;
    IOLog("[fuxi-voice] cb early_media sub=%u vsid=%#x active=%d\n", sub, vsid, active ? 1 : 0);
    (void)qcom_fuxi_audio_post_voice_early_media(&gAudio.rt, sub, active);
}
void voiceOnCallGrant(void *, uint64_t, unsigned sub, uint32_t vsid) {
    if (!gAudioPtr) return;
    IOLog("[fuxi-voice] cb call_grant sub=%u vsid=%#x\n", sub, vsid);
    (void)qcom_fuxi_audio_post_voice_call_grant(&gAudio.rt, sub);
}
void voiceOnCallEnd(void *) {
    if (!gAudioPtr) return;
    IOLog("[fuxi-voice] cb call_end\n");
    (void)qcom_fuxi_audio_post_voice_call_end(&gAudio.rt);
}
int audioCallMute(bool muted) {
    if (!gAudioPtr || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return -1;
    IOLog("[fuxi-voice] mute button %d\n", muted ? 1 : 0);
    return qcom_fuxi_audio_post_voice_mic_mute(&gAudio.rt, muted);
}
void voiceOnMicMute(void *, bool muted) { (void)audioCallMute(muted); }
const struct qcom_sdx70_voice_callbacks kVoiceCallbacks = {
    .context = nullptr,
    .on_local_ringback = voiceOnLocalRingback,
    .on_early_media = voiceOnEarlyMedia,
    .on_call_grant = voiceOnCallGrant,
    .on_call_end = voiceOnCallEnd,
    .on_mic_mute = voiceOnMicMute,
};

}  // namespace

// The mute button of a call (kern.fuxi_call_mute, written by fuxi-cellular when CommCenter reports a change).
extern "C" int fuxi_audio_call_mute(int muted) {
    return audioCallMute(muted != 0);
}

extern "C" const struct qcom_sdx70_voice_callbacks *fuxi_audio_voice_callbacks(void) {
    return &kVoiceCallbacks;
}

extern "C" void sheng_audio_sleep_quiesce(void) {
    if (!gAudioPtr || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return;
    const uint32_t already = __atomic_exchange_n(&gAudio.sleepRequested, 1u, __ATOMIC_ACQ_REL);
    const uint32_t seq = already ? __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE)
                                 : __atomic_add_fetch(&gAudio.sleepSeq, 1u, __ATOMIC_ACQ_REL);
    wakeLoop();
    for (unsigned i = 0; i < 100u; ++i) {
        if ((int32_t)(__atomic_load_n(&gAudio.sleepAcked, __ATOMIC_ACQUIRE) - seq) >= 0) break;
        IOSleep(5);
    }
}

// FastRPC GLINK sharing exports (both legacy fuxi_fastrpc_* and QcomQshSensors qcom_qsh_fastrpc_* names).
extern "C" ShengAdspChannel *fuxi_fastrpc_channel(void) {
    return __atomic_load_n(&gSharedRpcCh, __ATOMIC_ACQUIRE);
}
extern "C" void fuxi_fastrpc_set_sensor_rx(void (*fn)(void *, const uint8_t *, uint32_t)) {
    __atomic_store_n(&gSensorRpcRx, fn, __ATOMIC_RELEASE);
}
extern "C" void *qcom_qsh_fastrpc_channel(void) {
    return fuxi_fastrpc_channel();
}
extern "C" int qcom_qsh_fastrpc_send(void *ch, const void *data, uint32_t length) {
    return (ch && sheng_adsp_send) ? sheng_adsp_send(static_cast<ShengAdspChannel *>(ch), data, length) : -1;
}
extern "C" void qcom_qsh_fastrpc_set_rx(void (*fn)(void *, const uint8_t *, uint32_t)) {
    fuxi_fastrpc_set_sensor_rx(fn);
}

extern "C" void sheng_audio_probe(void) {
    unsigned mode = 12;
    PE_parse_boot_argn("audio", &mode, sizeof mode);
    if (!mode || mode > 15 || native_audio_stats[0]) return;
    if (!gAudioPtr) gAudioPtr = static_cast<Audio *>(IOMallocZeroData(sizeof(Audio)));
    if (!gAudioPtr) { fail(2); return; }
    gAudio.mode = mode;
    native_audio_stats[0] = 1;
    if (!&sheng_adsp_channel || !&sheng_adsp_send) { fail(1); return; }
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    if (!gAudio.lock || !gAudio.ringLock) { fail(2); return; }
    thread_t thread = nullptr;
    if (kernel_thread_start_priority(audioThread, nullptr, MAXPRI_KERNEL, &thread) != KERN_SUCCESS) { fail(3); return; }
    thread_deallocate(thread);
}
