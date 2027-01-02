// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi) GOP framebuffer and AppleKeyStore display probe for iOS 27 (24A446).
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include "TouchLatency.h"
#include "PresentHold.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
extern "C" bool native_gop_gpu_offer(IOService *, void *display, IOMemoryDescriptor *, uint64_t stride, uint32_t width, uint32_t height, uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter, IOService *nub);
extern "C" int boot_progress_pulse_anchor(uintptr_t, uint64_t, unsigned, unsigned, unsigned);
extern "C" int boot_progress_prepare_scanout(void);
extern "C" void boot_progress_cancel_scanout(void);
extern "C" void boot_progress_stage(const char *);
extern "C" const unsigned native_legacy_request_layout[6];
extern "C" void sheng_software_aes_probe(void);
extern "C" volatile int sheng_software_aes_state;
extern "C" volatile uint32_t native_aes_registered, native_aes_kat_status, native_aes_nonce_key_uses, native_aes_completed;
extern "C" void fuxi_network_stack_probe(void);
extern "C" volatile int fuxi_netstack_state;
extern "C" volatile uint32_t fuxi_netstack_opens, fuxi_netstack_props;
extern "C" void native_keystore_probe(void);
extern "C" void sheng_thermal_probe(void);
extern "C" void sheng_cpufreq_probe(void);
extern "C" void sheng_thermal_level_probe(void);
extern "C" void sheng_gpu_power_probe(void);
extern "C" void sheng_board_clock_probe(void) __attribute__((weak_import));
extern "C" void sheng_video_probe(void) __attribute__((weak_import));
extern "C" void fuxi_m2m_probe(void) __attribute__((weak_import));   // the M2M scaler service (m2m=1)
extern "C" void qcom_dpu9_fuxi_backend_probe(void) __attribute__((weak_import));
extern "C" void qcom_dsi_backlight_display_power(bool on) __attribute__((weak_import));
extern "C" void qcom_pmic_flash_set_display_power(bool on) __attribute__((weak_import));
extern "C" void unixnu_fairplay_pager_init(void) __attribute__((weak_import));
extern "C" void fuxi_cpufreq_display_power(bool on);
extern "C" void fuxi_gpu_display_power(bool on);
extern "C" void fuxi_wifi_display_power(bool on);
extern "C" void native_touch_probe(void);
extern "C" void native_hid_input_probe(void);
extern "C" volatile uint32_t native_gpu_power_stage, native_gpu_metal_stage, native_gpu_probe_done;
extern "C" int32_t native_gpu_zap[8];
extern "C" volatile int native_gpu_addon_stage, native_gpu_addon_status;
extern "C" char boot_progress_ext[8][48];
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" volatile uint32_t native_keyevents_stage, native_aks_opens, native_aks_calls;
extern "C" volatile int native_keyevents_status;
extern "C" volatile int sheng_watchdog_policy_status;
extern "C" boolean_t disableConsoleOutput;
extern "C" void proc_name(int pid, char *buf, int size);
extern "C" volatile uint32_t native_ufs_dpu_smmu[24];
extern "C" volatile uint32_t native_ufs_dpu_state;
extern "C" volatile uint32_t native_ufs_dpu_check[8];
extern "C" uint32_t native_ufs_dpu_live(unsigned reg);
extern "C" volatile uint32_t native_legacy_direct[14];
extern "C" volatile uint32_t native_legacy_formats[10];
extern "C" volatile int32_t native_dpu9_stats[8] __attribute__((weak_import));
extern "C" volatile uint32_t native_dpu9_ubwc_diag[10] __attribute__((weak_import));
extern "C" volatile uint64_t native_legacy_e1_stats[16];
extern "C" volatile uint32_t native_gpu_dcvs[15];
extern "C" volatile uint32_t native_gpu_dcvs_windows[8];
extern "C" volatile uint32_t native_gpu_ifpc[12] __attribute__((weak_import));
extern "C" volatile uint32_t native_gpu_ifpc_last_fail[2] __attribute__((weak_import));
extern "C" volatile uint32_t native_gpu_fault_irq[8] __attribute__((weak_import));
extern "C" uint32_t native_gpu_restart[4] __attribute__((weak_import));
extern "C" volatile uint32_t native_gpu_irq_masked __attribute__((weak_import));
extern "C" void native_gpu_ao_diag(uint32_t out[3]) __attribute__((weak_import));
extern "C" bool native_adreno_preempt_stats(uint32_t *) __attribute__((weak_import));
extern "C" size_t fuxi_cpufreq_snap_line(char *out, size_t capacity) __attribute__((weak_import));
extern "C" volatile uint32_t native_cpufreq_frame[2] __attribute__((weak_import));
extern "C" volatile uint32_t native_cpufreq_gov[9] __attribute__((weak_import));
extern "C" unsigned sheng_thermal_row(unsigned index, char *row, unsigned size) __attribute__((weak_import));
extern "C" volatile uint32_t sheng_thermal_pressure_level __attribute__((weak_import));
extern "C" volatile int32_t native_thermal_level_state __attribute__((weak_import));
extern "C" volatile int32_t native_charge_thermal_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_charger_stats[16] __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_cpu_init_completed __attribute__((weak_import));
extern "C" volatile int32_t armcpu_psci[4] __attribute__((weak_import));
extern "C" unsigned armcpu_stats_row(unsigned index, char *row, unsigned size) __attribute__((weak_import));
extern "C" volatile uint32_t native_wifi_aspm[6] __attribute__((weak_import));
extern "C" int native_ufs_ah8_control(int set, int value) __attribute__((weak_import));
extern "C" volatile int32_t native_backlight_stats[16] __attribute__((weak_import));
extern "C" uint32_t fuxi_mm_rail_active_mask(void) __attribute__((weak_import));
extern "C" uint32_t fuxi_mm_rail_clients_mask(void) __attribute__((weak_import));
extern "C" volatile uint64_t native_adreno_fence_wake[8];
extern "C" volatile uint32_t native_legacy_frame_lag[8] __attribute__((weak_import));
extern "C" volatile uint64_t native_legacy_latch_stats[3] __attribute__((weak_import));
extern "C" volatile uint64_t native_legacy_c2_stats[8] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));
extern "C" uint32_t native_legacy_phase1_latch_snapshot(void *out, uint32_t max_bytes) __attribute__((weak_import));
extern "C" volatile uint32_t native_adreno_job_time[8] __attribute__((weak_import));
extern "C" volatile uint64_t native_adreno_long_jobs[8][8] __attribute__((weak_import));
extern "C" volatile uint64_t native_adreno_slow_jobs[16][8] __attribute__((weak_import));
extern "C" void native_legacy_direct_snapshot(void);
extern "C" volatile uint32_t native_data_persist_state, native_data_persist_header, native_data_write_back;
extern "C" volatile uint64_t native_data_persist_pages, native_data_persist_writes, native_data_persist_syncs,
                             native_data_persist_errors, native_data_persist_first_lba;
extern "C" volatile int native_staged_apps_stage, native_staged_apps_dirs, native_staged_apps_files,
                        native_staged_apps_mib, native_staged_apps_failed, native_staged_apps_error;
extern "C" volatile int native_staged_union_stage, native_staged_union_status,
                        native_ls_store_status, native_gestalt_cache_status;
extern "C" volatile int native_appsync_lib_stage, native_appsync_lib_status,
                        native_appsync_sb_stage, native_appsync_sb_status;
extern "C" uint32_t cs_text_fixup_parsed, cs_text_fixup_applied;
extern "C" volatile int32_t native_audio_stats[16], native_audio_service[10],
                            native_mic_stats[16], native_mic_capture[8];
extern "C" void native_source_storage_mark_internal(void);
extern "C" void fuxi_stall_diag_tick(unsigned sec);
extern "C" {extern volatile uint32_t native_wifi_stats[29]; extern volatile uint32_t native_wifi_ep[16]; extern volatile uint32_t native_wifi_mhi[16];}
extern "C" volatile uint32_t native_touch_contacts, native_touch_hid_reports, native_touch_irq_stats[4];
extern "C" volatile int native_touch_last_x, native_touch_last_y;
extern "C" volatile int native_touch_rate_state[3] __attribute__((weak_import));
extern "C" volatile uint32_t native_touch_intervals[10] __attribute__((weak_import));
extern "C" volatile uint64_t *native_touch_log __attribute__((weak_import));
extern "C" volatile uint32_t native_touch_log_count __attribute__((weak_import));
extern "C" volatile uint32_t native_touch_play_done[2] __attribute__((weak_import));
extern "C" volatile int32_t native_haptics_stats[10];
extern "C" volatile int32_t native_modem_probe_stats[8] __attribute__((weak_import));
extern "C" volatile int32_t native_sdx70_boot_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_sdx70_power_stats[8] __attribute__((weak_import));
extern "C" volatile uint32_t native_gnss_loc_stats[6] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_service[28] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_bbfw[8] __attribute__((weak_import));
extern "C" volatile uint32_t native_xigua_control[20] __attribute__((weak_import));
extern "C" volatile uint32_t native_xigua_data[24] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_uim[12] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_wds[32] __attribute__((weak_import));
extern "C" volatile uint32_t native_xigua_dds[24] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_nas2[16] __attribute__((weak_import));
extern "C" volatile int32_t native_xigua_nas_routes[2][12] __attribute__((weak_import));
extern "C" volatile uint32_t native_xigua_wan[32] __attribute__((weak_import));
extern "C" volatile uint32_t native_xigua_timers[16] __attribute__((weak_import));
extern "C" volatile uint64_t native_xigua_socket_cookie[2] __attribute__((weak_import));
extern "C" volatile int32_t native_radio_status[4][8] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_init[20] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_host[12] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_complete[18] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_ap[16] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_publish[12] __attribute__((weak_import));
extern "C" volatile int32_t native_ipa_notify[12] __attribute__((weak_import));
extern "C" volatile int32_t native_video_stats[24] __attribute__((weak_import));
extern "C" volatile int native_vtpv_stats[4] __attribute__((weak_import));
extern "C" volatile int32_t native_video_alloc[5] __attribute__((weak_import));
extern "C" char native_video_fw_error[6][200] __attribute__((weak_import));
extern "C" volatile int32_t native_camera_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_camera_hw_stats[12] __attribute__((weak_import));
extern "C" volatile int32_t native_cam_pil_stats[8] __attribute__((weak_import));
extern "C" volatile int32_t native_h16_stats[16] __attribute__((weak_import));
struct FuxiH16DiagEntryMirror {
    uint32_t seq;
    uint16_t sel_or_op;
    uint8_t  channel;
    uint8_t  is_cisp;
    int32_t  rc;
};
extern "C" uint32_t fuxi_apple_h16_get_diag_ring(FuxiH16DiagEntryMirror *out_entries, uint32_t max_entries) __attribute__((weak_import));
extern "C" volatile uint32_t native_uvc_stats[8] __attribute__((weak_import));
extern "C" volatile int32_t native_flash_stats[10] __attribute__((weak_import));
extern "C" volatile int32_t native_audio_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_audio_service[10] __attribute__((weak_import));
extern "C" volatile int32_t native_mic_stats[16] __attribute__((weak_import));
extern "C" volatile int32_t native_mic_capture[8] __attribute__((weak_import));

static IOService *pendingLegacyDisplay;
static IOService *activeGOPPresenter, *activeGOPNub;
static volatile uint32_t gActiveMaxLayers = 1u;
static IOService *gpuHandoffPresenter;
static IOService *activeLegacyDisplay;
static IOMemoryMap *diagnosticAnchorMapping;
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded, unitRotationAdded;

static void finishUnitScalePolicy(bool keep) {
    if (unitScaleChosen && !keep) {
        if (unitScaleAdded) unitScaleChosen->removeProperty("display-scale");
        if (unitRotationAdded) unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);
    unitScaleAdded = false;
    unitRotationAdded = false;
}

static bool publishOrMatchWord(IORegistryEntry *entry, const char *key, uint32_t value, bool &added) {
    OSObject *previous = entry->getProperty(key);
    if (previous) {
        OSData *data = OSDynamicCast(OSData, previous);
        uint32_t word = 0;
        if (!data || data->getLength() != sizeof(word)) return false;
        memcpy(&word, data->getBytesNoCopy(), sizeof(word));
        return word == value;
    }
    OSData *data = OSData::withBytes(&value, sizeof(value));
    bool result = data && entry->setProperty(key, data);
    OSSafeReleaseNULL(data);
    added = result;
    return result;
}

