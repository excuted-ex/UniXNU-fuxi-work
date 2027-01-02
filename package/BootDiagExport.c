// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi) diagnostic and UBWC scanout sysctl exports (aligned with UniXNU-sheng).
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include "SystemCache.h"

#define BDE_DC __attribute__((section("__DATA_CONST,__const")))

SYSCTL_DECL(_hw);
SYSCTL_DECL(_kern);

extern volatile int32_t native_dpu9_ubwc_mode __attribute__((weak_import));
extern bool native_dpu_ubwc_ready(void) __attribute__((weak_import));
extern bool fuxi_board_clock_monotonic_active(void) __attribute__((weak_import));
extern int fuxi_board_clock_monotonic_usecs(uint64_t sample[2]) __attribute__((weak_import));
extern int boot_reset_bootloader(char *text, unsigned cap) __attribute__((weak_import));
extern int boot_reset_mark_bootloader(char *text, unsigned cap) __attribute__((weak_import));
extern char fuxi_ufs_prev_summary[3072] __attribute__((weak_import));
extern volatile int native_touch_rate_req __attribute__((weak_import));
extern volatile int native_touch_rate_state[3] __attribute__((weak_import));
extern unsigned fuxi_frames_row(unsigned window_ms, char *out, unsigned cap) __attribute__((weak_import));
extern unsigned fuxi_late_row(unsigned window_ms, char *out, unsigned cap) __attribute__((weak_import));
extern unsigned fuxi_touch_lag_row(char *out, unsigned cap) __attribute__((weak_import));
extern unsigned fuxi_stall_row(char *out, unsigned cap) __attribute__((weak_import));
extern int fuxi_stall_set(int on) __attribute__((weak_import));
extern unsigned fuxi_wakes_row(char *out, unsigned cap) __attribute__((weak_import));
extern volatile int native_touch_play[5] __attribute__((weak_import));
extern volatile uint32_t native_touch_play_seq __attribute__((weak_import));
/* TMP_CAMDBG */
extern int qcom_camera_dbg_cmd(const char *cmd, char *out, uint32_t cap) __attribute__((weak_import));

static int unixnu_require_root(const struct sysctl_req *req) {
    if (!req->newptr) return 0;
    return kauth_cred_getuid(kauth_cred_get()) == 0 ? 0 : EPERM;
}

static int unixnu_dpu_ubwc_scanout SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const bool ready = &native_dpu_ubwc_ready && native_dpu_ubwc_ready();
    int value = (ready && &native_dpu9_ubwc_mode)
        ? (int)__atomic_load_n(&native_dpu9_ubwc_mode, __ATOMIC_ACQUIRE)
        : 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (value < 0 || value > 2) return EINVAL;
    if (value && !ready) return ENOTSUP;
    if (!&native_dpu9_ubwc_mode) return ENOTSUP;
    __atomic_store_n(&native_dpu9_ubwc_mode, (int32_t)value, __ATOMIC_RELEASE);
    return 0;
}

static const char d_dpu_ubwc_scanout[] BDE_DC =
    "Enable DPU UBWC 4.0 direct scanout (0=off, 1=apps, 2=all)";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_dpu_ubwc_scanout, "I", d_dpu_ubwc_scanout);

static int unixnu_console_log SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!req->newptr) return 0;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char buf[768];
    size_t len = req->newlen;
    if (len == 0) return 0;
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    const int error = SYSCTL_IN(req, buf, len);
    if (error) return error;
    buf[len] = '\0';
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    if (len > 0) printf("%s\n", buf);
    return 0;
}

static const char d_console_log[] BDE_DC =
    "Append root diagnostic line to kernel msgbuf";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_console_log,
            CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0,
            unixnu_console_log, "A", d_console_log);

// Touch controller report rate byte (patches/drivers/fuxi-fts-touch-report-rate.patch): reads the byte last sent, -1 for none; a write
// from root is sent by the touch thread within half a second. 0 returns the controller to its normal rate.
static int fuxi_sysctl_touch_rate SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&native_touch_rate_req || !&native_touch_rate_state) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = native_touch_rate_state[0];
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 255) return EINVAL;
    native_touch_rate_req = value;
    return 0;
}
static const char d_touch_rate[] BDE_DC = "Touch controller report rate byte (-1: never sent)";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_touch_rate,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_touch_rate, "I", d_touch_rate);

// While a camera streams and nobody touches the phone, every n-th vblank shows a frame (PresentHold.h). 1 = every one.
extern volatile unsigned fuxi_camera_vsync_div __attribute__((weak_import));
static int fuxi_sysctl_camera_vsync SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_camera_vsync_div) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = (int)fuxi_camera_vsync_div;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 1 || value > 4) return EINVAL;
    fuxi_camera_vsync_div = (unsigned)value;
    return 0;
}
static const char d_camera_vsync[] BDE_DC = "Show a frame at every n-th vblank while a camera streams without input";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_camera_vsync,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_camera_vsync, "I", d_camera_vsync);

// The same for any picture 4 s after the last input. 1 = every vblank.
extern volatile unsigned fuxi_rest_vsync_div __attribute__((weak_import));
static int fuxi_sysctl_rest_vsync SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_rest_vsync_div) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = (int)fuxi_rest_vsync_div;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 1 || value > 4) return EINVAL;
    fuxi_rest_vsync_div = (unsigned)value;
    return 0;
}
static const char d_rest_vsync[] BDE_DC = "Show a frame at every n-th vblank 4 s after the last input";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_rest_vsync, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_rest_vsync, "I", d_rest_vsync);

extern uint32_t qcom_qsh_sensors_status_text(char *out, uint32_t capacity) __attribute__((weak_import)); // QcomQshSensors
static int fuxi_sysctl_sensors SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&qcom_qsh_sensors_status_text) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char out[640];
    const uint32_t n = qcom_qsh_sensors_status_text(out, sizeof(out));
    return n ? SYSCTL_OUT(req, out, (size_t)n + 1) : ENOENT;
}
static const char d_sensors[] BDE_DC = "Sensor hub: demand in us / stream / Hz / events of each sensor";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_sensors, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_sensors, "A", d_sensors);

