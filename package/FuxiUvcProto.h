// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-kernel UVC 1.1 Bulk-IN protocol descriptors, multi-mode negotiation, and packet helpers
// for Xiaomi 13 (fuxi, SM8550: IMX800 Wide, OV13B10 Ultrawide, S5K3K1 3.2x Tele, OV32C Front).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace fuxi_uvc {

constexpr uint32_t kCamRear      = 0u; // Sony IMX800 Leica Main (multi-lens rear via optical zoom)
constexpr uint32_t kCamFront     = 1u; // OmniVision OV32C Front (CCI1 M1)
constexpr uint32_t kCamRearUltra = 2u; // OmniVision OV13B10 Rear Ultrawide (CCI0 M0)
constexpr uint32_t kCamRearTele  = 3u; // Samsung S5K3K1 Rear 3.2x Telephoto (CCI1 M0)
constexpr uint32_t kCamCount     = 4u; // Maximum exposed virtual UVC ports

constexpr uint16_t kUsbVendorId       = 0x2717u; // Xiaomi
constexpr uint16_t kUsbProductFront   = 0x8550u;
constexpr uint16_t kUsbProductRear    = 0x8551u;
constexpr uint16_t kUsbProductUltra   = 0x8552u;
constexpr uint16_t kUsbProductTele    = 0x8553u;

constexpr uint32_t kFrameWidth        = 1280u;
constexpr uint32_t kFrameHeight       = 720u;
constexpr uint32_t kFrameBytes        = kFrameWidth * kFrameHeight * 2u; // 1,843,200 B YUY2
constexpr uint32_t kMaxFrameWidth     = 1920u;
constexpr uint32_t kMaxFrameHeight    = 1080u;
constexpr uint32_t kMaxFrameBytes     = kMaxFrameWidth * kMaxFrameHeight * 2u; // 4,147,200 B YUY2
constexpr uint32_t kMaxPayloadBytes   = 65536u;
constexpr uint32_t kInterval30Fps     = 333333u;   // 30 fps in 100 ns units
constexpr uint32_t kInterval60Fps     = 166666u;   // 60 fps in 100 ns units
constexpr uint32_t kFrameInterval100  = kInterval30Fps;
constexpr uint32_t kClockHz           = 48000000u; // 48 MHz UVC clock
constexpr uint32_t kHeaderBytes       = 12u;

// UVC 1.1 Payload Header bmHeaderInfo bits (Table 2-6)
constexpr uint8_t kBfhFid = 0x01u;
constexpr uint8_t kBfhEof = 0x02u;
constexpr uint8_t kBfhPts = 0x04u;
constexpr uint8_t kBfhScr = 0x08u;
constexpr uint8_t kBfhSti = 0x20u;
constexpr uint8_t kBfhEoh = 0x80u;

// UVC 1.1 Entity IDs & Control Selectors
constexpr uint8_t kEntityCameraTerminal = 1u;
constexpr uint8_t kEntityProcessingUnit = 2u;
constexpr uint8_t kEntityOutputTerminal = 3u;

// Camera Terminal Control Selectors (UVC 1.1 A.9.4)
constexpr uint8_t kCtAeModeControl       = 0x02u;
constexpr uint8_t kCtExposureTimeAbs     = 0x04u;
constexpr uint8_t kCtFocusAbs            = 0x06u;
constexpr uint8_t kCtFocusAuto           = 0x08u;
constexpr uint8_t kCtZoomAbs             = 0x0Bu;

// Processing Unit Control Selectors (UVC 1.1 A.9.5)
constexpr uint8_t kPuBrightness          = 0x02u;
constexpr uint8_t kPuGain                = 0x04u;
constexpr uint8_t kPuPowerLineFreq       = 0x05u;
constexpr uint8_t kPuWbTemp              = 0x0Au;
constexpr uint8_t kPuWbTempAuto          = 0x0Bu;