extern "C" {
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status = -1;
volatile uint32_t native_legacy_init_result, native_legacy_start_result, native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match, native_legacy_object_size, native_legacy_released;
volatile uint64_t native_legacy_object, native_legacy_nub, native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object, native_legacy_guard_caller;
volatile int native_legacy_surface_status = -1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base, native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map, native_legacy_gop_virtual, native_legacy_gop_physical, native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width, native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls, native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status = -1;
volatile uint32_t native_legacy_unit_scale_calls, native_legacy_chosen_scale, native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage, native_legacy_pm_calls, native_legacy_pm_callbacks, native_legacy_pm_ordinal;
extern volatile uint32_t native_legacy_panel_off;
volatile uint32_t native_external_display_active;
extern "C" void sheng_wait_display_ready(uint32_t timeout_ms) {
    uint32_t waited = 0u;
    while (waited < timeout_ms && __atomic_load_n(&native_legacy_stage, __ATOMIC_ACQUIRE) < 4) {
        IOSleep(10);
        waited += 10u;
    }
}
volatile int native_legacy_pm_status = -1;
volatile uint32_t native_legacy_swap_validation_calls, native_legacy_swap_validation_result, native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request, native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status = -1;
volatile uint64_t native_legacy_transfer_bytes, native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls, native_legacy_retired_generation, native_legacy_presented_generation, native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current, native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls, native_legacy_client_type;
volatile int native_legacy_client_pid, native_legacy_client_status = -1;
volatile uint64_t native_legacy_client_task, native_legacy_client_object;
char native_legacy_client_class[64];
volatile uint32_t native_legacy_gpu_fallbacks, native_legacy_gpu_last_status;
volatile uint32_t native_legacy_prepare_calls, native_legacy_prepare_reason, native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures, native_legacy_prepare_retried, native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;

static uint64_t probeNowUs(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls = native_legacy_prepare_calls + 1;
    native_legacy_prepare_reason = 0;
    native_legacy_prepare_attempts = 0;
    if (ml_at_interrupt_context()) { native_legacy_prepare_reason = 1; return false; }
    if (!ml_get_interrupts_enabled()) { native_legacy_prepare_reason = 2; return false; }
    const uint64_t began = probeNowUs();
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        native_legacy_prepare_attempts = attempt + 1;
        if (boot_progress_prepare_scanout()) {
            if (attempt) {
                native_legacy_prepare_retried = native_legacy_prepare_retried + 1;
                native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
                if (attempt + 1 > native_legacy_prepare_max_attempts) native_legacy_prepare_max_attempts = attempt + 1;
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures = native_legacy_prepare_failures + 1;
    native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
    native_legacy_prepare_reason = 3;
    boot_progress_cancel_scanout();
    return false;
}

__attribute__((noinline)) void native_legacy_display_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
    if (native_legacy_stage == 10) return;
    IOLog("NativeLegacyDisplay: not published: stage %u meta %d init %u surface %d/%u probe %u start %u dt %u scale %d\n",
          native_legacy_stage, native_legacy_meta_status, native_legacy_init_result, native_legacy_surface_status,
          native_legacy_surface_found, native_legacy_probe_match, native_legacy_start_result, native_legacy_dt_attached,
          native_legacy_unit_scale_status);
}
__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noinline)) void native_legacy_client_checkpoint(void) { __asm__ volatile("" ::: "memory"); }

static thread_call_t gDisplayPmAsyncCall;
static volatile uint32_t gDisplayPmAsyncWant = 1u;

static void fuxiDisplayPmAsync(thread_call_param_t, thread_call_param_t) {
    const bool on = __atomic_load_n(&gDisplayPmAsyncWant, __ATOMIC_ACQUIRE) != 0u;
    fuxi_gpu_display_power(on);
    fuxi_wifi_display_power(on);
}

void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal) {
    native_legacy_pm_stage = stage;
    native_legacy_pm_status = status;
    native_legacy_pm_ordinal = (uint32_t)ordinal;
    native_legacy_pm_calls = native_legacy_pm_calls + 1;
    if (stage == 3) {
        native_legacy_pm_callbacks = native_legacy_pm_callbacks + 1;
        if (status == kIOReturnSuccess) {
            const bool on = (ordinal != 0);
            __atomic_store_n(&native_legacy_panel_off, on ? 0u : 1u, __ATOMIC_RELEASE);
            if (&qcom_pmic_flash_set_display_power) qcom_pmic_flash_set_display_power(on);
            if (&qcom_dsi_backlight_display_power) {
                qcom_dsi_backlight_display_power(on);
            } else {
                fuxi_cpufreq_display_power(on);
                // Decouple GPU/Wi-Fi display power transitions off the synchronous IOKit PM workloop
                // so a slow GPU HFI exchange or Wi-Fi state lock can never stall display PM callbacks.
                __atomic_store_n(&gDisplayPmAsyncWant, on ? 1u : 0u, __ATOMIC_RELEASE);
                if (thread_call_t call = __atomic_load_n(&gDisplayPmAsyncCall, __ATOMIC_ACQUIRE)) {
                    thread_call_enter(call);
                } else {
                    fuxi_gpu_display_power(on);
                    fuxi_wifi_display_power(on);
                }
            }
        }
    }
}

__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(bool, unsigned, const void *, const void *) {
    __asm__ volatile("" ::: "memory");
}

volatile uint32_t native_legacy_swap_accepted_count, native_legacy_swap_rejected_count, native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3], native_legacy_rej_options[3], native_legacy_rej_size[2], native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];

void native_legacy_surface_rejected(uint64_t width, uint64_t height, uint32_t format, uint32_t planes, uint64_t stride, uint64_t allocation, uint64_t bytes) {
    native_legacy_rej_surface[0] = width;
    native_legacy_rej_surface[1] = height;
    native_legacy_rej_surface[2] = format;
    native_legacy_rej_surface[3] = planes;
    native_legacy_rej_surface[4] = stride;
    native_legacy_rej_surface[5] = allocation;
    native_legacy_rej_surface[6] = bytes;
}

static void recordRejectedSwap(unsigned reason, const void *request, const void *surface) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(request);
    if (!bytes) return;
    const unsigned *layout = native_legacy_request_layout;
    native_legacy_rej_reason = reason;
    uint64_t surfaces[4] = {};
    memcpy(surfaces, bytes + layout[5], sizeof(surfaces));
    for (unsigned i = 0; i < 4; ++i) native_legacy_rej_surfaces[i] = surfaces[i];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t a = 0, b = 0;
        memcpy(&a, bytes + layout[2] + 4 * i, 4);
        memcpy(&b, bytes + layout[3] + 4 * i, 4);
        native_legacy_rej_state[i] = a;
        native_legacy_rej_options[i] = b;
    }
    uint32_t w = 0, h = 0;
    memcpy(&w, bytes + layout[4], 4);
    memcpy(&h, bytes + layout[4] + 4, 4);
    native_legacy_rej_size[0] = w;
    native_legacy_rej_size[1] = h;
    const unsigned rectOffsets[2] = {layout[0], layout[1]};
    for (unsigned r = 0; r < 2; ++r) {
        uint32_t rect[4] = {};
        memcpy(rect, bytes + rectOffsets[r], sizeof(rect));
        for (unsigned i = 0; i < 4; ++i) native_legacy_rej_rects[r][i] = rect[i];
    }
    char name[32] = {};
    if (surface) {
        const OSObject *object = reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta = object->getMetaClass();
        const char *cls = meta ? meta->getClassName() : nullptr;
        if (cls) strlcpy(name, cls, sizeof(name));
    }
    memcpy(native_legacy_rej_class, name, sizeof(name));
}

#define NATIVE_LEGACY_FRAMES 32
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
static uint64_t frameEpoch;

void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny, uint64_t maxx, uint64_t maxy) {
    uint32_t n = native_legacy_frame_count;
    uint64_t now, frequency;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frameEpoch) frameEpoch = now;
    if (n < NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n] = kind;
        native_legacy_frame_time[n] = frequency ? (uint32_t)((now - frameEpoch) / frequency) : 0;
        native_legacy_frame_stats[n][0] = count;
        native_legacy_frame_stats[n][1] = minx;
        native_legacy_frame_stats[n][2] = miny;
        native_legacy_frame_stats[n][3] = maxx;
        native_legacy_frame_stats[n][4] = maxy;
    }
    native_legacy_frame_count = n + 1;
    if (n < NATIVE_LEGACY_FRAMES)
        printf("fuxi-fb: frame %u kind %u: %llu lit pixels in (%llu,%llu)-(%llu,%llu)\n", n, kind, count, minx, miny, maxx, maxy);
}

volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4], native_legacy_frame_color_other[8];

void native_legacy_frame_colors_observed(const uint32_t *colors, const uint64_t *counts, uint64_t other) {
    uint32_t n = native_legacy_frame_count;
    if (!n || n > 8) return;
    n -= 1;
    for (unsigned i = 0; i < 4; ++i) {
        native_legacy_frame_colors[n][i] = colors[i];
        native_legacy_frame_color_counts[n][i] = counts[i];
    }
    native_legacy_frame_color_other[n] = other;
}

struct SwapEvent { uint64_t submitted, offered, done; uint32_t number; };
static SwapEvent swapEvents[64];
static uint32_t swapEventCount;

void native_legacy_swap_stage(unsigned stage) {
    const uint64_t now = probeNowUs();
    uint32_t total = swapEventCount;
    if (stage == 0) {
        SwapEvent &e = swapEvents[total % 64];
        e = {now, 0, 0, total + 1};
        swapEventCount = total + 1;
        return;
    }
    uint32_t first = total > 64 ? total - 64 : 0;
    for (uint32_t i = first; i < total; ++i) {
        SwapEvent &e = swapEvents[i % 64];
        if (stage == 1 && !e.offered && !e.done) { e.offered = now; return; }
        if (stage == 2 && !e.done) { e.done = now; if (!e.offered) e.offered = now; return; }
    }
}

static volatile uint64_t vsyncEvents[6];
static volatile unsigned vsyncHz;

void native_legacy_vsync_observed(unsigned event, unsigned hz) {
    if (event < 6) vsyncEvents[event] = vsyncEvents[event] + 1;
    vsyncHz = hz;
}

// kern.fuxi_layers: frames QuartzCore asked for by number of layers, accepted and refused, and the reason of the last refusal. A layer is on
// when it has a surface (NativeLegacyDisplay.cpp validateSwapMultiLayer); the request's second mask, counted here before, is not that. The last
// request with more than one surface keeps its masks, and for each layer whether there was a surface and its source and destination words.
volatile uint32_t native_legacy_layers_asked[5][2], native_legacy_layers_refusal, native_legacy_layers_last[3 + 1 + 8];

void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *request, const void *surface) {
    if (request) {
        const unsigned char *bytes = reinterpret_cast<const unsigned char *>(request);
        void *surfaces[4] = {};
        memcpy(surfaces, bytes + native_legacy_request_layout[5], sizeof(surfaces));
        unsigned layers = 0, present = 0;
        for (unsigned l = 0; l < 4; ++l) {
            if (!surfaces[l]) continue;
            layers++;
            present |= 1u << l;
        }
        __atomic_fetch_add(&native_legacy_layers_asked[layers][accepted ? 0 : 1], 1u, __ATOMIC_RELAXED);
        if (!accepted) native_legacy_layers_refusal = layers << 8 | (reason & 255u);
        if (layers > 1) {
            uint32_t words[11];
            memcpy(words, bytes + native_legacy_request_layout[2], 12);
            memcpy(words + 3, bytes + native_legacy_request_layout[0], 32);
            for (unsigned i = 0; i < 3; ++i) native_legacy_layers_last[i] = words[i];
            native_legacy_layers_last[3] = present;
            for (unsigned i = 0; i < 8; ++i) native_legacy_layers_last[4 + i] = words[3 + i];
        }
    }
    if (accepted) native_legacy_swap_stage(0);
    if (accepted) native_legacy_swap_accepted_count = native_legacy_swap_accepted_count + 1;
    else { native_legacy_swap_rejected_count = native_legacy_swap_rejected_count + 1; recordRejectedSwap(reason, request, surface); }
    native_legacy_swap_validation_calls = native_legacy_swap_validation_calls + 1;
    native_legacy_swap_validation_result = accepted;
    native_legacy_swap_validation_reason = reason;
    native_legacy_swap_request = (uintptr_t)request;
    native_legacy_swap_surface = (uintptr_t)surface;
    native_legacy_swap_validation_checkpoint(accepted, reason, request, surface);
}

volatile uint64_t native_legacy_copy_n, native_legacy_copy_last, native_legacy_copy_max, native_legacy_copy_sum, native_legacy_copy_bytes_last, native_legacy_copy_bytes_sum;

void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes) {
    native_legacy_copy_bytes_last = bytes;
    native_legacy_copy_bytes_sum = native_legacy_copy_bytes_sum + bytes;
    native_legacy_copy_n = native_legacy_copy_n + 1;
    native_legacy_copy_last = ticks;
    native_legacy_copy_sum = native_legacy_copy_sum + ticks;
    if (ticks > native_legacy_copy_max) native_legacy_copy_max = ticks;
    if (native_legacy_copy_n <= 32) {
        uint64_t frequency;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
        printf("fuxi-fb: copy %u: %llu bytes in %llu us\n", (unsigned)native_legacy_copy_n, bytes, frequency ? ticks * 1000000 / frequency : 0);
    }
}

__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status, const void *request, uint64_t bytes) {
    native_legacy_transfer_calls = native_legacy_transfer_calls + 1;
    if (status == kIOReturnSuccess) native_legacy_swap_stage(2);
    native_legacy_transfer_status = status;
    native_legacy_transfer_request = (uintptr_t)request;
    native_legacy_transfer_bytes = bytes;
    if (status != kIOReturnSuccess) {
        char message[120];
        snprintf(message, sizeof(message), "DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
                 (unsigned)status, native_legacy_prepare_reason, native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}

bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride, uint32_t width, uint32_t height, uint32_t format) {
    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter, display, memory, stride, width, height, format);
}