// Runs the phone from its battery with the cable in, so that its real draw can be measured (UniXNU-fuxi 0525594).
extern volatile uint64_t fuxi_usb_pause_until __attribute__((weak_import));   // ShengBattery.cpp
static int fuxi_sysctl_usb_pause SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_usb_pause_until) return ENOENT;
    const uint64_t now = mach_continuous_time(), until = fuxi_usb_pause_until;
    uint64_t ns = 0;
    if (until > now) absolutetime_to_nanoseconds(until - now, &ns);
    int seconds = (int)(ns / 1000000000ull);
    const int error = sysctl_handle_int(oidp, &seconds, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (seconds < 0 || seconds > 3600) return EINVAL;
    uint64_t span = 0;
    nanoseconds_to_absolutetime((uint64_t)seconds * 1000000000ull, &span);
    fuxi_usb_pause_until = seconds ? now + span : 1;
    return 0;
}
static const char d_usb_pause[] BDE_DC = "Seconds to run on the battery with the cable in, at most 3600; ends at 30 %";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_usb_pause, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_usb_pause, "I", d_usb_pause);

// 1 = keep the first frame of a movement for one more vblank, so that later frames have one period in reserve (PresentHold.h).
extern volatile unsigned fuxi_present_hold_on __attribute__((weak_import));
extern volatile unsigned fuxi_present_holds __attribute__((weak_import));
// kern.fuxi_call_mute: 1 mutes the microphone of a phone call, 0 opens it. Reads back the last value written.
extern int fuxi_audio_call_mute(int muted) __attribute__((weak_import));
static int g_call_mute;
static int fuxi_sysctl_call_mute SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    int v = g_call_mute;
    const int error = sysctl_handle_int(oidp, &v, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!&fuxi_audio_call_mute) return ENOENT;
    if (fuxi_audio_call_mute(v != 0) != 0) return EBUSY;
    g_call_mute = v != 0;
    return 0;
}
static const char d_call_mute[] BDE_DC = "microphone of a phone call muted";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_call_mute, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_call_mute, "I", d_call_mute);

// kern.fuxi_call_mics: 0 leaves the microphones of a call unconnected from the next call on (AudioProbe.cpp).
extern volatile unsigned fuxi_call_mics __attribute__((weak_import));
static int fuxi_sysctl_call_mics SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_call_mics) return ENOENT;
    int v = (int)fuxi_call_mics;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &v, 0, req);
    if (error || !req->newptr) return error;
    if (v < 0 || v > 1) return EINVAL;
    fuxi_call_mics = (unsigned)v;
    return 0;
}
static const char d_call_mics[] BDE_DC = "microphones of a phone call connected";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_call_mics, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_call_mics, "I", d_call_mics);

// kern.fuxi_adsp: the state of the sound processor and the reason of its crash (AdspProbe.cpp).
extern volatile int32_t native_adsp_stats[16] __attribute__((weak_import));
extern char native_adsp_text[96] __attribute__((weak_import));
static int fuxi_sysctl_adsp SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_adsp_stats || !&native_adsp_text) return ENOENT;
    char out[192];
    const int n = snprintf(out, sizeof out, "stage=%d error=%d smp2p=%#x/%d messages=%d/%d text=%.95s", native_adsp_stats[0], native_adsp_stats[1],
                           (unsigned)native_adsp_stats[4], native_adsp_stats[3], native_adsp_stats[9], native_adsp_stats[10], native_adsp_text);
    return SYSCTL_OUT(req, out, (size_t)n + 1);
}
static const char d_adsp[] BDE_DC = "sound processor: stage, error, state bits, messages in and out, crash reason";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_adsp, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_adsp, "A", d_adsp);

// kern.fuxi_ios_data: who carries mobile data, the modem driver or iOS itself (QcomSdx70Baseband, MarbleNativeData.h).
extern volatile uint32_t native_xigua_native_data[8] __attribute__((weak_import));
static int fuxi_sysctl_ios_data SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_xigua_native_data) return ENOENT;
    const volatile uint32_t *d = native_xigua_native_data;
    char out[128];
    const int n = snprintf(out, sizeof out, "on=%u owner=%s starts=%u refused=%u error=%#x given=%u taken=%u", d[0], d[1] ? "ios" : "driver",
                           d[2], d[3], d[4], d[5], d[6]);
    return SYSCTL_OUT(req, out, (size_t)n + 1);
}
static const char d_ios_data[] BDE_DC = "mobile data: owner, connections iOS asked for, refused ones, changes of owner";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_ios_data, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_ios_data, "A", d_ios_data);

static int fuxi_sysctl_present_hold SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_present_hold_on) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = (int)fuxi_present_hold_on;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1) return EINVAL;
    fuxi_present_hold_on = (unsigned)value;
    return 0;
}
static const char d_present_hold[] BDE_DC = "Keep the first frame of a movement for one more vblank";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_present_hold,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_present_hold, "I", d_present_hold);
static int fuxi_sysctl_present_holds SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_present_holds) return ENOENT;
    int value = (int)fuxi_present_holds;
    return sysctl_handle_int(oidp, &value, 0, req);
}
static const char d_present_holds[] BDE_DC = "Frames kept for one more vblank";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_present_holds,
            CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_present_holds, "I", d_present_holds);

// When a finished frame is shown (NativeLegacyDisplay.cpp, boot argument gop-timed-present): 0 at once, 1 at the time CoreAnimation asked for
// unless that lies just short of one refresh later, 2 always at that time. kern.fuxi_frame_log holds the last 1024 frames.
extern volatile uint32_t native_legacy_timed_present __attribute__((weak_import));
extern volatile uint64_t native_legacy_frame_log[1024][3] __attribute__((weak_import));
static int fuxi_sysctl_timed_present SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&native_legacy_timed_present) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = (int)native_legacy_timed_present;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    native_legacy_timed_present = (uint32_t)value;
    return 0;
}
static const char d_timed_present[] BDE_DC = "Show a frame at the time CoreAnimation asked for: 0 at once, 1 mostly, 2 always";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_timed_present, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_timed_present, "I", d_timed_present);
static int fuxi_sysctl_frame_log SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_legacy_frame_log) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    return SYSCTL_OUT(req, (const void *)(uintptr_t)native_legacy_frame_log, sizeof(native_legacy_frame_log));
}
static const char d_frame_log[] BDE_DC = "The last 1024 frames: accepted, requested and shown time in 24 MHz ticks";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_frame_log, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_frame_log, "S", d_frame_log);