// VideoStreaming Interface Control Selectors (UVC 1.1 A.9.7)
constexpr uint8_t kVsProbeControl        = 0x01u;
constexpr uint8_t kVsCommitControl       = 0x02u;
constexpr uint8_t kVsStillProbeControl   = 0x03u;
constexpr uint8_t kVsStillCommitControl  = 0x04u;
constexpr uint8_t kVsStillImageTrigger   = 0x05u;

// UVC 1.1 Request Codes (Table A-8)
constexpr uint8_t kUvcSetCur  = 0x01u;
constexpr uint8_t kUvcGetCur  = 0x81u;
constexpr uint8_t kUvcGetMin  = 0x82u;
constexpr uint8_t kUvcGetMax  = 0x83u;
constexpr uint8_t kUvcGetRes  = 0x84u;
constexpr uint8_t kUvcGetLen  = 0x85u;
constexpr uint8_t kUvcGetInfo = 0x86u;
constexpr uint8_t kUvcGetDef  = 0x87u;

// Optical rear lens zoom thresholds (in 0.01x units: 60 = 0.6x UW, 100 = 1.0x Wide, 320 = 3.2x Tele)
constexpr uint16_t kZoomMin     = 60u;
constexpr uint16_t kZoomDefault = 100u;
constexpr uint16_t kZoomMax     = 320u;
constexpr uint16_t kZoomUltraTh = 85u;
constexpr uint16_t kZoomTeleTh  = 250u;

struct FrameSpec {
    uint8_t  index;
    uint16_t width;
    uint16_t height;
    uint32_t frameBytes;
    bool     supports60Fps;
    bool     isStillAspect4x3;
};

static constexpr FrameSpec kFrameSpecs[3] = {
    { 1u, 1280u,  720u, 1280u *  720u * 2u, true,  false }, // 720p 16:9 @ 30/60 fps
    { 2u, 1920u, 1080u, 1920u * 1080u * 2u, true,  false }, // 1080p 16:9 @ 30/60 fps
    { 3u, 1600u, 1200u, 1600u * 1200u * 2u, false, true  }, // 4:3 photo viewfinder @ 30 fps
};

static constexpr FrameSpec kStillSpecs[2] = {
    { 1u, 1600u, 1200u, 1600u * 1200u * 2u, false, true  }, // 4:3 still capture
    { 2u, 1920u, 1080u, 1920u * 1080u * 2u, false, false }, // 16:9 still capture
};

struct __attribute__((packed)) UsbSetupPacket {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
};
static_assert(sizeof(UsbSetupPacket) == 8, "USB setup packet size");

struct __attribute__((packed)) UvcProbeCommit {
    uint16_t bmHint;
    uint8_t  bFormatIndex;
    uint8_t  bFrameIndex;
    uint32_t dwFrameInterval;
    uint16_t wKeyFrameRate;
    uint16_t wPFrameRate;
    uint16_t wCompQuality;
    uint16_t wCompWindowSize;
    uint16_t wDelay;
    uint32_t dwMaxVideoFrameSize;
    uint32_t dwMaxPayloadTransferSize;
    uint32_t dwClockFrequency;
    uint8_t  bmFramingInfo;
    uint8_t  bPreferedVersion;
    uint8_t  bMinVersion;
    uint8_t  bMaxVersion;
};
static_assert(sizeof(UvcProbeCommit) == 34, "UVC 1.1 Probe/Commit struct size");

struct __attribute__((packed)) UvcStillProbeCommit {
    uint8_t  bFormatIndex;
    uint8_t  bFrameIndex;
    uint8_t  bCompressionIndex;
    uint32_t dwMaxVideoFrameSize;
    uint32_t dwMaxPayloadTransferSize;
};
static_assert(sizeof(UvcStillProbeCommit) == 11, "UVC 1.1 Still Probe/Commit struct size");