void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status = (uint32_t)status;
    native_legacy_gpu_fallbacks = native_legacy_gpu_fallbacks + 1;
}

__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(display);
    uint64_t current = 0, pending = 0;
    memcpy(&current, bytes + 6720, 8);
    memcpy(&pending, bytes + 6728, 8);
    native_legacy_retired_current = current;
    native_legacy_retired_pending = pending;
    native_legacy_retirement_calls = native_legacy_retirement_calls + 1;
}

void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls = native_legacy_registration_calls + 1;
    uint32_t maxLayers = 1u;
    if (OSDictionary *layers = OSDynamicCast(OSDictionary, display->getProperty("IOMFBNumLayers"))) {
        if (OSNumber *n = OSDynamicCast(OSNumber, layers->getObject("MaxNumLayers")))
            maxLayers = n->unsigned32BitValue();
    }
    const bool disableFlip = (display->getProperty("IOMFBDisableFlip") == kOSBooleanTrue);
    IOLog("[fuxi-dpu] registered NativeLegacyDisplay: MaxNumLayers=%u DisableFlip=%u\n",
          maxLayers, disableFlip ? 1u : 0u);
    OSSerialize *xml = OSSerialize::withCapacity(2048);
    if (xml && display->serializeProperties(xml)) {
        unsigned size = xml->getLength();
        if (size >= sizeof(native_legacy_properties)) size = sizeof(native_legacy_properties) - 1;
        memcpy(native_legacy_properties, xml->text(), size);
        native_legacy_properties[size] = 0;
        native_legacy_properties_length = size;
    }
    OSSafeReleaseNULL(xml);
}

void native_legacy_client_enter(task_t task, uint32_t type) {
    native_legacy_client_calls = native_legacy_client_calls + 1;
    native_legacy_client_task = (uintptr_t)task;
    native_legacy_client_type = type;
    native_legacy_client_pid = task ? proc_pid((proc_t)get_bsdtask_info(task)) : 0;
}

void native_legacy_client_observed(IOReturn status, IOUserClient *client) {
    native_legacy_client_status = status;
    native_legacy_client_object = (uintptr_t)client;
    if (client) strlcpy(native_legacy_client_class, client->getMetaClass()->getClassName(), sizeof(native_legacy_client_class));
    native_legacy_client_checkpoint();
}

// The reference of GopFramebuffer is weak, but the kernel link needs the symbol (latch101 did not link without it). false: the system
// renders at the size of the boot framebuffer.
bool native_legacy_canvas(uint32_t, uint32_t, uint32_t *, uint32_t *) { return false; }

