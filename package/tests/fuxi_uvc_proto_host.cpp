// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for Xiaomi 13 (fuxi) pure-kernel UVC 1.1 descriptors & protocol.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FuxiUvcProto.h"

namespace {

uint16_t rd16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

void test_descriptors_and_walk()
{
    for (uint32_t cam = 0; cam < fuxi_uvc::kCamCount; ++cam) {
        uint8_t dev[18]{};
        assert(fuxi_uvc::buildDeviceDesc(cam, dev) == 18u);
        assert(dev[0] == 18u && dev[1] == 0x01u);
        const uint16_t pid = rd16(dev + 10);
        if (cam == fuxi_uvc::kCamFront)          assert(pid == fuxi_uvc::kUsbProductFront);
        else if (cam == fuxi_uvc::kCamRear)      assert(pid == fuxi_uvc::kUsbProductRear);
        else if (cam == fuxi_uvc::kCamRearUltra) assert(pid == fuxi_uvc::kUsbProductUltra);
        else                                     assert(pid == fuxi_uvc::kUsbProductTele);

        // String descriptors 0..3
        uint8_t str[128]{};
        assert(fuxi_uvc::buildStringDesc(0, cam, str, sizeof(str)) == 4u);
        assert(fuxi_uvc::buildStringDesc(1, cam, str, sizeof(str)) > 2u);
        assert(fuxi_uvc::buildStringDesc(2, cam, str, sizeof(str)) > 2u);
        assert(fuxi_uvc::buildStringDesc(3, cam, str, sizeof(str)) > 2u);
        assert(fuxi_uvc::buildStringDesc(4, cam, str, sizeof(str)) == 0u);

        // Config descriptor walk: every sub-descriptor length must sum cleanly to wTotalLength.
        uint8_t cfg[320]{};
        const uint32_t total = fuxi_uvc::buildConfigDesc(cam, cfg, sizeof(cfg));
        assert(total == fuxi_uvc::kConfigDescBytes);
        assert(cfg[0] == 9u && cfg[1] == 0x02u);
        assert(rd16(cfg + 2) == total);

        uint32_t off = 0, vcCsBytes = 0, vsCsBytes = 0, frameCount = 0;
        uint16_t vcDeclared = 0, vsDeclared = 0;
        bool sawStill = false, sawColor = false, sawCt = false, sawPu = false;
        int curIface = -1;

        while (off < total) {
            const uint8_t bLen = cfg[off];
            const uint8_t bType = cfg[off + 1];
            assert(bLen >= 2u && off + bLen <= total);
            if (bType == 0x04u) {
                curIface = cfg[off + 2];
            } else if (bType == 0x24u) {
                const uint8_t sub = cfg[off + 2];
                if (curIface == 0) {
                    vcCsBytes += bLen;
                    if (sub == 0x01u) vcDeclared = rd16(cfg + off + 5);
                    if (sub == 0x02u) {
                        sawCt = true;
                        assert(bLen == 18u && cfg[off + 14] == 3u);
                        const uint8_t c0 = cfg[off + 15];
                        const uint8_t c1 = cfg[off + 16];
                        const uint8_t c2 = cfg[off + 17];
                        if (cam == fuxi_uvc::kCamRear) {
                            assert(c0 == 0x2Au && c1 == 0x02u && c2 == 0x02u);
                        } else if (cam == fuxi_uvc::kCamRearTele) {
                            assert(c0 == 0x2Au && c1 == 0x00u && c2 == 0x02u);
                        } else {
                            assert(c0 == 0x0Au && c1 == 0x00u && c2 == 0x00u);
                        }
                    }
                    if (sub == 0x05u) {
                        sawPu = true;
                        // UVC 1.1 Table 3-8: D0 Brightness | D6 WB Temp (0x41),
                        // D9 Gain | D10 Power Line Freq | D12 WB Temp Auto (0x16).
                        assert(bLen == 11u && cfg[off + 7] == 2u);
                        assert(cfg[off + 8] == 0x41u && cfg[off + 9] == 0x16u);
                    }
                } else if (curIface == 1) {
                    vsCsBytes += bLen;
                    if (sub == 0x01u) {
                        vsDeclared = rd16(cfg + off + 4);
                        assert(cfg[off + 9] == 2u);  // Still Capture Method 2
                        assert(cfg[off + 10] == 1u); // Trigger supported
                    } else if (sub == 0x05u) {
                        frameCount++;
                    } else if (sub == 0x03u) {
                        sawStill = true;
                        assert(cfg[off + 4] == 2u); // 2 still sizes (1600x1200, 1920x1080)
                    } else if (sub == 0x0Du) {
                        sawColor = true;
                        assert(cfg[off + 3] == 1u && cfg[off + 4] == 1u && cfg[off + 5] == 4u);
                    }
                }
            }
            off += bLen;
        }
        assert(off == total);
        assert(sawCt && sawPu && sawStill && sawColor);
        assert(vcDeclared == vcCsBytes && vcDeclared == 51u);
        assert(vsDeclared == vsCsBytes && vsDeclared == 159u);
        assert(frameCount == 3u);
    }
}

void test_probe_commit_and_still()
{
    const auto def = fuxi_uvc::defaultProbeCommit();
    assert(def.bFormatIndex == 1u && def.bFrameIndex == 1u);
    assert(def.dwFrameInterval == fuxi_uvc::kInterval30Fps);
    assert(def.dwMaxVideoFrameSize == 1280u * 720u * 2u);

    // Negotiate 1080p @ 60fps
    fuxi_uvc::UvcProbeCommit req = def;
    req.bFrameIndex = 2u;
    req.dwFrameInterval = fuxi_uvc::kInterval60Fps;
    auto got = fuxi_uvc::negotiateProbeCommit(req);
    assert(got.bFrameIndex == 2u);
    assert(got.dwFrameInterval == fuxi_uvc::kInterval60Fps);
    assert(got.dwMaxVideoFrameSize == 1920u * 1080u * 2u);
    assert(got.wDelay == 16u);

    // 4:3 frame 3 only supports 30fps even if 60fps requested
    req.bFrameIndex = 3u;
    req.dwFrameInterval = fuxi_uvc::kInterval60Fps;
    got = fuxi_uvc::negotiateProbeCommit(req);
    assert(got.bFrameIndex == 3u);
    assert(got.dwFrameInterval == fuxi_uvc::kInterval30Fps);
    assert(got.dwMaxVideoFrameSize == 1600u * 1200u * 2u);

    // Invalid frame index falls back cleanly to frame 1 (720p)
    req.bFrameIndex = 99u;
    req.dwFrameInterval = 0u;
    got = fuxi_uvc::negotiateProbeCommit(req);
    assert(got.bFrameIndex == 1u);
    assert(got.dwFrameInterval == fuxi_uvc::kInterval30Fps);

    // Still probe/commit
    const auto st1 = fuxi_uvc::stillProbeCommitFor(1u);
    assert(st1.bFrameIndex == 1u && st1.dwMaxVideoFrameSize == 1600u * 1200u * 2u);
    const auto st2 = fuxi_uvc::stillProbeCommitFor(2u);
    assert(st2.bFrameIndex == 2u && st2.dwMaxVideoFrameSize == 1920u * 1080u * 2u);
}

void test_zoom_chunks_and_headers()
{
    assert(fuxi_uvc::rearSensorForZoom(60u)  == fuxi_uvc::kCamRearUltra);
    assert(fuxi_uvc::rearSensorForZoom(84u)  == fuxi_uvc::kCamRearUltra);
    assert(fuxi_uvc::rearSensorForZoom(85u)  == fuxi_uvc::kCamRear);
    assert(fuxi_uvc::rearSensorForZoom(100u) == fuxi_uvc::kCamRear);
    assert(fuxi_uvc::rearSensorForZoom(249u) == fuxi_uvc::kCamRear);
    assert(fuxi_uvc::rearSensorForZoom(250u) == fuxi_uvc::kCamRearTele);
    assert(fuxi_uvc::rearSensorForZoom(320u) == fuxi_uvc::kCamRearTele);

    // Chunking full 1080p frame across 64 KiB bulk transfers
    const uint32_t fb = 1920u * 1080u * 2u;
    uint32_t off = 0, chunks = 0;
    bool eof = false;
    while (!eof) {
        const uint32_t n = fuxi_uvc::computeChunkSize(off, fb, 65536u, &eof);
        assert(n > 0u && n <= 65536u - fuxi_uvc::kHeaderBytes);
        off += n;
        chunks++;
    }
    assert(off == fb && chunks > 60u);

    // Still image header sets BFH_STI (0x20) + BFH_EOF (0x02)
    uint8_t hdr[12]{};
    fuxi_uvc::buildPayloadHeader(hdr, 1u, true, 0x12345678u, 0x0555u, true);
    assert(hdr[0] == 12u);
    assert((hdr[1] & fuxi_uvc::kBfhSti) != 0u);
    assert((hdr[1] & fuxi_uvc::kBfhEof) != 0u);
    assert((hdr[1] & fuxi_uvc::kBfhFid) == 1u);
}

} // namespace

int main()
{
    test_descriptors_and_walk();
    test_probe_commit_and_still();
    test_zoom_chunks_and_headers();
    printf("PASS fuxi_uvc_proto_host\n");
    return 0;
}