// Speeds under a touch, for comparisons without a reboot. fuxi_cpu_ui: decimal TTAABB (SHENG_UI_FLOORS_DEFAULT in
// ThermalPolicy.h). fuxi_gpu_touch: the lowest GPU level while a finger is down or was just now, 0 = always the top one.
extern volatile unsigned fuxi_cpu_ui_floors __attribute__((weak_import));
extern volatile unsigned fuxi_gpu_touch_level __attribute__((weak_import));
static int fuxi_sysctl_touch_speed SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    volatile unsigned *const at = arg2 ? &fuxi_gpu_touch_level : &fuxi_cpu_ui_floors;
    if (!at) return ENOENT;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    int value = (int)*at;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (arg2 ? value < 0 || value > 8 : value < 10000 || value > 999999) return EINVAL;
    *at = (unsigned)value;
    return 0;
}
static const char d_cpu_ui[] BDE_DC = "Gold and Prime floors under touch and framing, TTAABB";
static const char d_gpu_touch[] BDE_DC = "Lowest GPU level under a touch, 0 = top";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_cpu_ui, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_touch_speed, "I", d_cpu_ui);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_gpu_touch, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, fuxi_sysctl_touch_speed, "I", d_gpu_touch);

// CPU limits by case temperature (ThermalSkin.h), for comparisons without a reboot: 0 = none, 1 = the stock camera scene while
// the camera is on, 2 = the stock normal scene as well. fuxi_skin_mc is the temperature in millidegrees C.
extern volatile unsigned fuxi_skin_mode __attribute__((weak_import));
extern volatile int32_t native_fuxi_skin_mc __attribute__((weak_import));
static int fuxi_sysctl_skin SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if (!&fuxi_skin_mode || !&native_fuxi_skin_mc) return ENOENT;
    int value = arg2 ? (int)native_fuxi_skin_mc : (int)fuxi_skin_mode;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr || arg2) return error;
    if (value < 0 || value > 2) return EINVAL;
    fuxi_skin_mode = (unsigned)value;
    return 0;
}
static const char d_skin[] BDE_DC = "CPU limits by case temperature: 0 none, 1 camera, 2 always";
static const char d_skin_mc[] BDE_DC = "Case temperature in millidegrees C";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_skin, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_skin, "I", d_skin);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_skin_mc, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 1, fuxi_sysctl_skin, "I", d_skin_mc);

// The CPUs' power (PowerBudget.h): a budget in mW, 0 = off, and the estimate with the voltage table.
extern volatile unsigned fuxi_power_budget_mw __attribute__((weak_import));
extern int fuxi_power_text(char *text, unsigned size) __attribute__((weak_import));
static int fuxi_sysctl_power_budget SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_power_budget_mw) return ENOENT;
    int value = (int)fuxi_power_budget_mw;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 20000) return EINVAL;
    fuxi_power_budget_mw = (unsigned)value;
    return 0;
}
static const char d_power_budget[] BDE_DC = "Budget for the CPUs' estimated power in mW";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_power_budget, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_power_budget, "I", d_power_budget);
static int fuxi_sysctl_power_stat SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!fuxi_power_text) return ENOENT;
    char text[1024];
    const int n = fuxi_power_text(text, sizeof(text));
    if (n <= 0) return EIO;
    return SYSCTL_OUT(req, text, (size_t)(n < (int)sizeof(text) ? n : (int)sizeof(text) - 1) + 1);
}
static const char d_power_stat[] BDE_DC = "The CPUs' estimated power and voltage table";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_power_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_power_stat, "A", d_power_stat);

// The stock CPU speeds while the camera is on (CameraClock.h): 0 = off, 1 = on, 2 = also the bursts of opening and lens changes.
extern volatile unsigned fuxi_cpu_camera __attribute__((weak_import));
static int fuxi_sysctl_cpu_camera SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_cpu_camera) return ENOENT;
    int value = (int)fuxi_cpu_camera;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    fuxi_cpu_camera = (unsigned)value;
    return 0;
}
static const char d_cpu_camera[] BDE_DC = "Stock CPU speeds while the camera is on";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_cpu_camera, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_cpu_camera, "I", d_cpu_camera);

// The stock CPU speeds for the whole system (CpuFreqProbe.cpp): 1.25 times the demand, no frequency held high for a touch or a frame.
extern volatile unsigned fuxi_cpu_rule __attribute__((weak_import));
static int fuxi_sysctl_cpu_rule SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_cpu_rule) return ENOENT;
    int value = (int)fuxi_cpu_rule;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1) return EINVAL;
    fuxi_cpu_rule = (unsigned)value;
    return 0;
}
static const char d_cpu_rule[] BDE_DC = "Stock CPU speeds all the time";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_cpu_rule, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_cpu_rule, "I", d_cpu_rule);