__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object, IOMemoryMap *mapping, uint32_t width, uint32_t height) {
    if ((uintptr_t)object != native_legacy_object) panic("NativeLegacyDisplay: wrong mapping owner");
    native_legacy_gop_map = (uintptr_t)mapping;
    native_legacy_gop_virtual = mapping->getVirtualAddress();
    native_legacy_gop_physical = mapping->getPhysicalAddress();
    native_legacy_gop_bytes = mapping->getLength();
    native_legacy_gop_width = width;
    native_legacy_gop_height = height;
    if (!diagnosticAnchorMapping) {
        PE_Video anchorVideo = {};
        if (!PE_current_console(&anchorVideo) && anchorVideo.v_depth == 32 &&
            anchorVideo.v_rowBytes <= 65536 &&
            anchorVideo.v_width == width && anchorVideo.v_height == height &&
            anchorVideo.v_baseAddr == mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if (boot_progress_pulse_anchor(mapping->getVirtualAddress(), mapping->getLength(), width, height,
                                           (unsigned)anchorVideo.v_rowBytes))
                diagnosticAnchorMapping = mapping;
            else
                mapping->release();
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled = 0;
    PE_parse_boot_argn("offline-legacy-unit-scale", &enabled, sizeof(enabled));
    if (!enabled) return true;
    native_legacy_unit_scale_calls = native_legacy_unit_scale_calls + 1;
    native_legacy_unit_scale_status = 1;
    unsigned phase = 0;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    PE_Video video = {};
    if (enabled < 1 || enabled > 3 || phase != 4 || unitScaleChosen || PE_current_console(&video) ||
        video.v_width != width || video.v_height != height || video.v_rotate ||
        mapping->getPhysicalAddress() != video.v_baseAddr) return false;
    unitScaleChosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!unitScaleChosen || !publishOrMatchWord(unitScaleChosen, "display-scale", enabled, unitScaleAdded) ||
        !publishOrMatchWord(unitScaleChosen, "display-rotation", video.v_rotate, unitRotationAdded)) {
        finishUnitScalePolicy(false);
        return false;
    }
    OSData *scale = OSDynamicCast(OSData, unitScaleChosen->getProperty("display-scale"));
    OSData *rotation = OSDynamicCast(OSData, unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale = 0, actualRotation = 0;
    if (!scale || !rotation || scale->getLength() != 4 || rotation->getLength() != 4) {
        finishUnitScalePolicy(false);
        return false;
    }
    memcpy(&actualScale, scale->getBytesNoCopy(), 4);
    memcpy(&actualRotation, rotation->getBytesNoCopy(), 4);
    native_legacy_chosen_scale = actualScale;
    native_legacy_chosen_rotation = actualRotation;
    native_legacy_unit_scale_status = actualScale == enabled && actualRotation == video.v_rotate ? 0 : 2;
    if (native_legacy_unit_scale_status) { finishUnitScalePolicy(false); return false; }
    return true;
}

__attribute__((noreturn, noinline)) void native_legacy_backend_guard(unsigned slot, void *object, void *caller) {
    native_legacy_guard_slot = slot;
    native_legacy_guard_object = (uintptr_t)object;
    native_legacy_guard_caller = (uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
          slot, (uint64_t)(uintptr_t)caller, native_legacy_stage, native_legacy_pm_stage,
          native_legacy_swap_validation_result, native_legacy_swap_validation_reason,
          (unsigned)native_legacy_transfer_status, native_legacy_transfer_bytes, native_legacy_retirement_calls,
          native_legacy_prepare_reason, native_legacy_prepare_attempts);
}

void native_legacy_display_probe(void) {
    if (native_legacy_stage) return;
    native_legacy_stage = 1;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) { native_legacy_display_checkpoint(); return; }
    native_legacy_display_static_init();
    native_gop_presenter_static_init();
    native_legacy_meta_status = OSMetaClass::postModLoad(handle);
    if (native_legacy_meta_status) { native_legacy_display_checkpoint(); return; }
    PE_Video video = {};
    native_legacy_stage = 2;
    if (PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height || video.v_depth != 32 ||
        video.v_rotate || video.v_width > 16384 || video.v_height > 16384 || video.v_rowBytes < video.v_width * 4 ||
        video.v_rowBytes > UINT64_MAX / video.v_height) {
        native_legacy_display_checkpoint();
        return;
    }
    IOService *display = native_legacy_display_allocate();
    native_legacy_object = (uintptr_t)display;
    if (!display) { native_legacy_display_checkpoint(); return; }
    native_legacy_object_size = display->getMetaClass()->getClassSize();
    native_legacy_parent_match = (display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
    native_legacy_stage = 3;
    native_legacy_init_result = display->init();
    unsigned phase = 1;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    if (native_legacy_init_result && (phase == 2 || phase == 3 || phase == 4)) {
        pendingLegacyDisplay = display;
        return;
    }
    native_legacy_stage = 7;
    display->release();
    native_legacy_released = 1;
    native_legacy_stage = 8;
    native_legacy_display_checkpoint();
}

static void fuxiDpuDiagLog(unsigned sec) {
    const volatile uint32_t *u = native_ufs_dpu_smmu;
    const volatile uint32_t *c = native_ufs_dpu_check;
    const volatile uint32_t *d = native_legacy_direct;
    const volatile uint32_t *f = native_legacy_formats;
    IOLog("[fuxi-dpu t=%us] smmu=0x%x info=0x%x s0=0x%x(smr=%x s2cr=%x cbar=%x sctlr=%x fsr=%x) chk=%x/%x fsr=%x->%x far=%x%08x fsynr=%x w=%uus live=%x/%x\n",
          sec, native_ufs_dpu_state, u[0], u[4], u[5], u[6], u[7], u[9], u[22],
          c[0], c[1], c[2], c[3], c[5], c[4], c[6], c[7],
          native_ufs_dpu_live(0), native_ufs_dpu_live(1));
    if (&native_dpu9_stats && &native_dpu9_ubwc_diag) {
        const volatile int32_t *s = native_dpu9_stats;
        const volatile uint32_t *ub = native_dpu9_ubwc_diag;
        IOLog("[fuxi-dpu t=%us] dpu9 st=%d/%d/%d/%d/%d/%d/%d/%d ubwc=0x%x/%x/%x/%x/%x/%x/%x/%x/%x/%x\n",
              sec, (int)s[0], (int)s[1], (int)s[2], (int)s[3], (int)s[4], (int)s[5], (int)s[6], (int)s[7],
              ub[0], ub[1], ub[2], ub[3], ub[4], ub[5], ub[6], ub[7], ub[8], ub[9]);
    }
    IOLog("[fuxi-dpu t=%us] flips=%u map=%u fail=%u late=%u max=%uus avg=%uus drop=%u fb=%u boot=%u fence=%u(max=%uus to=%u slow=%u) | fmt bgra=%u bga=%u rgha=%u rej=%u(0x%x) dir=%u g8=%u g16=%u c8=%u c16=%u\n",
          sec, d[0], d[1], d[2], d[3], d[4], d[0] ? d[5] / d[0] : 0u, d[6], d[7], d[8],
          d[9], d[11], d[12], d[13],
          f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9]);
    IOLog("[fuxi-data t=%us] persist st=%u hdr=%u wb=%u lba=%llu pages=%llu wr=%llu sync=%llu err=%llu | union=%d/%d ls=%d gestalt=%d | staged st=%d dirs=%d files=%d mib=%d fail=%d err=%d\n",
          sec, native_data_persist_state, native_data_persist_header, native_data_write_back,
          (unsigned long long)native_data_persist_first_lba, (unsigned long long)native_data_persist_pages,
          (unsigned long long)native_data_persist_writes, (unsigned long long)native_data_persist_syncs,
          (unsigned long long)native_data_persist_errors,
          native_staged_union_stage, native_staged_union_status,
          native_ls_store_status, native_gestalt_cache_status,
          native_staged_apps_stage, native_staged_apps_dirs, native_staged_apps_files,
          native_staged_apps_mib, native_staged_apps_failed, native_staged_apps_error);
}

// latch26: frame-cadence histograms from GopFramebuffer's phase1 latch ring (phase1-obs=1)
// and Adreno740 GPU job tables (gpu-timeline=1). Diagnostic-only, no policy changes.
struct FuxiP1Header {
    char magic[8]; uint32_t version; uint32_t record_size;
    uint64_t total_written; uint32_t record_count; uint32_t dropped;
};
struct FuxiP1LatchRec {
    uint64_t latch_confirm_us, flip_submit_us, validated_us, content_hash64;
    uint32_t content_gen, obs5_frame_id, fence_wait_us;
    uint16_t vsync_hz; uint8_t slot; uint8_t flags;
};
static void *gFuxiLatchBuf = nullptr;
static uint64_t gFuxiJobSlowLastNo = 0;
static uint64_t gFuxiLongSig = 0;

static void fuxiPrintJobRow(const char *tag, unsigned slot, const volatile uint64_t *w)
{
    const uint64_t meta = w[0];
    const unsigned fence = (unsigned)(meta & 0xffffffffu);
    const unsigned ibs = (unsigned)((meta >> 32) & 0xffu);
    const unsigned ring = (unsigned)((meta >> 40) & 0xfu);
    const int prio = (int)((meta >> 44) & 0xffu) - 1;
    const unsigned src = (unsigned)((meta >> 52) & 0xfu);
    const unsigned replays = (unsigned)((meta >> 56) & 0xffu);
    const uint64_t w3 = w[3];
    printf("[%s t=%u] dur=%lluus pid=%u role=%u lvl=%u q=%llu ibs=%u ib=%llu src=%u ring=%u pri=%d fence=%u replays=%u sub_us=%llu ret_us=%llu no=%llu\n",
           tag, slot, (unsigned long long)w[1], (unsigned)(w3 & 0xffffffffu),
           (unsigned)((w3 >> 32) & 0xffu), (unsigned)((w3 >> 40) & 0xffffu),
           (unsigned long long)w[4], ibs, (unsigned long long)w[2], src, ring, prio,
           fence, replays, (unsigned long long)w[5], (unsigned long long)w[6],
           (unsigned long long)w[7]);
}

static void fuxiGpuJobsLog(unsigned sec)
{
    if (&native_adreno_job_time == nullptr) return;
    static uint32_t prev[8];
    uint32_t cur[8];
    for (unsigned i = 0; i < 8; ++i) cur[i] = native_adreno_job_time[i];
    uint32_t dn = cur[0] - prev[0], d8 = cur[2] - prev[2], d16 = cur[3] - prev[3], d33 = cur[4] - prev[4];
    printf("[fuxi-jobs t=%u] n=%u cp=%u o8=%u o16=%u o33=%u o100=%u max=%uus | win +n=%u +o8=%u +o16=%u +o33=%u\n",
           sec, cur[0], cur[1], cur[2], cur[3], cur[4], cur[5], cur[6], dn, d8, d16, d33);
    for (unsigned i = 0; i < 8; ++i) prev[i] = cur[i];
    if (&native_adreno_long_jobs != nullptr) {
        uint64_t sig = 1469598103934665603ull;
        for (unsigned i = 0; i < 8; ++i) {
            uint64_t no = native_adreno_long_jobs[i][7], dur = native_adreno_long_jobs[i][1];
            sig ^= no * 0x9e3779b97f4a7c15ull; sig *= 1099511628211ull;
            sig ^= dur; sig *= 1099511628211ull;
        }
        if (sig != gFuxiLongSig) {
            gFuxiLongSig = sig;
            for (unsigned i = 0; i < 8; ++i) {
                if (native_adreno_long_jobs[i][7] && native_adreno_long_jobs[i][1])
                    fuxiPrintJobRow("fuxi-job-long", i, native_adreno_long_jobs[i]);
            }
        }
    }
    if (&native_adreno_slow_jobs != nullptr) {
        uint64_t nos[16];
        int hn = 0;
        for (unsigned i = 0; i < 16; ++i) {
            uint64_t no = native_adreno_slow_jobs[i][7];
            if (no > gFuxiJobSlowLastNo) nos[hn++] = no;
        }
        for (int a = 1; a < hn; ++a) {
            uint64_t v = nos[a];
            int b = a - 1;
            while (b >= 0 && nos[b] > v) { nos[b + 1] = nos[b]; --b; }
            nos[b + 1] = v;
        }
        for (int k = 0; k < hn && k < 8; ++k) {
            for (unsigned i = 0; i < 16; ++i) {
                if (native_adreno_slow_jobs[i][7] == nos[k]) {
                    fuxiPrintJobRow("fuxi-job-slow", i, native_adreno_slow_jobs[i]);
                    break;
                }
            }
        }
        if (hn > 0) gFuxiJobSlowLastNo = nos[hn - 1];
    }
}

// Cadence of the records after `first`. Late frames are split by position after the last idle gap: a motion's first 12 frames, or
// later; pairMiss counts late frames that follow a late frame. Each late frame has one cause: the GPU fence held the flip for 4 ms
// or more; the flip was on time and the latch missed it (display); the swap request came late; the request was on time but the flip
// was not (queue); or the flip was late and the record has no request time (unknown).
struct FuxiLatchCadence {
    uint32_t hist[10];
    uint64_t cnt, sum, mx, mn, miss, gaps;
    uint32_t startFrames, startMiss, midMiss, pairMiss;
    uint32_t lateGpu, lateRequest, lateDisplay, lateQueue, lateUnknown;
    uint64_t fenceSum;
};
static void fuxiLatchCadence(const FuxiP1LatchRec *rec, uint32_t first, uint32_t n, FuxiLatchCadence &s)
{
    s = {};
    uint32_t sinceGap = 0;
    bool prevLate = false;
    for (uint32_t i = first + 1; i < n; ++i) {
        uint64_t a = rec[i - 1].latch_confirm_us, b = rec[i].latch_confirm_us;
        if (!a || b <= a) continue;
        uint64_t dt = b - a;
        if (dt > 50000ull) { ++s.gaps; sinceGap = 0; prevLate = false; continue; }
        s.sum += dt; if (dt > s.mx) s.mx = dt; if (!s.mn || dt < s.mn) s.mn = dt; ++s.cnt;
        unsigned bin = dt < 3000 ? 0 : dt < 5000 ? 1 : dt < 6500 ? 2 : dt < 7600 ? 3 :
                       dt < 9200 ? 4 : dt < 11000 ? 5 : dt < 14000 ? 6 : dt < 18500 ? 7 :
                       dt < 30000 ? 8 : 9;
        s.hist[bin]++;
        const bool isLate = dt >= 12500, isStart = s.gaps && sinceGap < 12u;
        if (isStart) ++s.startFrames;
        if (isLate) { ++s.miss; ++(isStart ? s.startMiss : s.midMiss); if (prevLate) ++s.pairMiss; }
        if (isLate) {
            const uint64_t va = rec[i - 1].validated_us, vb = rec[i].validated_us;
            const uint64_t fa = rec[i - 1].flip_submit_us, fb = rec[i].flip_submit_us;
            if (rec[i].fence_wait_us >= 4000u) ++s.lateGpu;
            else if (fa && fb > fa && fb - fa < 12500) ++s.lateDisplay;
            else if (!va || !vb) ++s.lateUnknown;
            else if (vb > va && vb - va >= 12500) ++s.lateRequest;
            else ++s.lateQueue;
        }
        s.fenceSum += rec[i].fence_wait_us;
        prevLate = isLate;
        ++sinceGap;
    }
}

// The refresh period told to the render server (patches/drivers/gop-framebuffer-refresh-period.patch). The panel runs on its own
// oscillator: 8281 to 8283 us measured over 9000 frames, not 1/120 s. With 8333 us the frames slipped 50 us each and one missed its
// vblank every 1.35 s in every movement. A little below the measured value: a slip towards the earlier side only fills the swap queue.
// Boot argument panel-period-ns overrides it.
extern "C" uint64_t native_legacy_refresh_period_ns(unsigned hz)
{
    if (hz != 120) return hz ? 1000000000ull / hz : 0;
    unsigned ns = 8276000;
    if (PE_parse_boot_argn("panel-period-ns", &ns, sizeof(ns)) && (ns < 8200000 || ns > 8400000)) ns = 8276000;
    return ns;
}

// Asked on the display's work loop before a flip (patches/drivers/gop-framebuffer-present-hold.patch): keep the frame for a later vblank?
// Rules and reasons in PresentHold.h. kern.fuxi_camera_vsync sets the divider of the camera pace, kern.fuxi_present_hold turns the
// experiment with one frame in reserve on.
extern "C" volatile uint64_t fuxi_last_input_abs; // HidInputProbe.cpp
extern "C" { volatile unsigned fuxi_camera_vsync_div = 2, fuxi_rest_vsync_div = 2, fuxi_present_hold_on = 0, fuxi_present_holds = 0; }
extern "C" bool fuxi_present_hold(uint64_t accepted, uint64_t vblank, uint64_t latch, uint64_t period, bool latching)
{
    static uint64_t since;
    uint64_t idle = 0;
    nanoseconds_to_absolutetime(2000000000ull, &idle);
    const uint64_t now = mach_absolute_time(), input = fuxi_last_input_abs;
    const bool camera = &native_h16_stats && native_h16_stats[14] != 0;
    const bool rest = fuxi_camera_rest(&since, now, input, camera, idle);
    const unsigned div = fuxi_rest_div(rest, fuxi_camera_vsync_div, fuxi_rest_vsync_div, now, input, 2 * idle);
    const bool hold = fuxi_present_pace(vblank, latch, period, latching, div) ||
                      (fuxi_present_hold_on && !latching && fuxi_present_reserve(accepted, vblank, latch, period));
    if (hold) fuxi_present_holds = fuxi_present_holds + 1;
    return hold;
}

// kern.fuxi_frames (BootDiagExport.c): cadence of the frames latched in the last window_ms of screen activity, computed when it is
// read, so that a measurement needs no live log stream. Returns the text length, or 0 when the display keeps no records.
extern "C" unsigned fuxi_frames_row(unsigned window_ms, char *out, unsigned cap)
{
    if (&native_legacy_phase1_latch_snapshot == nullptr || !out || !cap) return 0;
    const uint32_t maxRecs = 2048u;
    const uint32_t bytes = (uint32_t)(sizeof(FuxiP1Header) + maxRecs * sizeof(FuxiP1LatchRec));
    void *buf = IOMalloc(bytes);
    if (!buf) return 0;
    unsigned len = 0;
    const FuxiP1Header *hdr = (const FuxiP1Header *)buf;
    if (native_legacy_phase1_latch_snapshot(buf, bytes) >= sizeof(FuxiP1Header) &&
        __builtin_memcmp(hdr->magic, "P1DISP01", 8) == 0) {
        const FuxiP1LatchRec *rec = (const FuxiP1LatchRec *)((const uint8_t *)buf + sizeof(FuxiP1Header));
        const uint32_t n = hdr->record_count > maxRecs ? maxRecs : hdr->record_count;
        const uint64_t last = n ? rec[n - 1].latch_confirm_us : 0, win = (uint64_t)window_ms * 1000ull;
        uint32_t first = n ? n - 1u : 0u;
        while (first > 0 && rec[first - 1].latch_confirm_us && last - rec[first - 1].latch_confirm_us <= win) --first;
        FuxiLatchCadence s;
        fuxiLatchCadence(rec, first, n, s);
        const int w = snprintf(out, cap,
                               "wr=%llu last_us=%llu frames=%llu active_us=%llu max_us=%llu late=%llu gaps=%llu start=%u/%u mid=%u pair=%u hist=%u/%u/%u/%u/%u/%u/%u/%u/%u/%u cause_gpu=%u cause_req=%u cause_disp=%u cause_queue=%u cause_unk=%u fence_avg_us=%llu",
                               (unsigned long long)hdr->total_written, (unsigned long long)last, (unsigned long long)s.cnt,
                               (unsigned long long)s.sum, (unsigned long long)s.mx, (unsigned long long)s.miss,
                               (unsigned long long)s.gaps, s.startMiss, s.startFrames, s.midMiss, s.pairMiss,
                               s.hist[0], s.hist[1], s.hist[2], s.hist[3], s.hist[4], s.hist[5], s.hist[6], s.hist[7], s.hist[8],
                               s.hist[9], s.lateGpu, s.lateRequest, s.lateDisplay, s.lateQueue, s.lateUnknown,
                               (unsigned long long)(s.cnt ? s.fenceSum / s.cnt : 0));
        len = w <= 0 ? 0u : (unsigned)w >= cap ? cap - 1u : (unsigned)w;
    }
    IOFree(buf, bytes);
    return len;
}

// One late frame as "age_ms:interval/request_interval/request_to_flip/fence_wait/flip_to_latch " in us; 0 = not recorded.
static unsigned fuxiLateFrame(const FuxiP1LatchRec &p, const FuxiP1LatchRec &r, uint64_t last, char *out, unsigned cap)
{
    auto d = [](uint64_t from, uint64_t to) { return from && to > from ? (unsigned long long)(to - from) : 0ull; };
    const int w = snprintf(out, cap, "%llu:%llu/%llu/%llu/%u/%llu ", (unsigned long long)((last - r.latch_confirm_us) / 1000ull),
                           d(p.latch_confirm_us, r.latch_confirm_us), d(p.validated_us, r.validated_us),
                           d(r.validated_us, r.flip_submit_us), r.fence_wait_us, d(r.flip_submit_us, r.latch_confirm_us));
    return w <= 0 || (unsigned)w >= cap ? 0u : (unsigned)w;
}

// kern.fuxi_late (BootDiagExport.c): the late frames that kern.fuxi_frames counts, newest first, as many as fit.
extern "C" unsigned fuxi_late_row(unsigned window_ms, char *out, unsigned cap)
{
    if (&native_legacy_phase1_latch_snapshot == nullptr || !out || !cap) return 0;
    const uint32_t maxRecs = 2048u;
    const uint32_t bytes = (uint32_t)(sizeof(FuxiP1Header) + maxRecs * sizeof(FuxiP1LatchRec));
    void *buf = IOMalloc(bytes);
    if (!buf) return 0;
    unsigned len = 0;
    out[0] = 0;
    const FuxiP1Header *hdr = (const FuxiP1Header *)buf;
    if (native_legacy_phase1_latch_snapshot(buf, bytes) >= sizeof(FuxiP1Header) &&
        __builtin_memcmp(hdr->magic, "P1DISP01", 8) == 0) {
        const FuxiP1LatchRec *rec = (const FuxiP1LatchRec *)((const uint8_t *)buf + sizeof(FuxiP1Header));
        const uint32_t n = hdr->record_count > maxRecs ? maxRecs : hdr->record_count;
        const uint64_t last = n ? rec[n - 1].latch_confirm_us : 0, win = (uint64_t)window_ms * 1000ull;
        for (uint32_t i = n; i-- > 1;) {
            const uint64_t a = rec[i - 1].latch_confirm_us, b = rec[i].latch_confirm_us;
            if (!a || last - a > win) break;
            if (b <= a || b - a < 12500ull || b - a > 50000ull) continue;
            const unsigned w = fuxiLateFrame(rec[i - 1], rec[i], last, out + len, cap - len);
            if (!w) { out[len] = 0; break; }
            len += w;
        }
    }
    IOFree(buf, bytes);
    return len;
}

static void fuxiFrameTimes(const void *ctx, uint32_t i, uint64_t *request, uint64_t *latch)
{
    const FuxiP1LatchRec &r = static_cast<const FuxiP1LatchRec *>(ctx)[i];
    *request = r.validated_us;
    *latch = r.latch_confirm_us;
}

// kern.fuxi_touch_lag (BootDiagExport.c): the last 1024 touch reports joined with the frame records (TouchLatency.h), computed on read.
extern "C" unsigned fuxi_touch_lag_row(char *out, unsigned cap)
{
    if (&native_legacy_phase1_latch_snapshot == nullptr || !&native_touch_log || !&native_touch_log_count || !out || !cap) return 0;
    const volatile uint64_t *log = __atomic_load_n(&native_touch_log, __ATOMIC_ACQUIRE);
    if (!log) return 0;
    const uint32_t maxRecs = 2048u, slots = 1024u;
    const uint32_t frameBytes = (uint32_t)(sizeof(FuxiP1Header) + maxRecs * sizeof(FuxiP1LatchRec));
    const uint32_t bytes = frameBytes + slots * (uint32_t)sizeof(uint64_t);
    uint8_t *buf = (uint8_t *)IOMallocData(bytes);
    if (!buf) return 0;
    unsigned len = 0;
    uint64_t *touch = (uint64_t *)(buf + frameBytes);
    const uint32_t total = __atomic_load_n(&native_touch_log_count, __ATOMIC_ACQUIRE);
    // The oldest slots may be overwritten during the copy.
    uint32_t n = total < slots ? total : slots - 8u;
    for (uint32_t i = 0; i < n; ++i) touch[i] = log[(total - n + i) % slots];
    const FuxiP1Header *hdr = (const FuxiP1Header *)buf;
    if (native_legacy_phase1_latch_snapshot(buf, frameBytes) >= sizeof(FuxiP1Header) &&
        __builtin_memcmp(hdr->magic, "P1DISP01", 8) == 0) {
        const FuxiP1LatchRec *rec = (const FuxiP1LatchRec *)(buf + sizeof(FuxiP1Header));
        const uint32_t frames = hdr->record_count > maxRecs ? maxRecs : hdr->record_count;
        // Reports older than the frame records have nothing to join with.
        const uint64_t oldest = frames ? rec[0].validated_us : 0;
        while (n && (touch[0] >> 3) < oldest) { ++touch; --n; }
        FuxiTouchLag s;
        fuxi_touch_lag(touch, n, frames, fuxiFrameTimes, rec, &s);
        const uint32_t shown = s.taps - s.tapNoFrame;
        const int w = snprintf(out, cap,
                               "reports=%u taps=%u no_frame=%u tap_avg_us=%llu tap_max_us=%llu frames=%u age_avg_us=%llu age_max_us=%llu age=%u/%u/%u/%u/%u/%u new0=%u new1=%u new2=%u stalls=%u gap_max_us=%llu played=%u/%u",
                               n, s.taps, s.tapNoFrame, (unsigned long long)(shown ? s.tapSumUs / shown : 0),
                               (unsigned long long)s.tapMaxUs, s.frames, (unsigned long long)(s.frames ? s.ageSumUs / s.frames : 0),
                               (unsigned long long)s.ageMaxUs, s.ageHist[0], s.ageHist[1], s.ageHist[2], s.ageHist[3], s.ageHist[4],
                               s.ageHist[5], s.noNew, s.one, s.many, s.stalls, (unsigned long long)s.stallMaxUs,
                               &native_touch_play_done ? native_touch_play_done[0] : 0u, &native_touch_play_done ? native_touch_play_done[1] : 0u);
        len = w <= 0 ? 0u : (unsigned)w >= cap ? cap - 1u : (unsigned)w;
    }
    IOFreeData(buf, bytes);
    return len;
}

static void fuxiLatchDiagLog(unsigned sec)
{
    if (&native_legacy_phase1_latch_snapshot == nullptr) return;
    const uint32_t maxRecs = 2048u;
    const uint32_t bufBytes = (uint32_t)(sizeof(FuxiP1Header) + maxRecs * sizeof(FuxiP1LatchRec));
    if (!gFuxiLatchBuf) gFuxiLatchBuf = IOMalloc(bufBytes);
    if (!gFuxiLatchBuf) return;
    uint32_t got = native_legacy_phase1_latch_snapshot(gFuxiLatchBuf, bufBytes);
    if (got < sizeof(FuxiP1Header)) {
        printf("[fuxi-latch t=%u] off\n", sec);
        return;
    }
    const FuxiP1Header *hdr = (const FuxiP1Header *)gFuxiLatchBuf;
    if (__builtin_memcmp(hdr->magic, "P1DISP01", 8) != 0) {
        printf("[fuxi-latch t=%u] badmagic\n", sec);
        return;
    }
    uint32_t n = hdr->record_count;
    if (n > maxRecs) n = maxRecs;
    if (n < 2) {
        printf("[fuxi-latch t=%u] n=%u written=%llu dropped=%u\n", sec, n,
               (unsigned long long)hdr->total_written, hdr->dropped);
        return;
    }
    const FuxiP1LatchRec *rec = (const FuxiP1LatchRec *)((const uint8_t *)gFuxiLatchBuf + sizeof(FuxiP1Header));
    // Analyze the newest 1024 records (~8.5 s at 120 Hz) so idle gaps in a 2048 window cannot hide active cadence.
    FuxiLatchCadence s;
    fuxiLatchCadence(rec, n > 1024u ? n - 1024u : 0u, n, s);
    uint64_t latSum = 0, latMax = 0, latCnt = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t sub = rec[i].flip_submit_us, con = rec[i].latch_confirm_us;
        if (sub && con >= sub) {
            uint64_t l = con - sub;
            latSum += l; ++latCnt; if (l > latMax) latMax = l;
        }
    }
    uint64_t spanUs = (rec[n - 1].latch_confirm_us > rec[0].latch_confirm_us)
        ? rec[n - 1].latch_confirm_us - rec[0].latch_confirm_us : 0;
    uint64_t submitSpan = (rec[n - 1].flip_submit_us > rec[0].flip_submit_us)
        ? rec[n - 1].flip_submit_us - rec[0].flip_submit_us : 0;
    uint64_t fps10 = (s.cnt && s.sum) ? (s.cnt * 10000000ull) / s.sum : 0;
    uint64_t avg = s.cnt ? s.sum / s.cnt : 0;
    uint64_t subAvg = (n > 1) ? submitSpan / (n - 1) : 0;
    uint64_t latAvg = latCnt ? latSum / latCnt : 0;
    printf("[fuxi-latch t=%u] n=%u span=%llums fps10=%llu.%llu avg=%uus min=%uus max=%uus miss12.5=%llu gaps50=%llu hist=%u/%u/%u/%u/%u/%u/%u/%u/%u/%u sub_avg=%uus lat_avg=%uus lat_max=%uus flags=%u/%u wr=%llu drop=%u\n",
           sec, n, (unsigned long long)(spanUs / 1000ull), (unsigned long long)(fps10 / 10ull), (unsigned long long)(fps10 % 10ull),
           (unsigned)avg, (unsigned)s.mn, (unsigned)s.mx, (unsigned long long)s.miss, (unsigned long long)s.gaps,
           s.hist[0], s.hist[1], s.hist[2], s.hist[3], s.hist[4], s.hist[5], s.hist[6], s.hist[7], s.hist[8], s.hist[9],
           (unsigned)subAvg, (unsigned)latAvg, (unsigned)latMax,
           rec[n - 1].flags, rec[n - 1].vsync_hz, (unsigned long long)hdr->total_written, hdr->dropped);
    printf("[fuxi-late t=%u] start=%u/%u mid=%u/%llu pair=%u\n", sec, s.startMiss, s.startFrames, s.midMiss,
           (unsigned long long)(s.cnt - s.startFrames), s.pairMiss);
    if (&native_legacy_frame_lag != nullptr) {
        printf("[fuxi-sync t=%u] lag=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
               sec,
               (unsigned long long)native_legacy_frame_lag[0], (unsigned long long)native_legacy_frame_lag[1],
               (unsigned long long)native_legacy_frame_lag[2], (unsigned long long)native_legacy_frame_lag[3],
               (unsigned long long)native_legacy_frame_lag[4], (unsigned long long)native_legacy_frame_lag[5],
               (unsigned long long)native_legacy_frame_lag[6], (unsigned long long)native_legacy_frame_lag[7]);
        if (&native_legacy_latch_stats != nullptr)
            printf(" lst=%llu/%llu/%llu", (unsigned long long)native_legacy_latch_stats[0],
                   (unsigned long long)native_legacy_latch_stats[1], (unsigned long long)native_legacy_latch_stats[2]);
        if (&native_legacy_swapstat != nullptr)
            printf(" sw=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
                   (unsigned long long)native_legacy_swapstat[0], (unsigned long long)native_legacy_swapstat[1],
                   (unsigned long long)native_legacy_swapstat[2], (unsigned long long)native_legacy_swapstat[3],
                   (unsigned long long)native_legacy_swapstat[4], (unsigned long long)native_legacy_swapstat[5],
                   (unsigned long long)native_legacy_swapstat[9], (unsigned long long)native_legacy_swapstat[10],
                   (unsigned long long)native_legacy_swapstat[11], (unsigned long long)native_legacy_swapstat[15]);
        if (&native_legacy_c2_stats != nullptr)
            printf(" c2=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
                   (unsigned long long)native_legacy_c2_stats[0], (unsigned long long)native_legacy_c2_stats[1],
                   (unsigned long long)native_legacy_c2_stats[2], (unsigned long long)native_legacy_c2_stats[3],
                   (unsigned long long)native_legacy_c2_stats[4], (unsigned long long)native_legacy_c2_stats[5],
                   (unsigned long long)native_legacy_c2_stats[6], (unsigned long long)native_legacy_c2_stats[7]);
        printf(" e1x=%llu/%llu/%llu/%llu/%llu/%llu\n",
               (unsigned long long)native_legacy_e1_stats[0], (unsigned long long)native_legacy_e1_stats[2],
               (unsigned long long)native_legacy_e1_stats[3], (unsigned long long)native_legacy_e1_stats[4],
               (unsigned long long)native_legacy_e1_stats[7], (unsigned long long)native_legacy_e1_stats[8]);
    }
}