static constexpr uint8_t kDeviceDescTemplate[18] = {
    18,         // bLength
    0x01,       // bDescriptorType = DEVICE
    0x00, 0x02, // bcdUSB = 2.00
    0xEF,       // bDeviceClass = Misc (IAD)
    0x02,       // bDeviceSubClass = Common
    0x01,       // bDeviceProtocol = IAD
    64,         // bMaxPacketSize0
    0x17, 0x27, // idVendor = 0x2717 (Xiaomi)
    0x51, 0x85, // idProduct (patched per camera slot)
    0x00, 0x01, // bcdDevice = 1.00
    1,          // iManufacturer
    2,          // iProduct
    3,          // iSerialNumber
    1,          // bNumConfigurations
};

static constexpr uint8_t kDeviceQualDesc[10] = {
    10, 0x06, 0x00, 0x02, 0xEF, 0x02, 0x01, 64, 1, 0
};

// Complete UVC 1.1 Bulk-IN Configuration Descriptor template (264 bytes exact).
// CT bmControls (bytes 53..55) are customized per camera slot in buildConfigDesc():
//   - Rear Main:  { 0x2A, 0x02, 0x02 } (AE Mode, Exp Abs, Focus Abs, Zoom Abs, Focus Auto)
//   - Rear Tele:  { 0x2A, 0x00, 0x02 } (AE Mode, Exp Abs, Focus Abs, Focus Auto)
//   - Front / UW: { 0x0A, 0x00, 0x00 } (AE Mode, Exp Abs; fixed focus per MiCode)
// PU bmControls (bytes 65..66) per UVC 1.1 Table 3-8:
//   - { 0x41, 0x16 } = D0 Brightness, D6 WB Temp, D9 Gain, D10 Power Line Freq, D12 WB Temp Auto.
static constexpr uint32_t kConfigDescBytes = 264u;
static constexpr uint32_t kCtBmControlsOffset = 54u;