// The GPU driver's cache cleaning of the surfaces it imports (Adreno740 NativeAdrenoVm.h). fuxi_cache_skip = 1 leaves it out for surfaces
// that only a device wrote since the last one (the camera's); 0 cleans them and counts. fuxi_cache_stat: all cleaning (time base ticks, MiB,
// longest, passes), then cleanings:MiB of imports by reason: no tag, first, changed by the CPU, same content, changed by a device.
extern volatile uint32_t native_adreno_device_skip __attribute__((weak_import));
extern volatile uint64_t native_adreno_clean_reasons[5][2] __attribute__((weak_import));
extern volatile uint64_t native_adreno_cache_stats[5] __attribute__((weak_import));
static int fuxi_sysctl_cache_skip SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&native_adreno_device_skip) return ENOENT;
    int value = (int)native_adreno_device_skip;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1) return EINVAL;
    native_adreno_device_skip = (uint32_t)value;
    return 0;
}
static int fuxi_sysctl_cache_stat SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_adreno_clean_reasons || !&native_adreno_cache_stats) return ENOENT;
    char row[256];
    const volatile uint64_t *const c = native_adreno_cache_stats;
    int n = snprintf(row, sizeof(row), "all %llu:%llu:%llu:%llu", c[0], c[1] >> 20, c[2], c[3]);
    static const char names[5][8] BDE_DC = {"notag", "first", "cpu", "same", "device"};
    for (unsigned i = 0; i < 5 && n > 0 && n < (int)sizeof(row); ++i)
        n += snprintf(row + n, sizeof(row) - (size_t)n, " %s %llu:%llu", names[i], native_adreno_clean_reasons[i][0], native_adreno_clean_reasons[i][1] >> 10);
    return SYSCTL_OUT(req, row, (size_t)(n < (int)sizeof(row) ? n : (int)sizeof(row) - 1) + 1u);
}
static const char d_cache_skip[] BDE_DC = "No cache cleaning for surfaces only a device wrote";
static const char d_cache_stat[] BDE_DC = "Cache cleaning by the GPU driver";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_cache_skip, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_cache_skip, "I", d_cache_skip);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_cache_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_cache_stat, "A", d_cache_stat);

// Light work on the small cores (thread_group.c, boot argument edge-small-rule): 0 = off, 1 = default and user-initiated threads,
// 2 = also the higher ones of groups that are neither an application nor critical. The second value counts groups there, their load and moves.
extern int sheng_small_rule __attribute__((weak_import));
extern uint32_t sheng_small_stat[4] __attribute__((weak_import));
static int fuxi_sysctl_small_rule SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&sheng_small_rule) return ENOENT;
    int value = sheng_small_rule;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    __atomic_store_n(&sheng_small_rule, value, __ATOMIC_RELEASE);
    return 0;
}
static int fuxi_sysctl_small_stat SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&sheng_small_stat) return ENOENT;
    char row[64];
    const int n = snprintf(row, sizeof(row), "on=%u load=%u in=%u out=%u", sheng_small_stat[0], sheng_small_stat[1], sheng_small_stat[2], sheng_small_stat[3]);
    return SYSCTL_OUT(req, row, (size_t)n + 1u);
}
static const char d_small_rule[] BDE_DC = "Light work on the small cores: 0 off, 1 default threads, 2 also system threads";
static const char d_small_stat[] BDE_DC = "Groups on the small cores, their load, moves in and out";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_small_rule, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_small_rule, "I", d_small_rule);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_small_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_small_stat, "A", d_small_stat);

// Flips by the number of display planes they showed (GopFramebuffer): with one plane the GPU has put the whole frame together.
extern volatile uint32_t native_legacy_layer_flips[5] __attribute__((weak_import));
extern volatile uint32_t native_legacy_layers_asked[5][2] __attribute__((weak_import)), native_legacy_layers_refusal __attribute__((weak_import));
extern volatile uint32_t native_legacy_layers_last[12] __attribute__((weak_import));
static int fuxi_sysctl_layers SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_legacy_layer_flips) return ENOENT;
    char row[384];
    const volatile uint32_t *const f = native_legacy_layer_flips;
    int n = snprintf(row, sizeof(row), "0:%u 1:%u 2:%u 3:%u 4:%u", f[0], f[1], f[2], f[3], f[4]);
    if (&native_legacy_layers_asked && &native_legacy_layers_refusal) {
        n += snprintf(row + n, sizeof(row) - (size_t)n, " asked/refused");
        for (unsigned i = 0; i < 5; ++i)
            n += snprintf(row + n, sizeof(row) - (size_t)n, " %u=%u/%u", i, native_legacy_layers_asked[i][0] + native_legacy_layers_asked[i][1],
                          native_legacy_layers_asked[i][1]);
        n += snprintf(row + n, sizeof(row) - (size_t)n, " last=%u,%u", native_legacy_layers_refusal >> 8, native_legacy_layers_refusal & 255u);
    }
    // Of the last frame with more than one surface: the masks, the layers with a surface and the first eight rectangle words.
    if (&native_legacy_layers_last && native_legacy_layers_last[3]) {
        n += snprintf(row + n, sizeof(row) - (size_t)n, " many=%x", native_legacy_layers_last[3]);
        for (unsigned i = 0; i < 12; ++i)
            if (i != 3) n += snprintf(row + n, sizeof(row) - (size_t)n, "%c%x", i ? ',' : ':', native_legacy_layers_last[i]);
    }
    return SYSCTL_OUT(req, row, (size_t)n + 1u);
}
static const char d_layers[] BDE_DC = "Flips by number of display planes; layers QuartzCore asked for and refusals (layers, reason)";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_layers, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_layers, "A", d_layers);

// Idle cores, live: which idle state ArmCpu uses (ArmCpuPsciIdle.h: 0 = WFI, 1..5) and which cores stay parked while the panel is off
// (CpuFreqSnapshot.h: 0 = none, 1 = only the small cores work, 2 = only the boot core works).
extern int armcpu_psci_idle_control(int set, int value) __attribute__((weak_import));
extern int sheng_cpufreq_panel_off_park_control(int set, int value) __attribute__((weak_import));
static int fuxi_sysctl_idle_control SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    int (*const control)(int, int) = arg2 ? sheng_cpufreq_panel_off_park_control : armcpu_psci_idle_control;
    if (!control) return ENOENT;
    int value = control(0, 0);
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    return control(1, value) ? EINVAL : 0;
}
static const char d_psci_idle[] BDE_DC = "Idle state of the cores: 0 WFI, 1 power-down with the panel off, 2 also with it on, 3 one core, 4 parked cores, 5 the stock selection";
static const char d_panel_park[] BDE_DC = "Cores parked while the panel is off: 0 none, 1 all but the small ones, 2 all but the boot core";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_psci_idle, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_idle_control, "I", d_psci_idle);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_panel_park, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, fuxi_sysctl_idle_control, "I", d_panel_park);