static void fuxiLogIokitBusy(unsigned sec, bool &quietReported) {
    IOService *root = IOService::getServiceRoot();
    const UInt32 busy = root ? root->getBusyState() : 0;
    if (!busy) {
        if (!quietReported) {
            quietReported = true;
            printf("[fuxi-iokit t=%us] quiet (busy=0) aes=%d(reg=%u kat=%u nonce=%u ops=%u) netstack=%d(open=%u prop=%u)\n",
                   sec, sheng_software_aes_state, native_aes_registered,
                   native_aes_kat_status, native_aes_nonce_key_uses, native_aes_completed,
                   fuxi_netstack_state, fuxi_netstack_opens, fuxi_netstack_props);
        }
        return;
    }
    quietReported = false;
    char line[384];
    int at = snprintf(line, sizeof(line), "[fuxi-iokit t=%us] busy=%u aes=%d(reg=%u kat=%u):",
                      sec, (unsigned)busy, sheng_software_aes_state,
                      native_aes_registered, native_aes_kat_status);
    unsigned shown = 0;
    if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
        while (OSObject *object = it->getNextObject()) {
            IOService *service = OSDynamicCast(IOService, object);
            if (!service || !service->getBusyState()) continue;
            bool busyChild = false;
            if (OSIterator *children = service->getChildIterator(gIOServicePlane)) {
                while (OSObject *child = children->getNextObject()) {
                    IOService *c = OSDynamicCast(IOService, child);
                    if (c && c->getBusyState()) { busyChild = true; break; }
                }
                children->release();
            }
            if (busyChild) continue;
            if (at < (int)sizeof(line) - 2) {
                at += snprintf(line + at, sizeof(line) - at, " %s(%s,%u,%c)",
                               service->getName(), service->getMetaClass()->getClassName(),
                               (unsigned)service->getBusyState(),
                               (service->getState() & kIOServiceMatchedState) ? 'm' : '-');
            }
            if (++shown >= 8) break;
        }
        it->release();
    }
    printf("%s\n", line);
}

extern "C" volatile uint32_t fuxi_diag_heartbeat[4] = {};

