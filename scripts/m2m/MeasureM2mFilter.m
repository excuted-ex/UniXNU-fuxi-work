// SPDX-License-Identifier: MIT
// Measures the default filter of the M2M scaler in the Mac this runs on and prints package/M2mFilter.h.
//   clang -fobjc-arc -o measure scripts/m2m/MeasureM2mFilter.m -framework Foundation -framework CoreVideo -framework IOSurface -framework Accelerate
//   ./measure > package/M2mFilter.h
// A row of random 16-bit samples is scaled for each ratio class; every output sample is a sum of 9 source samples at a known position (M2mPlan.h),
// so the coefficients of each phase are the least-squares solution of its samples. The ratios are multiples of 1/64, so that no position
// lies on the border of two phases.
#define ACCELERATE_NEW_LAPACK
#import <Accelerate/Accelerate.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <dlfcn.h>
enum {Unit = 128, Height = 16, Taps = 9, Phases = 32};
typedef struct {uint64_t sx, sy, sw, sh; uint32_t dx, dy, dw, dh;} Rects;
static IOSurfaceRef surface(int w)
{
    CVPixelBufferRef p = NULL;
    CVPixelBufferCreate(NULL, w, Height, 'L016', (__bridge CFDictionaryRef)@{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &p);
    return p ? CVPixelBufferGetIOSurface(p) : NULL;
}
int main(void)
{
    void *lib = dlopen("/System/Library/PrivateFrameworks/IOSurfaceAccelerator.framework/IOSurfaceAccelerator", RTLD_LAZY);
    IOReturn (*create)(CFAllocatorRef, CFDictionaryRef, void **) = dlsym(lib, "IOSurfaceAcceleratorCreate");
    IOReturn (*transform)(void *, IOSurfaceRef, IOSurfaceRef, CFDictionaryRef, Rects *, void *, void *, void *) = dlsym(lib, "IOSurfaceAcceleratorTransformSurface");
    void *scaler = NULL;
    if (!create || !transform || create(NULL, NULL, &scaler)) return 1;
    // Source elements per 64 output elements by class: enlarging, then destination / source from 7/8, 6/8 ... 2/8 up to the next one.
    static const int steps[7] = {59, 70, 82, 94, 122, 150, 214};
    printf("/* SPDX-License-Identifier: MIT */\n/* The default filter of Apple's M2M scaler, measured by scripts/m2m/MeasureM2mFilter.m: by class (enlarging, then 7/8 to 2/8), phase 0..16 and\n"
           " * tap, 4.12. Phases 17..31 are phases 15..1 with the taps reversed. Both axes and all planes use it. */\n#ifndef M2M_FILTER_H\n#define M2M_FILTER_H\n#include <stdint.h>\n"
           "enum {M2mFilterClasses = 7, M2mFilterTaps = 9, M2mFilterPhases = 17};\nM2M_RO static const int16_t m2m_filter[M2mFilterClasses][M2mFilterPhases][M2mFilterTaps] = {\n");
    for (int k = 0; k < 7; ++k) {
        static double ata[Phases][Taps * Taps], atb[Phases][Taps];
        memset(ata, 0, sizeof ata); memset(atb, 0, sizeof atb);
        const int n = 32 * Unit, Width = steps[k] * Unit / 2;
        const double step = steps[k] / 2.0;
        int worst = 0;
        for (int seed = 0; seed < 8; ++seed) {
            IOSurfaceRef s = surface(Width), d = surface(n);
            if (!s || !d) return 2;
            IOSurfaceLock(s, 0, NULL);
            uint16_t *in = IOSurfaceGetBaseAddress(s);
            srandom(seed + 1);
            for (int x = 0; x < Width; ++x) in[x] = 16384 + random() % 32768;
            for (int y = 1; y < Height; ++y) memcpy((char *)in + y * IOSurfaceGetBytesPerRow(s), in, Width * 2);
            IOSurfaceUnlock(s, 0, NULL);
            Rects r = {0, 0, (uint64_t)Width << 16, (uint64_t)Height << 16, 0, 0, n, Height};
            if (transform(scaler, s, d, (__bridge CFDictionaryRef)@{}, &r, NULL, NULL, NULL)) return 3;
            IOSurfaceLock(d, kIOSurfaceLockReadOnly, NULL);
            const uint16_t *out = (const uint16_t *)((char *)IOSurfaceGetBaseAddress(d) + 8 * IOSurfaceGetBytesPerRow(d));
            for (int x = 32; x < n - 64; ++x) {
                const int q = (int)floor((k ? x * step : (x + 0.5) * step - 16) + 0.5), centre = (q + 16) >> 5, phase = q & 31;
                for (int i = 0; i < Taps; ++i) {
                    const double a = in[centre - 4 + i];
                    atb[phase][i] += a * out[x];
                    for (int j = 0; j < Taps; ++j) ata[phase][i * Taps + j] += a * in[centre - 4 + j];
                }
            }
            IOSurfaceUnlock(d, kIOSurfaceLockReadOnly, NULL);
        }
        printf("    {\n");
        for (int p = 0; p <= 16; ++p) {
            __LAPACK_int size = Taps, one = 1, info = 0;
            char upper = 'U';
            dposv_(&upper, &size, &one, ata[p], &size, atb[p], &size, &info);
            int sum = 0;
            printf("        {");
            for (int i = 0; i < Taps; ++i) {const double c = atb[p][i] * 4096; sum += (int)lround(c); printf("%ld%s", lround(c), i + 1 < Taps ? ", " : "},\n"); worst = fmax(worst, 1000 * fabs(c - round(c)));}
            if (info || sum != 4096) fprintf(stderr, "class %d phase %d: status %d, sum %d\n", k, p, (int)info, sum);
        }
        fprintf(stderr, "class %d: largest distance to a whole coefficient %.3f\n", k, worst / 1000.0);
        printf("    },\n");
    }
    printf("};\n#endif\n");
    return 0;
}