// INTF_1 TEAR_AUTOREFRESH, read only: with bit 31 the display hardware sends a frame every low-16-bits-th panel period, asked or not.
// The display clocks are never gated on this board (sheng_display_standby_* only sends the panel its commands), so the read is safe.
// The counters are those of patches/drivers/qcom-display-send-once.patch: frames started, sent, left to the interrupt, started after a timeout.
extern volatile uint32_t native_dpu9_tx[5] __attribute__((weak_import));
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
static int fuxi_sysctl_autorefresh SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    static vm_offset_t intf1;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!intf1) intf1 = ml_io_map(0x0ae36000, 0x1000);
    if (!intf1) return ENOMEM;
    const uint32_t v = *(volatile uint32_t *)(intf1 + 0x2b4);
    char row[160];
    int n = snprintf(row, sizeof(row), "0x%08x on=%u every=%u", v, v >> 31, v & 0xffffu);
    if (&native_dpu9_tx)
        n += snprintf(row + n, sizeof(row) - (size_t)n, " started=%u sent=%u queued=%u timeout=%u once=%u", native_dpu9_tx[0], native_dpu9_tx[1],
                      native_dpu9_tx[2], native_dpu9_tx[3], native_dpu9_tx[4]);
    return SYSCTL_OUT(req, row, (size_t)n + 1u);
}
static const char d_autorefresh[] BDE_DC = "INTF_1 automatic refresh register";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_autorefresh, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_autorefresh, "A", d_autorefresh);

// kern.fuxi_system_cache (SystemCache.h): the slices of the chip's shared cache. Root writes an int: 0 puts the slices this turned on back
// off, 1 turns on the processors' slice, 2 the five that Linux turns on at every start, 0x100 and above reads the one register of bank 0 at
// this offset. A read only tells the results and touches no register: on latch97 it went through all 32 slices and the chip reset at once,
// three times out of three. Which register does that is not known; find out with single ones before writing 1 or 2.
static vm_offset_t bde_sc_window[5];
static uint32_t bde_sc_on;                      // bit n: fuxi_sc_slices[n] was turned on here
static int bde_sc_result[FUXI_SC_SLICES];
static uint32_t bde_sc_probe[2];                // the last register read alone: offset, value
static uint32_t bde_sc_read(void *cookie, unsigned window, uint32_t offset) {
#pragma unused(cookie)
    return *(volatile uint32_t *)(bde_sc_window[window] + offset);
}
static void bde_sc_write(void *cookie, uint32_t offset, uint32_t value) {
#pragma unused(cookie)
    *(volatile uint32_t *)(bde_sc_window[FUXI_SC_BROADCAST] + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static void bde_sc_delay(void *cookie, unsigned us) {
#pragma unused(cookie)
    IODelay(us);
}
static int fuxi_sysctl_system_cache SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    static IOLock *lock;
    const FuxiScIo io = { NULL, bde_sc_read, bde_sc_write, bde_sc_delay };
    int want = -1;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!lock) {
        IOLock *l = IOLockAlloc();
        if (!l) return ENOMEM;
        if (!OSCompareAndSwapPtr(NULL, l, &lock)) IOLockFree(l);
    }
    if (req->newptr) {
        if (req->newlen != sizeof(want)) return EINVAL;
        const int error = SYSCTL_IN(req, &want, sizeof(want));
        if (error) return error;
        if (want < 0 || want >= (int)FUXI_SC_WINDOW || (want > 2 && (want < 0x100 || (want & 3)))) return EINVAL;
    }
    IOLockLock(lock);
    for (unsigned w = 0; want >= 0 && w < 5; w++) {
        if (!bde_sc_window[w]) bde_sc_window[w] = ml_io_map(FUXI_SC_BASE + w * FUXI_SC_BANK_STRIDE, FUXI_SC_WINDOW);
        if (!bde_sc_window[w]) {
            IOLockUnlock(lock);
            return ENOMEM;
        }
    }
    if (want >= 0x100) {
        bde_sc_probe[0] = (uint32_t)want;
        bde_sc_probe[1] = bde_sc_read(NULL, 0, (uint32_t)want);
    }
    for (unsigned i = 0; want >= 0 && want <= 2 && i < FUXI_SC_SLICES; i++) {
        const bool on = want == 2 || (want == 1 && i == 0), ours = (bde_sc_on >> i) & 1u;
        if (on == ours) continue;
        bde_sc_result[i] = fuxi_sc_set(&io, &fuxi_sc_slices[i], on);
        if (bde_sc_result[i] == FUXI_SC_OK) bde_sc_on ^= 1u << i;
    }
    char row[128];
    const int n = snprintf(row, sizeof(row), "ours=%#x last=%d,%d,%d,%d,%d reg=%#x:%#x", bde_sc_on, bde_sc_result[0], bde_sc_result[1],
                           bde_sc_result[2], bde_sc_result[3], bde_sc_result[4], bde_sc_probe[0], bde_sc_probe[1]);
    IOLockUnlock(lock);
    return SYSCTL_OUT(req, row, (size_t)n + 1u);
}
static const char d_system_cache[] BDE_DC = "Shared system cache: 0 as the boot loader left it, 1 with the processors' slice, 2 with the slices of Linux";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_system_cache, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_system_cache, "A", d_system_cache);