static void fuxiStallDiagThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fuxi-stall-diag");
    unsigned interval = 10;
    const bool customInterval = PE_parse_boot_argn("stall-diag", &interval, sizeof(interval));
    if (!interval) thread_terminate(current_thread());
    if (interval < 5) interval = 5;
    if (interval > 60) interval = 60;
    fuxi_diag_heartbeat[0] = 1;
    IOSleep(35000);
    unsigned sec = 35;
    bool quietReported = false;
    // Sample every 10 s during initial boot bring-up (first 6 rounds), then relax to 30 s in steady state.
    for (unsigned round = 0; ; ++round) {
        if (!customInterval && round == 6) interval = 30;
        fuxi_diag_heartbeat[0] = 2u + round * 4u;
        fuxiLogIokitBusy(sec, quietReported);
        fuxi_diag_heartbeat[0] = 3u + round * 4u;
        fuxi_stall_diag_tick(sec);
        fuxi_diag_heartbeat[0] = 4u + round * 4u;
        // fuxi probe: WiFi bring-up state (WifiProbe.cpp stats/endpoint/MHI words, layouts documented there).
        printf("[fuxi-wifi t=%us] st=%d link=%x id=%x ms=%u | ep=%d %x %x | mhi=%d %x %x %x %x %x %x %x\n", sec,
               (int)native_wifi_stats[0], native_wifi_stats[13], native_wifi_stats[15], native_wifi_stats[16],
               (int)native_wifi_ep[0], native_wifi_ep[2], native_wifi_ep[3],
               (int)native_wifi_mhi[0], native_wifi_mhi[1], native_wifi_mhi[3], native_wifi_mhi[4], native_wifi_mhi[5],
               native_wifi_mhi[6], native_wifi_mhi[7], native_wifi_mhi[8]);
        const volatile uint32_t *d = native_legacy_direct;
        printf("[fuxi-snap-io t=%us] touch n=%u raw=(%d,%d) hid=%u irq=%u/%u | dpu flips=%u boot=%u ubwc=%u/%u layers=%u fence=%u(max=%uus to=%u slow=%u) | hap=%d(%d+%d/%d) | bl=%d(pwr=%u dbv=%d tx=%d/%d rc=%d mdp=%dus st0=%x)\n",
               sec, native_touch_contacts, native_touch_last_x, native_touch_last_y,
               native_touch_hid_reports, native_touch_irq_stats[1], native_touch_irq_stats[2],
               d[0], d[8],
               &native_dpu9_ubwc_diag ? native_dpu9_ubwc_diag[5] : 0u,
               &native_dpu9_ubwc_diag ? native_dpu9_ubwc_diag[6] : 0u,
               __atomic_load_n(&gActiveMaxLayers, __ATOMIC_RELAXED),
               d[9], d[11], d[12], d[13],
               (int)native_haptics_stats[0], (int)native_haptics_stats[6],
               (int)native_haptics_stats[7], (int)native_haptics_stats[8],
               &native_backlight_stats ? (int)native_backlight_stats[0] : -99,
               native_legacy_panel_off ? 0u : 1u,
               &native_backlight_stats ? (int)native_backlight_stats[2] : -1,
               &native_backlight_stats ? (int)native_backlight_stats[7] : 0,
               &native_backlight_stats ? (int)native_backlight_stats[8] : 0,
               &native_backlight_stats ? (int)native_backlight_stats[9] : 0,
               &native_backlight_stats ? (int)native_backlight_stats[14] : 0,
               &native_backlight_stats ? (unsigned)native_backlight_stats[15] : 0u);
        {
            char gbuf[224];
            snprintf(gbuf, sizeof gbuf,
                     "[fuxi-snap-gpu t=%us] dcvs L%u chg=%u err=%u busy=%u%% tb=%u wb=%u max=%uus@%uM | latch late=%u max=%uus avg=%uus fb=%u | e1 q=%llu fb=%llu cont=%llu/%lluus irq=%llu to=%llu | gq=%llu/%llu/%llu",
                     sec,
                     native_gpu_dcvs[1], native_gpu_dcvs[2], native_gpu_dcvs[3], native_gpu_dcvs[4],
                     native_gpu_dcvs[13], native_gpu_dcvs[14],
                     native_gpu_dcvs_windows[4], native_gpu_dcvs_windows[5],
                     d[3], d[4], d[0] ? d[5] / d[0] : 0u, d[7],
                     (unsigned long long)native_legacy_e1_stats[1], (unsigned long long)native_legacy_e1_stats[5],
                     (unsigned long long)native_legacy_e1_stats[6], (unsigned long long)native_legacy_e1_stats[8],
                     (unsigned long long)native_legacy_e1_stats[12], (unsigned long long)native_legacy_e1_stats[13],
                     (unsigned long long)native_adreno_fence_wake[0], (unsigned long long)native_adreno_fence_wake[1],
                     (unsigned long long)native_adreno_fence_wake[2]);
            printf("%s\n", gbuf);
            if (&native_gpu_ifpc) {
                uint32_t ao[3] = {}, pre[26] = {};
                if (&native_gpu_ao_diag) native_gpu_ao_diag(ao);
                // Never issue live GX MMIO reads (preemptRead(0x8a0)) from stall-diag while IFPC
                // is wanted or armed: only poll native_adreno_preempt_stats when IFPC is completely off.
                if (&native_adreno_preempt_stats &&
                    native_gpu_ifpc[0] == 0u && native_gpu_ifpc[1] == 0u &&
                    (native_gpu_ifpc[2] & 3u) == 0u) {
                    (void)native_adreno_preempt_stats(pre);
                }
                printf("[fuxi-snap-ifpc t=%us] st=%u/%x off=%u/%u fw=%u/%u/%u/%u flt=%u/%x rst=%u/%u pre=%u/%u/%u/%u ao=%x/%x/%x msk=%u lf=%x/%d\n",
                       sec, native_gpu_ifpc[1], native_gpu_ifpc[2],
                       native_gpu_ifpc[3], native_gpu_ifpc[4],
                       native_gpu_ifpc[5], native_gpu_ifpc[6], native_gpu_ifpc[7], native_gpu_ifpc[8],
                       &native_gpu_fault_irq ? native_gpu_fault_irq[0] : 0u,
                       &native_gpu_fault_irq ? native_gpu_fault_irq[1] : 0u,
                       &native_gpu_restart ? native_gpu_restart[0] : 0u,
                       &native_gpu_restart ? native_gpu_restart[1] : 0u,
                       pre[0], pre[1], pre[2], pre[8],
                       ao[0], ao[1], ao[2],
                       &native_gpu_irq_masked ? native_gpu_irq_masked : 0u,
                       &native_gpu_ifpc_last_fail ? native_gpu_ifpc_last_fail[0] : 0u,
                       &native_gpu_ifpc_last_fail ? (int)native_gpu_ifpc_last_fail[1] : 0);
            }
            if (&fuxi_cpufreq_snap_line) {
                char cbuf[192];
                if (fuxi_cpufreq_snap_line(cbuf, sizeof cbuf) > 0) {
                    printf("[fuxi-snap-cpu t=%us] %s | frame=%u/%u gov=%uM/%u%%,%uM/%u%%,%uM/%u%%\n",
                           sec, cbuf,
                           &native_cpufreq_frame ? native_cpufreq_frame[0] : 0u,
                           &native_cpufreq_frame ? native_cpufreq_frame[1] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[1] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[2] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[4] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[5] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[7] : 0u,
                           &native_cpufreq_gov ? native_cpufreq_gov[8] : 0u);
                }
            }
            if (&sheng_thermal_row) {
                char tbuf[192];
                if (sheng_thermal_row(0u, tbuf, (unsigned)sizeof tbuf) > 0u) {
                    printf("[fuxi-snap-therm t=%us] %s | lvl=%u(st=%d) vskin=%d fcc=%d/%d usb=%dmV/%dmA\n",
                           sec, tbuf,
                           &sheng_thermal_pressure_level ? sheng_thermal_pressure_level : 0u,
                           &native_thermal_level_state ? (int)native_thermal_level_state : -1,
                           &native_charge_thermal_stats ? (int)native_charge_thermal_stats[1] : -1,
                           &native_charge_thermal_stats ? (int)native_charge_thermal_stats[8] : -1,
                           &native_charge_thermal_stats ? (int)native_charge_thermal_stats[9] : -1,
                           &native_charger_stats ? (int)native_charger_stats[6] : -1,
                           &native_charger_stats ? (int)native_charger_stats[7] : -1);
                }
            }
            printf("[fuxi-snap-pwr t=%us] edge=%u psci=%d/%d/%d aspm=%u/%u(%#x) ufs_ah8=%dms mm=%#x/%#x\n",
                   sec,
                   &armcpu_cpu_init_completed ? armcpu_cpu_init_completed : 0u,
                   &armcpu_psci ? (int)armcpu_psci[0] : -1,
                   &armcpu_psci ? (int)armcpu_psci[1] : -1,
                   &armcpu_psci ? (int)armcpu_psci[2] : -1,
                   &native_wifi_aspm ? native_wifi_aspm[1] : 0u,
                   &native_wifi_aspm ? native_wifi_aspm[2] : 0u,
                   &native_wifi_aspm ? native_wifi_aspm[5] : 0u,
                   &native_ufs_ah8_control ? native_ufs_ah8_control(0, 0) : -1,
                   &fuxi_mm_rail_active_mask ? fuxi_mm_rail_active_mask() : 0u,
                   &fuxi_mm_rail_clients_mask ? fuxi_mm_rail_clients_mask() : 0u);
            if (&armcpu_stats_row) {
                char pbuf[256];
                if (armcpu_stats_row(1u, pbuf, (unsigned)sizeof pbuf) > 0u) {
                    printf("[fuxi-snap-pwr t=%us] %s\n", sec, pbuf);
                }
            }
            fuxiLatchDiagLog(sec);
            fuxiGpuJobsLog(sec);
            if (&native_touch_intervals && &native_touch_rate_state) {
                const volatile uint32_t *v = native_touch_intervals;
                printf("[fuxi-touch-iv t=%u] rate=%d rc=%d sent=%d iv=%u/%u/%u/%u/%u/%u/%u/%u/%u ka=%u\n", sec,
                       native_touch_rate_state[0], native_touch_rate_state[1], native_touch_rate_state[2],
                       v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]);
            }
        }
        {
            char abuf[256];
            snprintf(abuf, sizeof abuf,
                     "[fuxi-audio t=%us] fixup=%u/%u appsync=%d/%d,%d/%d | stage=%d pd=%d st1=%d smmu=%#x amps=%#x ioa2=%d(st=%d ctl=%d buf=%d) | mic=%d(id=%#x cap=%d/%d pk=%d)",
                     sec,
                     cs_text_fixup_parsed, cs_text_fixup_applied,
                     native_appsync_lib_stage, native_appsync_lib_status,
                     native_appsync_sb_stage, native_appsync_sb_status,
                     (int)native_audio_stats[0], (int)native_audio_stats[10],
                     (int)native_audio_stats[1], (unsigned)native_audio_stats[9],
                     (unsigned)native_audio_stats[6],
                     (int)native_audio_service[0], (int)native_audio_service[1],
                     (int)native_audio_service[3], (int)native_audio_service[5],
                     (int)native_mic_stats[0], (unsigned)native_mic_stats[9],
                     (int)native_mic_capture[0], (int)native_mic_capture[3], (int)native_mic_capture[5]);
            printf("%s\n", abuf);
            if (&native_modem_probe_stats) {
                printf("[fuxi-modem t=%us] st=%d rc=%d efs=%d tftp=%d/%d/%d gnss=%u/%u/%u/%u xigua=%d/%d/%d bbfw=%d/%d/%d/%d/%d/%d/%d/%d\n",
                       sec, (int)native_modem_probe_stats[0], (int)native_modem_probe_stats[1],
                       (int)native_modem_probe_stats[2], (int)native_modem_probe_stats[3],
                       (int)native_modem_probe_stats[4], (int)native_modem_probe_stats[5],
                       &native_gnss_loc_stats ? native_gnss_loc_stats[0] : 0u,
                       &native_gnss_loc_stats ? native_gnss_loc_stats[1] : 0u,
                       &native_gnss_loc_stats ? native_gnss_loc_stats[4] : 0u,
                       &native_gnss_loc_stats ? native_gnss_loc_stats[5] : 0u,
                       &native_xigua_service ? (int)native_xigua_service[0] : -99,
                       &native_xigua_service ? (int)native_xigua_service[1] : -99,
                       &native_xigua_service ? (int)native_xigua_service[3] : -99,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[0] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[1] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[2] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[3] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[4] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[5] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[6] : -1,
                       &native_xigua_bbfw ? (int)native_xigua_bbfw[7] : -1);
                if (&native_sdx70_boot_stats) {
                    printf("[fuxi-sdx70 t=%us] st=%d err=%d assign=%d/%d pas=%d/%d/%d/%d/%d qmp=%d smp2p=%#x gl=%d srv=%d ipa=%d gsi=%#x bb=%d cx_unvoted=%d irq=%d/%d\n",
                           sec,
                           (int)native_sdx70_boot_stats[0], (int)native_sdx70_boot_stats[1],
                           (int)native_sdx70_boot_stats[2], (int)native_sdx70_boot_stats[3],
                           (int)native_sdx70_boot_stats[4], (int)native_sdx70_boot_stats[5],
                           (int)native_sdx70_boot_stats[6], (int)native_sdx70_boot_stats[7],
                           (int)native_sdx70_boot_stats[8], (int)native_sdx70_boot_stats[9],
                           (unsigned)native_sdx70_boot_stats[10], (int)native_sdx70_boot_stats[11],
                           (int)native_sdx70_boot_stats[12], (int)native_sdx70_boot_stats[13],
                           (unsigned)native_sdx70_boot_stats[14], (int)native_sdx70_boot_stats[15],
                           &native_sdx70_power_stats ? (int)native_sdx70_power_stats[1] : -1,
                           &native_sdx70_power_stats ? (int)native_sdx70_power_stats[4] : 0,
                           &native_sdx70_power_stats ? (int)native_sdx70_power_stats[5] : 0);
                }
                if (&native_ipa_init && &native_ipa_ap && &native_ipa_publish && &native_ipa_notify) {
                    printf("[fuxi-ipa t=%us] init=%d/%d/%d/%d(ok=%d err=%d) host=%d/%d/%x/%d/%d/%d cmp=%d/%d/%d ap=%d/%d/%d pub=%d/%d/%d ntf=%d/%d/%d | ctrl=%u/%u/%u(st=%u m=%u p=%u) wda=%u/%u uim=%d/%d/%d radio=%d/%d,%d/%d\n",
                           sec,
                           (int)native_ipa_init[0], (int)native_ipa_init[1], (int)native_ipa_init[2], (int)native_ipa_init[3],
                           (int)native_ipa_init[17], (int)native_ipa_init[13],
                           &native_ipa_host ? (int)native_ipa_host[0] : -1,
                           &native_ipa_host ? (int)native_ipa_host[1] : -1,
                           &native_ipa_host ? (unsigned)native_ipa_host[2] : 0u,
                           &native_ipa_host ? (int)native_ipa_host[4] : -1,
                           &native_ipa_host ? (int)native_ipa_host[5] : -1,
                           &native_ipa_host ? (int)native_ipa_host[6] : -1,
                           &native_ipa_complete ? (int)native_ipa_complete[1] : -1,
                           &native_ipa_complete ? (int)native_ipa_complete[17] : -1,
                           &native_ipa_complete ? (int)native_ipa_complete[2] : -1,
                           (int)native_ipa_ap[0], (int)native_ipa_ap[11], (int)native_ipa_ap[12],
                           (int)native_ipa_publish[0], (int)native_ipa_publish[10], (int)native_ipa_publish[11],
                           (int)native_ipa_notify[0], (int)native_ipa_notify[4], (int)native_ipa_notify[7],
                           &native_xigua_control ? native_xigua_control[0] : 0u,
                           &native_xigua_control ? native_xigua_control[1] : 0u,
                           &native_xigua_control ? native_xigua_control[2] : 0u,
                           &native_xigua_control ? native_xigua_control[3] : 0u,
                           &native_xigua_control ? native_xigua_control[4] : 0u,
                           &native_xigua_control ? native_xigua_control[5] : 0u,
                           &native_xigua_data ? native_xigua_data[10] : 0u,
                           &native_xigua_data ? native_xigua_data[11] : 0u,
                           &native_xigua_uim ? (int)native_xigua_uim[0] : -1,
                           &native_xigua_uim ? (int)native_xigua_uim[1] : -1,
                           &native_xigua_uim ? (int)native_xigua_uim[3] : -1,
                           &native_radio_status ? (int)native_radio_status[0][0] : -1,
                           &native_radio_status ? (int)native_radio_status[0][1] : -1,
                           &native_radio_status ? (int)native_radio_status[1][0] : -1,
                           &native_radio_status ? (int)native_radio_status[1][1] : -1);
                }
            }
            /* Each condition the mobile data bearer waits for (MarbleWdsOwner.inc marbleCanStart). No identifiers. */
            if (&native_xigua_wds && &native_xigua_dds && &native_xigua_nas2 && &native_xigua_nas_routes &&
                &native_xigua_wan && &native_xigua_timers && &native_xigua_socket_cookie &&
                &native_xigua_uim && &native_xigua_control && &native_radio_status) {
                const auto *w = native_xigua_wds;
                const auto *d = native_xigua_dds;
                const auto *n2 = native_xigua_nas2;
                const auto *r2 = native_xigua_nas_routes[1];
                const auto *u = native_xigua_uim;
                const auto *c = native_xigua_control;
                const auto *v = native_xigua_wan;
                printf("[fuxi-data t=%us] wds=%d adm=%d live=%d can=%d ph=%d msg=%#x rq=%d rp=%d st=%d err=%d/%d/%d rc=%d ready=%d closed=%d"
                       " | dds on=%u get=%u/%u sub=%u target=%u err=%u set=%u/%u want=%u fin=%u rej=%u\n",
                       sec, (int)w[0], (int)w[1], (int)w[2], (int)w[3], (int)w[4], (unsigned)w[5], (int)w[7], (int)w[8],
                       (int)w[11], (int)w[13], (int)w[14], (int)w[16], (int)w[21], (int)w[19], (int)w[22],
                       d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[9], d[13], d[14]);
                printf("[fuxi-data t=%us] nas2=%d/%d/%d/%d/%d route2=%#x/%d/%d rat2=%d sock=%#x/%#x uim2=%d/%d/%d"
                       " wdsq=%d/%d/%d dms=%d/%d/%d ctl=%u/%u/%u wan=%u/%u/%u/%u/%u tmr=%u/%u/%u\n",
                       sec, (int)n2[0], (int)n2[3], (int)n2[5], (int)n2[7], (int)n2[8],
                       (unsigned)r2[0], (int)r2[3], (int)r2[4], (int)r2[6],
                       (unsigned)native_xigua_socket_cookie[0], (unsigned)native_xigua_socket_cookie[1],
                       (int)u[8], (int)u[9], (int)u[10],
                       (int)native_radio_status[3][1], (int)native_radio_status[3][2], (int)native_radio_status[3][3],
                       (int)native_radio_status[0][1], (int)native_radio_status[0][2], (int)native_radio_status[0][3],
                       c[10], c[11], c[18], v[1], v[2], v[3], v[7], v[8],
                       native_xigua_timers[0], native_xigua_timers[7], native_xigua_timers[11]);
            }
            if (&native_video_stats) {
                printf("[fuxi-video t=%us] st=%d err=%d dom=%#x core=%d irq=%d fw=%d vote=%#x cc=%#x scm=%d/%#x live=%d ref=%d vtpv=%d/%d%s%s\n",
                       sec, (int)native_video_stats[0], (int)native_video_stats[1],
                       (unsigned)native_video_stats[2], (int)native_video_stats[5],
                       (int)native_video_stats[3], (int)native_video_stats[10],
                       (unsigned)native_video_stats[14], (unsigned)native_video_stats[11],
                       (int)native_video_stats[12], (unsigned)native_video_stats[13],
                       (int)native_video_stats[17],
                       &native_video_alloc ? (int)native_video_alloc[0] : 0,
                       &native_vtpv_stats ? native_vtpv_stats[0] : -9,
                       &native_vtpv_stats ? native_vtpv_stats[1] : -9,
                       (&native_video_fw_error && native_video_fw_error[0][0]) ? " fwerr=" : "",
                       (&native_video_fw_error && native_video_fw_error[0][0]) ? native_video_fw_error[0] : "");
            }
            if (&native_audio_stats) {
                printf("[fuxi-audio t=%us] st=%d err=%d tx=%d rx=%d amps=%#x lk=%#x starts=%#x svc=%d/%d mic=%d/%d\n",
                       sec, (int)native_audio_stats[0], (int)native_audio_stats[1],
                       (int)native_audio_stats[4], (int)native_audio_stats[5],
                       (unsigned)native_audio_stats[6], (unsigned)native_audio_stats[7],
                       (unsigned)native_audio_stats[14],
                       &native_audio_service ? (int)native_audio_service[0] : -1,
                       &native_audio_service ? (int)native_audio_service[1] : 0,
                       &native_mic_stats ? (int)native_mic_stats[0] : -1,
                       &native_mic_capture ? (int)native_mic_capture[3] : 0);
            }
            if (&native_camera_stats || &native_uvc_stats || &native_flash_stats) {
                printf("[fuxi-cam t=%us] cam=%d(%d/%d/%d/%d) id=%#x/%#x perr=%d/%d rpmh=%#x fr=%d/%d | uvc=%u p=%u d=%u ep=%u c=%u pr=%u/%u f=%u | flash=%d ppid=%#x apid=%d lvl=%d ma=%d st=%#x\n",
                       sec,
                       &native_camera_stats ? (int)native_camera_stats[0] : -1,
                       &native_camera_stats ? (int)native_camera_stats[2] : 0,
                       &native_camera_stats ? (int)native_camera_stats[8] : 0,
                       &native_camera_stats ? (int)native_camera_stats[9] : 0,
                       &native_camera_stats ? (int)native_camera_stats[5] : 0,
                       &native_camera_stats ? (unsigned)native_camera_stats[3] : 0u,
                       &native_camera_stats ? (unsigned)native_camera_stats[6] : 0u,
                       &native_camera_stats ? (int)native_camera_stats[4] : 0,
                       &native_camera_stats ? (int)native_camera_stats[7] : 0,
                       &native_camera_stats ? (unsigned)native_camera_stats[1] : 0u,
                       &native_camera_stats ? (int)native_camera_stats[10] : 0,
                       &native_camera_stats ? (int)native_camera_stats[11] : 0,
                       &native_uvc_stats ? native_uvc_stats[0] : 0u,
                       &native_uvc_stats ? native_uvc_stats[1] : 0u,
                       &native_uvc_stats ? native_uvc_stats[2] : 0u,
                       &native_uvc_stats ? native_uvc_stats[3] : 0u,
                       &native_uvc_stats ? native_uvc_stats[4] : 0u,
                       &native_uvc_stats ? native_uvc_stats[5] : 0u,
                       &native_uvc_stats ? native_uvc_stats[6] : 0u,
                       &native_uvc_stats ? native_uvc_stats[7] : 0u,
                       &native_flash_stats ? (int)native_flash_stats[0] : -1,
                       &native_flash_stats ? (unsigned)native_flash_stats[1] : 0u,
                       &native_flash_stats ? (int)native_flash_stats[2] : -1,
                       &native_flash_stats ? (int)native_flash_stats[5] : 0,
                       &native_flash_stats ? (int)(native_flash_stats[6] / 1000) : 0,
                       &native_flash_stats ? (unsigned)native_flash_stats[9] : 0u);
                if (&native_camera_hw_stats || &native_cam_pil_stats) {
                    printf("[fuxi-cam-hw t=%us] hw=%d smmu=%d icp=%d cdm=%d ife=%d ipe=%d bps=%d zc=%d drop=%d afd=%dHz ois=%d eis=%d pil=%d(rc=%d,x0=%d,x1=%#x,n=%d)\n",
                           sec,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[0] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[1] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[2] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[3] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[4] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[5] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[6] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[7] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[8] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[9] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[10] : 0,
                           &native_camera_hw_stats ? (int)native_camera_hw_stats[11] : 0,
                           &native_cam_pil_stats ? (int)native_cam_pil_stats[0] : -1,
                           &native_cam_pil_stats ? (int)native_cam_pil_stats[1] : 0,
                           &native_cam_pil_stats ? (int)native_cam_pil_stats[2] : 0,
                           &native_cam_pil_stats ? (unsigned)native_cam_pil_stats[3] : 0u,
                           &native_cam_pil_stats ? (int)native_cam_pil_stats[5] : 0);
                }
            }
            if (&native_h16_stats) {
                printf("[fuxi-h16 t=%us] st=%d plat=%#x open=%d pwr=%d ext=%d(last=%d) cmd=%d(op=%#x) buf=%d/%d run=%d/%d map=%d strb=%d m=%#x sr=%d\n",
                       sec,
                       (int)native_h16_stats[0], (unsigned)native_h16_stats[1],
                       (int)native_h16_stats[2], (int)native_h16_stats[3],
                       (int)native_h16_stats[4], (int)native_h16_stats[13],
                       (int)native_h16_stats[5], (unsigned)native_h16_stats[12],
                       (int)native_h16_stats[6], (int)native_h16_stats[7],
                       (int)native_h16_stats[8], (int)native_h16_stats[9],
                       (int)native_h16_stats[10], (int)native_h16_stats[11],
                       (unsigned)native_h16_stats[14], (int)native_h16_stats[15]);
                static uint32_t lastH16DiagSeq = 0u;
                if (&fuxi_apple_h16_get_diag_ring && native_h16_stats[4] > 0) {
                    FuxiH16DiagEntryMirror ring[16];
                    uint32_t cnt = fuxi_apple_h16_get_diag_ring(ring, 16u);
                    if (cnt > 0u && ring[cnt - 1u].seq != lastH16DiagSeq) {
                        uint32_t start = (cnt > 8u) ? (cnt - 8u) : 0u;
                        printf("[fuxi-h16-ring t=%us]", sec);
                        for (uint32_t idx = start; idx < cnt; ++idx) {
                            printf(" #%u:%c%#x(c%u)=%#x",
                                   ring[idx].seq,
                                   ring[idx].is_cisp ? 'C' : 'S',
                                   (unsigned)ring[idx].sel_or_op,
                                   (unsigned)ring[idx].channel,
                                   (unsigned)ring[idx].rc);
                        }
                        printf("\n");
                        lastH16DiagSeq = ring[cnt - 1u].seq;
                    }
                }
            }
        }
        IOSleep(interval * 1000u);
        sec += interval;
    }
    thread_terminate(current_thread());
}