static constexpr uint8_t kConfigDescTemplate[kConfigDescBytes] = {
    // Configuration Descriptor (9 B): wTotalLength = 264 (0x0108)
    9, 0x02, 0x08, 0x01,
    2, 1, 0, 0x80, 250,

    // Interface Association Descriptor (8 B)
    8, 0x0B, 0, 2, 0x0E, 0x03, 0x00, 2,

    // Interface 0: VideoControl (VC)
    9, 0x04, 0, 0, 1, 0x0E, 0x01, 0x00, 2,
    // Class-specific VC Header (13 B): wTotalLength = 51 (13+18+11+9)
    13, 0x24, 0x01, 0x10, 0x01, 51, 0x00, 0x00, 0x6C, 0xDC, 0x02, 1, 1,
    // Input Terminal: ITT_CAMERA (Unit 1, 18 B; bmControls @ offsets 53..55)
    18, 0x24, 0x02, kEntityCameraTerminal, 0x01, 0x02, 0, 0,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    3, 0x2A, 0x02, 0x02,
    // Processing Unit (Unit 2, 11 B; bmControls @ offsets 65..66)
    11, 0x24, 0x05, kEntityProcessingUnit, kEntityCameraTerminal, 0x00, 0x00,
    2, 0x41, 0x16, 0,
    // Output Terminal: TT_STREAMING (Unit 3, 9 B)
    9, 0x24, 0x03, kEntityOutputTerminal, 0x01, 0x01, 0, kEntityProcessingUnit, 0,
    // Interrupt Endpoint 0x82 (7 B) + Class-specific Interrupt Endpoint (5 B)
    7, 0x05, 0x82, 0x03, 16, 0x00, 8,
    5, 0x25, 0x03, 16, 0x00,

    // Interface 1: VideoStreaming (VS) Bulk-IN
    9, 0x04, 1, 0, 1, 0x0E, 0x02, 0x00, 0,
    // VS Input Header (14 B): wTotalLength = 159 (14+27+34+34+30+14+6), StillMethod=2, TriggerSupport=1
    14, 0x24, 0x01, 1, 0x9F, 0x00, 0x81, 0x00, kEntityOutputTerminal, 0x02, 0x01, 0x00, 1, 0x00,
    // VS Format Uncompressed (27 B): Format 1, 3 Frame Descriptors, YUY2 GUID
    27, 0x24, 0x04, 1, 3,
    0x59, 0x55, 0x59, 0x32, 0x00, 0x00, 0x10, 0x00,
    0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71,
    16, 1, 16, 9, 0x00, 0x00,

    // VS Frame 1 (34 B): 1280x720 YUY2 @ 30fps (333333) & 60fps (166666)
    34, 0x24, 0x05, 1, 0x00,
    0x00, 0x05, 0xD0, 0x02,             // 1280 x 720
    0x00, 0x00, 0x5E, 0x1A,             // dwMinBitRate = 442,368,000
    0x00, 0x00, 0xBC, 0x34,             // dwMaxBitRate = 884,736,000
    0x00, 0x20, 0x1C, 0x00,             // dwMaxVideoFrameBufferSize = 1,843,200
    0x15, 0x16, 0x05, 0x00,             // dwDefaultFrameInterval = 333,333 (30fps)
    2,                                  // 2 discrete intervals
    0x15, 0x16, 0x05, 0x00,             // 30 fps
    0x0A, 0x8B, 0x02, 0x00,             // 60 fps

    // VS Frame 2 (34 B): 1920x1080 YUY2 @ 30fps (333333) & 60fps (166666)
    34, 0x24, 0x05, 2, 0x00,
    0x80, 0x07, 0x38, 0x04,             // 1920 x 1080
    0x00, 0x80, 0x53, 0x3B,             // dwMinBitRate = 995,328,000
    0x00, 0x00, 0xA7, 0x76,             // dwMaxBitRate = 1,990,656,000
    0x00, 0x48, 0x3F, 0x00,             // dwMaxVideoFrameBufferSize = 4,147,200
    0x15, 0x16, 0x05, 0x00,             // dwDefaultFrameInterval = 333,333 (30fps)
    2,                                  // 2 discrete intervals
    0x15, 0x16, 0x05, 0x00,             // 30 fps
    0x0A, 0x8B, 0x02, 0x00,             // 60 fps

    // VS Frame 3 (30 B): 1600x1200 (4:3) YUY2 @ 30fps (333333)
    30, 0x24, 0x05, 3, 0x00,
    0x40, 0x06, 0xB0, 0x04,             // 1600 x 1200
    0x00, 0x80, 0xEE, 0x36,             // dwMinBitRate = 921,600,000
    0x00, 0x80, 0xEE, 0x36,             // dwMaxBitRate = 921,600,000
    0x00, 0x98, 0x3A, 0x00,             // dwMaxVideoFrameBufferSize = 3,840,000
    0x15, 0x16, 0x05, 0x00,             // dwDefaultFrameInterval = 333,333 (30fps)
    1,                                  // 1 discrete interval
    0x15, 0x16, 0x05, 0x00,             // 30 fps

    // VS Still Image Frame (14 B): Method 2 (bEndpointAddress=0), 2 sizes (1600x1200, 1920x1080)
    14, 0x24, 0x03, 0x00, 2,
    0x40, 0x06, 0xB0, 0x04,             // Pattern 1: 1600 x 1200
    0x80, 0x07, 0x38, 0x04,             // Pattern 2: 1920 x 1080
    0,                                  // 0 compression patterns

    // VS Color Matching Descriptor (6 B): BT.709/sRGB primaries & transfer, FCC/BT.601 matrix
    6, 0x24, 0x0D, 1, 1, 4,

    // Bulk-IN Endpoint 0x81 (7 B): 512 B High-Speed max packet
    7, 0x05, 0x81, 0x02, 0x00, 0x02, 0x00,
};