// kern.fuxi_gpu_governor (GpuPowerProbe.cpp): 0 = the rules of GpuDcvsPolicy.h with the top level under a touch, 1 = the governor of Linux's
// msm driver with a boost only for a frame that is late (kern.fuxi_gpu_late counts those), 2 = the secure world's governor of the stock
// software. kern.fuxi_gpu_tz is its state; with ready other than 1 the rules of 0 stay in force.
extern volatile uint32_t fuxi_gpu_governor __attribute__((weak_import));
extern volatile uint32_t fuxi_gpu_deadline_boosts __attribute__((weak_import));
static int fuxi_sysctl_gpu_governor SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&fuxi_gpu_governor) return ENOENT;
    int value = (int)fuxi_gpu_governor;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    fuxi_gpu_governor = (uint32_t)value;
    return 0;
}
static const char d_gpu_governor[] BDE_DC = "GPU speed: 0 load rules and the top level under a touch, 1 the governor of the Linux msm driver, 2 the secure world's (msm-adreno-tz)";
static const char d_gpu_late[] BDE_DC = "GPU boosts because a frame was late";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_gpu_governor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_gpu_governor, "I", d_gpu_governor);
extern volatile uint32_t native_gpu_tz[6] __attribute__((weak_import));
static int fuxi_sysctl_gpu_tz SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&native_gpu_tz) return ENOENT;
    char out[128];
    const int n = snprintf(out, sizeof out, "ready=%#x version=%u answers=%u last=%d failures=%u max_us=%u", native_gpu_tz[0], native_gpu_tz[1],
                           native_gpu_tz[2], (int)native_gpu_tz[3], native_gpu_tz[4], native_gpu_tz[5]);
    return SYSCTL_OUT(req, out, (size_t)n + 1);
}
static const char d_gpu_tz[] BDE_DC = "The secure world's GPU governor: state, version, answers and the last one, failures, longest call";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_gpu_tz, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_gpu_tz, "A", d_gpu_tz);
static int fuxi_sysctl_gpu_late SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const uint32_t n = &fuxi_gpu_deadline_boosts ? fuxi_gpu_deadline_boosts : 0u;
    return SYSCTL_OUT(req, &n, sizeof(n));
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_gpu_late, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_gpu_late, "IU", d_gpu_late);

// kern.fuxi_dpu_auto: 1 = the display hardware repeats the last frame at every panel period, as the boot loader left it; 0 = it sends
// each frame once. kern.fuxi_panel_sleep: 1 = the panel also gets Sleep In when the display goes off.
extern void qcom_dpu9_fuxi_set_autorefresh(bool on) __attribute__((weak_import));
extern volatile unsigned fuxi_panel_sleep __attribute__((weak_import));
static int fuxi_sysctl_panel SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if (!qcom_dpu9_fuxi_set_autorefresh || !&native_dpu9_tx || !&fuxi_panel_sleep) return ENOENT;
    int value = arg2 ? (int)fuxi_panel_sleep : native_dpu9_tx[4] == 0u;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1) return EINVAL;
    if (arg2) fuxi_panel_sleep = (unsigned)value;
    else qcom_dpu9_fuxi_set_autorefresh(value != 0);
    return 0;
}
static const char d_dpu_auto[] BDE_DC = "1 = the display hardware repeats the last frame at every panel period";
static const char d_panel_sleep[] BDE_DC = "1 = Sleep In for the panel when the display goes off";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_dpu_auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_panel, "I", d_dpu_auto);
SYSCTL_PROC(_kern, OID_AUTO, fuxi_panel_sleep, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, fuxi_sysctl_panel, "I", d_panel_sleep);

// Threads that get the prime core (sched_prim.c, boot argument edge-gpu-render-boost), for comparisons without a reboot:
// 0 = any foreground thread, 1 = those that submit GPU work, 2 = those whose demand is above a gold core's capacity.
extern int sheng_edge_gpu_render_boost __attribute__((weak_import));
static int fuxi_sysctl_prime_rule SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&sheng_edge_gpu_render_boost) return ENOENT;
    int value = sheng_edge_gpu_render_boost;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 2) return EINVAL;
    __atomic_store_n(&sheng_edge_gpu_render_boost, value, __ATOMIC_RELEASE);
    return 0;
}
// Rule 2 only: threads that build an app's frames belong on the prime core from their first frame (1) or by their demand (0).
extern uint32_t sheng_walt_frame_prime __attribute__((weak_import));
static int fuxi_sysctl_frame_prime SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    if (!&sheng_walt_frame_prime) return ENOENT;
    int value = (int)sheng_walt_frame_prime;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
    }
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1) return EINVAL;
    __atomic_store_n(&sheng_walt_frame_prime, (uint32_t)value, __ATOMIC_RELEASE);
    return 0;
}
static const char d_frame_prime[] BDE_DC = "Rule 2: threads that build frames always get the prime core";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_frame_prime, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_frame_prime, "I", d_frame_prime);
extern volatile unsigned fuxi_walt_raises;
static const char d_walt_raises[] BDE_DC = "Speed steps taken by the scheduler between two windows";
SYSCTL_UINT(_kern, OID_AUTO, fuxi_walt_raises, CTLFLAG_RD | CTLFLAG_LOCKED, (unsigned *)(uintptr_t)&fuxi_walt_raises, 0, d_walt_raises);
static const char d_prime_rule[] BDE_DC = "Threads that get the prime core: 0 foreground, 1 GPU clients, 2 by demand";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_prime_rule, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, fuxi_sysctl_prime_rule, "I", d_prime_rule);

// Level of the rails that display, camera and video share (FuxiMmRails.cpp). Reads as text; root writes an int:
// 0 = automatic, or 128, 192 or 256 for a measurement.
extern int fuxi_mm_rail_set_level(uint32_t level) __attribute__((weak_import));
extern void fuxi_mm_rail_describe(char *text, unsigned size) __attribute__((weak_import));
static int fuxi_sysctl_mm_level SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!&fuxi_mm_rail_describe || !&fuxi_mm_rail_set_level) return ENOENT;
    if (req->newptr) {
        const int auth = unixnu_require_root(req);
        if (auth) return auth;
        uint32_t level = 0;
        if (req->newlen != sizeof(level)) return EINVAL;
        const int error = SYSCTL_IN(req, &level, sizeof(level));
        if (error) return error;
        const int rc = fuxi_mm_rail_set_level(level);
        if (rc) return rc;
    }
    char text[224];
    fuxi_mm_rail_describe(text, sizeof(text));
    return SYSCTL_OUT(req, text, strlen(text) + 1);
}
static const char d_mm_level[] BDE_DC = "Level of the rails shared by display, camera and video";
SYSCTL_PROC(_kern, OID_AUTO, fuxi_mm_level,
            CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_mm_level, "A", d_mm_level);