static void fuxiDpuDiagThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "fuxi-dpu-diag");
    static constexpr unsigned kDelaysMs[3] = {5000, 70000, 30000};
    unsigned elapsed = 0;
    fuxi_diag_heartbeat[1] = 1;
    for (unsigned i = 0; i < 3; ++i) {
        IOSleep(kDelaysMs[i]);
        elapsed += kDelaysMs[i] / 1000u;
        fuxi_diag_heartbeat[1] = 2u + i * 2u;
        fuxiDpuDiagLog(elapsed);
        fuxi_diag_heartbeat[1] = 3u + i * 2u;
    }
    thread_terminate(current_thread());
}

static void fuxiDisplayDiagThread(void *, wait_result_t) {
    // Only switch to text console if zero frames have transferred (CPU copy or DPU9 direct scanout) after 45 s.
    fuxi_diag_heartbeat[2] = 1;
    IOSleep(45000);
    for (unsigned round = 0; round < 2; ++round) {
        if (native_legacy_transfer_calls != 0 || native_legacy_direct[0] != 0) {
            fuxi_diag_heartbeat[2] = 100u + round;
            break;
        }
        fuxi_diag_heartbeat[2] = 2u + round;
        const unsigned sec = round == 0 ? 45 : 75;
        if (round == 0) {
            disableConsoleOutput = FALSE;
            PE_initialize_console(nullptr, kPETextMode);
        }
        PE_Video v = {};
        int vrc = PE_current_console(&v);
        printf("\n=== fuxi-display-diag (t=%us, xfer=0) ===\n", sec);
        printf("display: stage=%u meta=%d init=%u surf=%d/%u dt=%u probe=%u start=%u scale=%d\n",
               native_legacy_stage, native_legacy_meta_status, native_legacy_init_result,
               native_legacy_surface_status, native_legacy_surface_found, native_legacy_dt_attached,
               native_legacy_probe_match, native_legacy_start_result, native_legacy_unit_scale_status);
        printf("video: rc=%d base=%llx disp=%lu row=%lu %lux%lu depth=%lu gop=%llx/%llu (%ux%u)\n",
               vrc, (unsigned long long)v.v_baseAddr, (unsigned long)v.v_display, (unsigned long)v.v_rowBytes,
               (unsigned long)v.v_width, (unsigned long)v.v_height, (unsigned long)v.v_depth,
               (unsigned long long)native_legacy_gop_physical, (unsigned long long)native_legacy_gop_bytes,
               native_legacy_gop_width, native_legacy_gop_height);
        printf("aks: stage=%u status=0x%x opens=%u calls=%u | watchdog_policy=%d\n",
               native_keyevents_stage, (unsigned)native_keyevents_status,
               native_aks_opens, native_aks_calls, sheng_watchdog_policy_status);
        printf("gpu: stage=0x%x metal=%u done=%u addon=%d/0x%x zap=%d(%d,%d,%d,%d)\n",
               native_gpu_power_stage, native_gpu_metal_stage, native_gpu_probe_done,
               native_gpu_addon_stage, (unsigned)native_gpu_addon_status,
               native_gpu_zap[0], native_gpu_zap[1], native_gpu_zap[3], native_gpu_zap[5], native_gpu_zap[7]);
        for (unsigned slot = 2; slot < 8; ++slot) {
            if (boot_progress_ext[slot][0]) printf("gpu-row[%u]: %.47s\n", slot, boot_progress_ext[slot]);
        }
        if (round == 0) IOSleep(30000);
    }
    thread_terminate(current_thread());
}