inline bool camSupportsFocus(uint32_t camIdx)
{
    return camIdx == kCamRear || camIdx == kCamRearTele;
}

inline bool camSupportsOpticalZoom(uint32_t camIdx)
{
    return camIdx == kCamRear;
}

inline uint32_t rearSensorForZoom(uint16_t zoom)
{
    if (zoom < kZoomUltraTh) return kCamRearUltra;
    if (zoom >= kZoomTeleTh) return kCamRearTele;
    return kCamRear;
}

inline const FrameSpec &frameSpecForIndex(uint8_t idx)
{
    if (idx == 2u) return kFrameSpecs[1];
    if (idx == 3u) return kFrameSpecs[2];
    return kFrameSpecs[0];
}

inline const FrameSpec &stillSpecForIndex(uint8_t idx)
{
    if (idx == 2u) return kStillSpecs[1];
    return kStillSpecs[0];
}

inline uint32_t buildDeviceDesc(uint32_t camIdx, uint8_t out[18])
{
    memcpy(out, kDeviceDescTemplate, sizeof(kDeviceDescTemplate));
    uint16_t pid = kUsbProductRear;
    if (camIdx == kCamFront)          pid = kUsbProductFront;
    else if (camIdx == kCamRearUltra) pid = kUsbProductUltra;
    else if (camIdx == kCamRearTele)  pid = kUsbProductTele;
    out[10] = static_cast<uint8_t>(pid & 0xffu);
    out[11] = static_cast<uint8_t>(pid >> 8);
    return sizeof(kDeviceDescTemplate);
}

inline uint32_t buildConfigDesc(uint32_t camIdx, uint8_t *out, uint32_t cap)
{
    if (!out || cap < kConfigDescBytes) return 0u;
    memcpy(out, kConfigDescTemplate, kConfigDescBytes);
    if (camIdx == kCamRear) {
        out[kCtBmControlsOffset + 0u] = 0x2Au;
        out[kCtBmControlsOffset + 1u] = 0x02u;
        out[kCtBmControlsOffset + 2u] = 0x02u;
    } else if (camIdx == kCamRearTele) {
        out[kCtBmControlsOffset + 0u] = 0x2Au;
        out[kCtBmControlsOffset + 1u] = 0x00u;
        out[kCtBmControlsOffset + 2u] = 0x02u;
    } else {
        out[kCtBmControlsOffset + 0u] = 0x0Au;
        out[kCtBmControlsOffset + 1u] = 0x00u;
        out[kCtBmControlsOffset + 2u] = 0x00u;
    }
    return kConfigDescBytes;
}

inline uint32_t buildStringDesc(uint8_t idx, uint32_t camIdx, uint8_t *out, uint32_t cap)
{
    if (idx == 0) {
        if (cap < 4) return 0;
        out[0] = 4; out[1] = 0x03; out[2] = 0x09; out[3] = 0x04;
        return 4;
    }
    const char *s = nullptr;
    if (idx == 1) {
        s = "Xiaomi";
    } else if (idx == 2) {
        if (camIdx == kCamFront)          s = "Xiaomi 13 Front Camera";
        else if (camIdx == kCamRearUltra) s = "Xiaomi 13 Ultra Wide Camera";
        else if (camIdx == kCamRearTele)  s = "Xiaomi 13 Telephoto Camera";
        else                              s = "Xiaomi 13 Rear Camera";
    } else if (idx == 3) {
        if (camIdx == kCamFront)          s = "FUXI-OV32C-FRONT";
        else if (camIdx == kCamRearUltra) s = "FUXI-OV13B10-ULTRA";
        else if (camIdx == kCamRearTele)  s = "FUXI-S5K3K1-TELE";
        else                              s = "FUXI-IMX800-REAR";
    } else {
        return 0;
    }

    const size_t len = strlen(s);
    uint32_t total = static_cast<uint32_t>(2 + len * 2);
    if (total > 254u) total = 254u;
    if (total > cap) total = cap;
    if (total < 2u) return 0;
    out[0] = static_cast<uint8_t>(2 + len * 2);
    out[1] = 0x03;
    for (size_t i = 0; i < len && (2 + i * 2 + 1) < total; ++i) {
        out[2 + i * 2]     = static_cast<uint8_t>(s[i]);
        out[2 + i * 2 + 1] = 0;
    }
    return total;
}