// Frame cadence of the last 10 s of screen activity (LegacyDisplayProbe.cpp), computed on read.
static int fuxi_sysctl_frames SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    char row[512];
    if (!&fuxi_frames_row || !fuxi_frames_row(10000u, row, sizeof(row))) return ENOENT;
    return sysctl_handle_string(oidp, row, (int)sizeof(row), req);
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_frames,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_frames, "A", "Frame cadence of the last 10 s");

// The late frames of that window one by one, with the time each stage took.
static int fuxi_sysctl_late SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    const unsigned size = 4096;
    if (!&fuxi_late_row) return ENOENT;
    char *row = (char *)IOMallocData(size);
    if (!row) return ENOMEM;
    row[0] = 0;
    (void)fuxi_late_row(10000u, row, size);
    const int error = sysctl_handle_string(oidp, row, (int)size, req);
    IOFreeData(row, size);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_late,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_late, "A", "Late frames of the last 10 s");

// What the CPUs and the interface's threads did while a frame was missing (BootProcessProbe.c). Write 1 to start, 0 to stop.
static int fuxi_sysctl_stall SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    const unsigned size = 28672;
    if (!&fuxi_stall_row || !&fuxi_stall_set) return ENOENT;
    char *row = (char *)IOMallocData(size);
    if (!row) return ENOMEM;
    row[0] = 0;
    (void)fuxi_stall_row(row, size);
    int error = SYSCTL_OUT(req, row, strlen(row) + 1);
    if (!error && req->newptr) {
        char on = 0;
        error = SYSCTL_IN(req, &on, 1);
        if (!error) error = fuxi_stall_set(on == '1' || on == 1) ? EIO : 0;
    }
    IOFreeData(row, size);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_stall,
            CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_stall, "A", "Thread states during missing frames");

// How often each kernel thread ran (BootProcessProbe.c).
static int fuxi_sysctl_wakes SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const unsigned size = 49152;
    if (!&fuxi_wakes_row) return ENOENT;
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, size);
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char *row = (char *)IOMallocData(size);
    if (!row) return ENOMEM;
    row[0] = 0;
    (void)fuxi_wakes_row(row, size);
    const int error = SYSCTL_OUT(req, row, strlen(row) + 1);
    IOFreeData(row, size);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_wakes,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_wakes, "A", "Times each kernel thread ran");

// Touch report to frame times of the last 1024 reports (LegacyDisplayProbe.cpp), computed on read.
static int fuxi_sysctl_touch_lag SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    char row[512];
    if (!&fuxi_touch_lag_row || !fuxi_touch_lag_row(row, sizeof(row))) return ENOENT;
    return sysctl_handle_string(oidp, row, (int)sizeof(row), req);
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_touch_lag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_touch_lag, "A", "Touch report to frame times");

// Root writes a drag for the touch thread to play, as one decimal number AABBCCDDD: from BB to CC percent along the panel's height at AA
// percent of its width, in DDD * 10 ms (300 at most). Negative: along the width at AA percent of the height. fuxi-sh sysctl writes integers.
static int fuxi_sysctl_touch_play SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!&native_touch_play || !&native_touch_play_seq) return ENOENT;
    int value = 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < -999999999 || value > 999999999) return EINVAL;
    const int v = value < 0 ? -value : value, across = value < 0;
    const int at = v / 10000000 * 10, from = v / 100000 % 100 * 10, to = v / 1000 % 100 * 10, ms = v % 1000 * 10;
    if (ms < 10 || ms > 3000) return EINVAL;
    native_touch_play[0] = across ? from : at;
    native_touch_play[1] = across ? at : from;
    native_touch_play[2] = across ? to : at;
    native_touch_play[3] = across ? at : to;
    native_touch_play[4] = ms;
    __atomic_add_fetch(&native_touch_play_seq, 1u, __ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, fuxi_touch_play,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_touch_play, "I", "Play a drag from the touch thread");

static int unixnu_prev_panic SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    static const char none[] = "(none)";
    char *src = (char *)(uintptr_t)none;
    int maxlen = (int)sizeof(none);
    if (&fuxi_ufs_prev_summary && fuxi_ufs_prev_summary[0]) {
        src = fuxi_ufs_prev_summary;
        maxlen = (int)sizeof(fuxi_ufs_prev_summary);
    }
    return sysctl_handle_string(oidp, src, maxlen, req);
}
SYSCTL_PROC(_hw, OID_AUTO, unixnu_prev_panic,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
            unixnu_prev_panic, "A", "Previous boot FXUFSLOG summary and panic text");

// Monotonic clock sysctls expected by XNU clock_initialize_calendar, PerfPowerServices, locationd, and timed.
// Matches stock AppleDialogSPMIPMURTC OIDs (0x4914140..0x4914238): CTLFLAG_KERN on all 4 OIDs,
// 4-byte IU kern.monotonicclock, 8B/16B kern.monotonicclock_usecs, and RW+ANYBODY kern.monotoniclock_offset_usecs.
// Uses PMK8550 hardware RTC when board-clock!=0 is active, otherwise 1-us mach_continuous_time().
static int fuxi_read_monotonic_clock(uint64_t sample[2]) {
    if (&fuxi_board_clock_monotonic_active && fuxi_board_clock_monotonic_active() &&
        &fuxi_board_clock_monotonic_usecs) {
        return fuxi_board_clock_monotonic_usecs(sample);
    }
    const uint64_t cont = mach_continuous_time();
    const uint64_t abs_ticks = mach_absolute_time();
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(cont, &ns);
    sample[0] = ns / 1000ULL;
    sample[1] = abs_ticks;
    return 0;
}

static int fuxi_sysctl_monotonicclock SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    uint32_t secs = 0;
    if (req->oldptr != USER_ADDR_NULL) {
        uint64_t sample[2] = {0, 0};
        const int error = fuxi_read_monotonic_clock(sample);
        if (error) return error;
        secs = (uint32_t)(sample[0] / 1000000ULL);
    }
    return SYSCTL_OUT(req, &secs, sizeof(secs));
}