void native_legacy_display_late_probe(void) {
    // First: register SoftwareAES (IOAESAccelerator), IONetworkStack, PMK8550 RTC, and DPU 9.0 locked-120Hz backend.
    sheng_software_aes_probe();
    fuxi_network_stack_probe();
    if (&sheng_board_clock_probe) sheng_board_clock_probe();
    if (&qcom_dpu9_fuxi_backend_probe) qcom_dpu9_fuxi_backend_probe();
    {
        thread_t thread = nullptr;
        if (kernel_thread_start(fuxiDisplayDiagThread, nullptr, &thread) == KERN_SUCCESS) {
            fuxi_diag_heartbeat[3] |= 4u;
            thread_deallocate(thread);
        }
    }
    native_keystore_probe();
    if (&unixnu_fairplay_pager_init) unixnu_fairplay_pager_init();
    if (&fuxi_m2m_probe) fuxi_m2m_probe();
    IOService *display = pendingLegacyDisplay;
    if (!display) { native_legacy_display_checkpoint(); return; }
    pendingLegacyDisplay = nullptr;
    native_legacy_surface_status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    OSDictionary *matching = OSDictionary::withCapacity(1);
    {
        const OSObject *names[] = {OSString::withCString("IOCoreSurfaceRoot"), OSString::withCString("IOSurfaceRoot")};
        OSArray *list = names[0] && names[1] ? OSArray::withObjects(names, 2) : nullptr;
        if (!matching || !list || !matching->setObject(gIONameMatchKey, list)) OSSafeReleaseNULL(matching);
        OSSafeReleaseNULL(list);
        for (const OSObject *name : names) if (name) name->release();
    }
    IOService *surface = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    native_legacy_surface_found = surface != nullptr;
    OSSafeReleaseNULL(surface);
    OSSafeReleaseNULL(matching);
    PE_Video video = {};
    if (!native_legacy_surface_status && native_legacy_surface_found && !PE_current_console(&video) &&
        video.v_baseAddr && video.v_width && video.v_height && video.v_depth == 32 &&
        !video.v_rotate && video.v_width <= 16384 && video.v_height <= 16384 &&
        video.v_rowBytes >= video.v_width * 4 && video.v_rowBytes <= UINT64_MAX / video.v_height) {
        native_legacy_video_base = video.v_baseAddr;
        native_legacy_video_bytes = video.v_rowBytes * video.v_height;
        native_legacy_stage = 4;
        IOService *nub = new IOService;
        native_legacy_nub = (uintptr_t)nub;
        bool nubAttached = false, nubStarted = false, attached = false, started = false;
        IORegistryEntry *displayTreeParent = nullptr;
        bool dtAttached = false;
        IOService *parent = IOService::getResourceService();
        IODeviceMemory *memory = IODeviceMemory::withRange(video.v_baseAddr, video.v_rowBytes * video.v_height);
        OSArray *ranges = OSArray::withCapacity(1);
        if (nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);
            nub->setDeviceMemory(ranges);
            nub->setName("NativeGOPFramebuffer");
            nubAttached = nub->attach(parent);
            if (nubAttached) nubStarted = nub->start(parent);
            if (nubStarted) {
                unsigned phase = 0;
                PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
                if (phase == 4) {
                    displayTreeParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
                    const char type[] = "display-subsystem";
                    OSData *data = OSData::withBytes(type, sizeof(type));
                    if (displayTreeParent && data && nub->setProperty("device_type", data)) {
                        // Xiaomi 13 (fuxi) 6.36" panel active width is 66.28 mm (1080x2400 -> 414 ppi,
                        // 1125x2436 -> 431 ppi, 1206x2622 V57AP virtual canvas -> 462 ppi). Derive
                        // dot-pitch from the actual active console width (video.v_width, overridable
                        // via fuxi-canvas=) so IOMFB, MobileGestalt main-screen-pitch, and
                        // UIScreen._nativePointsPerMillimeter match hardware.
                        unsigned canvasW = static_cast<unsigned>(video.v_width);
                        PE_parse_boot_argn("fuxi-canvas", &canvasW, sizeof(canvasW));
                        if (!canvasW || canvasW > 16384u) canvasW = static_cast<unsigned>(video.v_width);
                        const uint32_t dotPitch = (canvasW * 254u + 331u) / 663u;
                        if (OSData *pitchData = OSData::withBytes(&dotPitch, sizeof(dotPitch))) {
                            nub->setProperty("dot-pitch", pitchData);
                            pitchData->release();
                            printf("NativeLegacyDisplay: dot-pitch=%u ppi (canvasW=%u)\n", dotPitch, canvasW);
                        }
                        nub->setName("gop-display", gIODTPlane);
                        dtAttached = nub->attachToParent(displayTreeParent, gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);
                    native_legacy_dt_attached = dtAttached;
                }
                if (phase == 3) {
                    IOService *presenter = native_gop_presenter_create();
                    bool presenterAttached = false;
                    if (presenter && presenter->init() && (presenterAttached = presenter->attach(nub)) && presenter->start(nub)) {
                        activeGOPPresenter = presenter;
                        activeGOPNub = nub;
                        nub = nullptr;
                        nubAttached = false;
                        nubStarted = false;
                    } else {
                        if (presenterAttached) presenter->detach(nub);
                        OSSafeReleaseNULL(presenter);
                    }
                } else {
                    SInt32 score = 0;
                    native_legacy_probe_match = (phase != 4 || dtAttached) && display->probe(nub, &score) == display;
                    if (native_legacy_probe_match) attached = display->attach(nub);
                    if (attached) {
                        native_legacy_stage = 5;
                        started = display->start(nub);
                        native_legacy_start_result = started;
                    }
                    if (started && phase == 4) {
                        activeLegacyDisplay = display;
                        activeGOPNub = nub;
                        native_legacy_stage = 10;
                        if (OSObject *nlObj = display->copyProperty("IOMFBNumLayers")) {
                            if (OSDictionary *nlDict = OSDynamicCast(OSDictionary, nlObj)) {
                                if (OSNumber *maxNum = OSDynamicCast(OSNumber, nlDict->getObject("MaxNumLayers"))) {
                                    __atomic_store_n(&gActiveMaxLayers, maxNum->unsigned32BitValue(), __ATOMIC_RELEASE);
                                }
                            }
                            nlObj->release();
                        }
                        {
                            unsigned gpu = 0;
                            PE_parse_boot_argn("fb-gpu", &gpu, sizeof gpu);
                            if (gpu == 1) {
                                IOService *handoff = native_gop_presenter_create();
                                IOService *home = IOService::getResourceService();
                                bool handoffAttached = false;
                                if (handoff && home) native_gop_presenter_set_source(handoff, nub);
                                if (handoff && home && handoff->init() && (handoffAttached = handoff->attach(home)) && handoff->start(home))
                                    gpuHandoffPresenter = handoff;
                                else {
                                    if (handoffAttached) handoff->detach(home);
                                    OSSafeReleaseNULL(handoff);
                                }
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        if (!__atomic_load_n(&gDisplayPmAsyncCall, __ATOMIC_ACQUIRE)) {
                            thread_call_t pmCall = thread_call_allocate_with_options(
                                fuxiDisplayPmAsync, nullptr, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
                            __atomic_store_n(&gDisplayPmAsyncCall, pmCall, __ATOMIC_RELEASE);
                        }
                        native_legacy_display_checkpoint();
                        // Start SM8550 TSENS thermal sampler and 3-domain EPSS CPU/L3/LPDDR5X governor before GPU & launchd.
                        {
                            unsigned dpuMode = 0, dpuScanout = 2;
                            PE_parse_boot_argn("dpu", &dpuMode, sizeof(dpuMode));
                            PE_parse_boot_argn("dpu-scanout", &dpuScanout, sizeof(dpuScanout));
                            if (dpuMode || dpuScanout) {
                                thread_t dpuDiag = nullptr;
                                if (kernel_thread_start(fuxiDpuDiagThread, nullptr, &dpuDiag) == KERN_SUCCESS) {
                                    fuxi_diag_heartbeat[3] |= 1u;
                                    thread_deallocate(dpuDiag);
                                }
                            }
                            thread_t stallDiag = nullptr;
                            if (kernel_thread_start(fuxiStallDiagThread, nullptr, &stallDiag) == KERN_SUCCESS) {
                                fuxi_diag_heartbeat[3] |= 2u;
                                thread_deallocate(stallDiag);
                            }
                        }
                        sheng_thermal_probe();
                        sheng_thermal_level_probe();
                        sheng_cpufreq_probe();
                        // Bring up Adreno 740 and publish AGXAccelerator BEFORE launchd/backboardd starts
                        // so CARenderServer discovers Metal on its very first IOServiceMatching("IOAcceleratorES").
                        sheng_gpu_power_probe();
                        for (unsigned tick = 0; tick < 32 && !native_gpu_probe_done && native_gpu_metal_stage < 5; ++tick) {
                            IOSleep(250);
                        }
                        if (&sheng_video_probe) sheng_video_probe();
                        // Mark any asynchronously-published UFS block storage windows as Internal before userspace starts.
                        native_source_storage_mark_internal();
                        // Bring up Xiaomi 13 ST FTM5 touch controller and V57AP IOHIDDevice digitizer before backboardd starts.
                        native_touch_probe();
                        native_hid_input_probe();
                        return;
                    }
                }
            }
        }
        native_legacy_stage = 6;
        finishUnitScalePolicy(false);
        if (started) display->stop(nub);
        if (attached) display->detach(nub);
        if (dtAttached) nub->detachFromParent(displayTreeParent, gIODTPlane);
        if (nubStarted) nub->stop(parent);
        if (nubAttached) nub->detach(parent);
        OSSafeReleaseNULL(ranges);
        OSSafeReleaseNULL(memory);
        OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage = 7;
    display->release();
    native_legacy_released = 1;
    native_legacy_stage = 8;
    native_legacy_display_checkpoint();
}
}