inline UvcProbeCommit probeCommitFor(uint8_t frameIdx, uint32_t interval100)
{
    const FrameSpec &fs = frameSpecForIndex(frameIdx);
    const uint32_t interval = (fs.supports60Fps && interval100 > 0u && interval100 <= 220000u)
                                  ? kInterval60Fps : kInterval30Fps;
    UvcProbeCommit p{};
    p.bmHint = 1u;
    p.bFormatIndex = 1u;
    p.bFrameIndex = fs.index;
    p.dwFrameInterval = interval;
    p.wDelay = (interval <= kInterval60Fps) ? 16u : 33u;
    p.dwMaxVideoFrameSize = fs.frameBytes;
    p.dwMaxPayloadTransferSize = kMaxPayloadBytes;
    p.dwClockFrequency = kClockHz;
    p.bmFramingInfo = 0x03u;
    p.bPreferedVersion = 1u;
    p.bMinVersion = 1u;
    p.bMaxVersion = 1u;
    return p;
}

inline UvcProbeCommit defaultProbeCommit()
{
    return probeCommitFor(1u, kInterval30Fps);
}

inline UvcProbeCommit negotiateProbeCommit(const UvcProbeCommit &incoming)
{
    UvcProbeCommit out = probeCommitFor(incoming.bFrameIndex, incoming.dwFrameInterval);
    out.bmHint = incoming.bmHint;
    return out;
}

inline UvcStillProbeCommit stillProbeCommitFor(uint8_t frameIdx)
{
    const FrameSpec &ss = stillSpecForIndex(frameIdx);
    UvcStillProbeCommit p{};
    p.bFormatIndex = 1u;
    p.bFrameIndex = ss.index;
    p.bCompressionIndex = 0u;
    p.dwMaxVideoFrameSize = ss.frameBytes;
    p.dwMaxPayloadTransferSize = kMaxPayloadBytes;
    return p;
}

inline UvcStillProbeCommit defaultStillProbeCommit()
{
    return stillProbeCommitFor(1u);
}

inline uint32_t computeChunkSize(uint32_t frameOff, uint32_t frameBytes, uint32_t reqLen, bool *isEof)
{
    const uint32_t maxChunk = (reqLen > kHeaderBytes) ? (reqLen - kHeaderBytes) : 0u;
    const uint32_t rem = (frameOff < frameBytes) ? (frameBytes - frameOff) : 0u;
    const uint32_t payload = (rem < maxChunk) ? rem : maxChunk;
    if (isEof) *isEof = (frameOff + payload >= frameBytes);
    return payload;
}

inline uint32_t computeChunkSize(uint32_t frameOff, uint32_t reqLen, bool *isEof)
{
    return computeChunkSize(frameOff, kFrameBytes, reqLen, isEof);
}

inline void buildPayloadHeader(uint8_t hdr[12], uint8_t fid, bool isEof, uint32_t framePts,
                               uint16_t sof, bool isStill = false)
{
    hdr[0] = static_cast<uint8_t>(kHeaderBytes);
    hdr[1] = static_cast<uint8_t>((fid & kBfhFid) | kBfhEoh | kBfhPts | kBfhScr |
                                  (isEof ? kBfhEof : 0u) | (isStill ? kBfhSti : 0u));
    memcpy(hdr + 2, &framePts, 4);
    memcpy(hdr + 6, &framePts, 4);
    memcpy(hdr + 10, &sof, 2);
}

} // namespace fuxi_uvc