static int fuxi_sysctl_monotonicclock_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    uint64_t sample[2] = {0, 0};
    const size_t size = req->oldlen > sizeof(sample[0]) ? sizeof(sample) : sizeof(sample[0]);
    if (req->oldptr != USER_ADDR_NULL) {
        const int error = fuxi_read_monotonic_clock(sample);
        if (error) return error;
    }
    return SYSCTL_OUT(req, sample, size);
}

static int fuxi_sysctl_monotonicclock_rate_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const uint64_t rate = (&fuxi_board_clock_monotonic_active && fuxi_board_clock_monotonic_active())
        ? 1000000ULL
        : 1ULL;
    return SYSCTL_OUT(req, &rate, sizeof(rate));
}

static int64_t fuxi_monotoniclock_offset_us;
static uint32_t fuxi_monotoniclock_offset_set;

static int fuxi_sysctl_monotoniclock_offset_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int64_t offset = 0;
    if (req->oldptr != USER_ADDR_NULL) {
        if (__atomic_load_n(&fuxi_monotoniclock_offset_set, __ATOMIC_ACQUIRE)) {
            offset = __atomic_load_n(&fuxi_monotoniclock_offset_us, __ATOMIC_ACQUIRE);
        } else {
            uint64_t sample[2] = {0, 0};
            const int error = fuxi_read_monotonic_clock(sample);
            if (error) return error;
            clock_sec_t secs = 0;
            clock_usec_t usecs = 0;
            clock_get_calendar_microtime(&secs, &usecs);
            const int64_t cal_us = (int64_t)secs * 1000000LL + (int64_t)usecs;
            offset = cal_us - (int64_t)sample[0];
        }
    }
    int error = SYSCTL_OUT(req, &offset, sizeof(offset));
    if (error || req->newptr == USER_ADDR_NULL) return error;
    if (req->newlen != sizeof(offset)) return EINVAL;
    int64_t next_offset = 0;
    error = SYSCTL_IN(req, &next_offset, sizeof(next_offset));
    if (error) return error;
    __atomic_store_n(&fuxi_monotoniclock_offset_us, next_offset, __ATOMIC_RELEASE);
    __atomic_store_n(&fuxi_monotoniclock_offset_set, 1u, __ATOMIC_RELEASE);
    return 0;
}

static const char d_monotonicclock[] BDE_DC =
    "Monotonic clock seconds";
static const char d_monotonicclock_usecs[] BDE_DC =
    "Monotonic clock microseconds with optional Mach absolute time sample";
static const char d_monotonicclock_rate_usecs[] BDE_DC =
    "Monotonic clock resolution in microseconds";
static const char d_monotoniclock_offset_usecs[] BDE_DC =
    "Calendar minus monotonic clock offset in microseconds";

SYSCTL_PROC(_kern, OID_AUTO, monotonicclock,
            CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock, "IU", d_monotonicclock);
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock_usecs,
            CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock_usecs, "Q", d_monotonicclock_usecs);
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock_rate_usecs,
            CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock_rate_usecs, "Q", d_monotonicclock_rate_usecs);
SYSCTL_PROC(_kern, OID_AUTO, monotoniclock_offset_usecs,
            CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_KERN | CTLFLAG_LOCKED,
            NULL, 0, fuxi_sysctl_monotoniclock_offset_usecs, "Q",
            d_monotoniclock_offset_usecs);

// Root-only bootloader reset control backed by BootReset.c (SM8550 PMK8550 SDAM48=0x02 + PSCI SYSTEM_RESET).
// Write 1 to mark SDAM48 and immediately reset into fastboot; write 2 to mark SDAM48 only.
static int unixnu_reboot_bootloader SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char msg[128];
    msg[0] = '\0';
    if (value == 2) {
        if (!&boot_reset_mark_bootloader) return ENOTSUP;
        const int rc = boot_reset_mark_bootloader(msg, sizeof(msg));
        printf("[fuxi-reset] sysctl mark: %s (rc=%d)\n", msg, rc);
        return rc ? EIO : 0;
    }
    if (value != 1) return EINVAL;
    if (!&boot_reset_bootloader) return ENOTSUP;
    const int rc = boot_reset_bootloader(msg, sizeof(msg));
    printf("[fuxi-reset] sysctl bootloader: %s (rc=%d)\n", msg, rc);
    return rc ? EIO : 0;
}

static const char d_reboot_bootloader[] BDE_DC =
    "Reboot into fastboot via PMK8550 SDAM48 (1=mark+reset, 2=mark only)";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_reboot_bootloader,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_reboot_bootloader, "I", d_reboot_bootloader);

/* TMP_CAMDBG: temporary live camera MMIO/bisect debug sysctl (removed after bring-up) */
static int unixnu_fuxi_cam_dbg SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!&qcom_camera_dbg_cmd) return ENOTSUP;
    char in[512];
    in[0] = '\0';
    if (req->newptr && req->newlen > 0) {
        size_t n = req->newlen;
        if (n >= sizeof(in)) n = sizeof(in) - 1;
        const int err = SYSCTL_IN(req, in, n);
        if (err) return err;
        in[n] = '\0';
    }
    char out[1536];
    out[0] = '\0';
    (void)qcom_camera_dbg_cmd(in, out, (uint32_t)sizeof(out));
    const size_t olen = strlen(out) + 1;
    if (!req->oldptr) {
        req->oldidx = olen;
        return 0;
    }
    const size_t copy = olen < req->oldlen ? olen : req->oldlen;
    return SYSCTL_OUT(req, out, copy);
}

static const char d_fuxi_cam_dbg[] BDE_DC =
    "TMP_CAMDBG live camera MMIO/PERF/bisect debug command";
SYSCTL_PROC(_hw, OID_AUTO, fuxi_cam_dbg,
            CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_fuxi_cam_dbg, "A", d_fuxi_cam_dbg);
