# Temporary patches & compatibility ledger

Living record of temporary workarounds, compatibility shims, and Apple-binary
fixups carried by the `fuxi` iOS 27 port. The goal is a native port: every
workaround here must have a native replacement and a concrete removal test so
shims do not silently accumulate into permanent architecture.

**Policy**

- New temporary workaround = new entry in this file in the same commit.
- Every entry names the exact location, why the real fix cannot land yet, and
  the exit criterion used to remove it.
- If a fix would require stacking another shim on top of an existing shim, stop
  and rework the underlying model instead.
- A workaround is retired only after hardware verification; move it to
  `Retired` with the removing commit.

**Status values:** `Active` (in the image), `Open` (known issue, no workaround
yet), `Retired`.

## Active workarounds and compatibility shims

| ID | Area | Location | Current workaround | Why temporary | Native replacement / exit criterion |
| --- | --- | --- | --- | --- | --- |
| P-001 | Baseband QMI Voice | `drivers/QcomSdx70Baseband/commcenter/coachz_baseband.cpp`, `commcenter/MarbleVoiceBindings.inc`, `commcenter/MarbleTelephony.inc` (commits `418218e`, `c234575`, `ce5ba67`) | Extra CommCenter host Voice clients per subscription get a local `Bind Subscription` and `Indication Register` success, and their QMI call-control requests/responses are transaction-remapped through the single modem-bound primary client. Aliased `Dial Call`/`Answer Call` requests feed `mvSent`/`mvResponse` so the native call lease and VCPM audio grant still run. Internal MTCalls `0x2e` indications are mirrored to the primary host Voice client through the normal formatter/`mvNoteHost` path, with direct/mirrored dedup by raw SDU hash. | Stock iOS CommCenter opens more host Voice clients per subscription than the SDX70 QMI Voice service accepts (one host binding per subscription alongside internal MTCalls); neither CommCenter nor modem firmware can be changed. SDX70 can also deliver Call Status only to the internal bridge MTCalls client instead of the host after aliasing. | Replace the alias/mirror with a proper QMI Voice proxy in the bridge that keeps independent per-host client state over the modem's single bound client without per-message transaction/port rewriting or indication mirroring. Exit after both MO and MT call control + audio pass hardware tests with no alias/mirror path needed. |
| P-002 | Camera / CoreImage | `board.toml` `[payload.runtime.launchd_job_environment."com.apple.cameracaptured"]`: `CI_SKIP_PREWARMING_SDOF_RENDERING=1` | Skips boot-time CoreImage SDOF/portrait prewarming in `cameracaptured`. | Boot prewarm compiles thousands of kernels on CPU (measured sustained ~100% of one core in `cameracaptured`); skipping it did not eliminate the CPU hog or fix the black preview. | Fix the camera/ISP/CoreImage render path (including `warpFrameWithBlendingWeight`/LTM AIR shader failures) so prewarm completes cheaply and preview works. Exit when `cameracaptured` idle CPU/thermal is normal without this env override. |
| P-007 | Sensors / sysfs seed | `drivers/QcomQshSensors/SensorsRpc.c` (commits `12b0308`, `88f29fd`) | Seeds SM8550 `/sys/devices/soc0` defaults and persist registry directories when absent from `sensors-pack.bin`. | `sensor_process` (`sns_registry_sensor`) crashed and dropped PMIC_RTR_ADSP_APPS when `/sys/devices/soc0/hw_platform` was absent. | Publish real SoC/platform attributes through the proper kernel/sysfs or SSC pack path, or confirm pack carries them; exit once sensors and proximity work without synthetic seeding. |
| P-009 | Cellular Voice Audio | `package/AudioProbe.cpp`, `package/FuxiVoiceGraphData.h`, `drivers/QcomCs35l41Audio` (`7642edc`, `a983967`, `9050fdc`, `0118131`, `6384d34`, `60cc4cc`) | AudioProbe embeds stock Tutu ACDB RX/TX graph open/cal/persist/close payloads and sends them out-of-band over GPR, drives VCPM VSID/TX-channel/CAL-key/TDM/CODEC_DMA/HW-endpoint-format configs from `QcomFuxiAudioRt` (the stock GSL/PAL dynamic SET_CFG sequence: RX MFC output format on 0x465b/0x4411 or 0x448d/0x41c5, dynamic `HW_EP_MF_CFG` on the TDM sink and CODEC_DMA source, TX_CH=2, CODEC_DMA mask 0x0a, and the three AP-side VCPM CAL_KEYS), and quiesces/closes normal MIC/CAPTURE graphs before opening voice TX graphs. `rtGprSend` also waits synchronously for each in-band APM basic result (GSL PREPARE→result→START ordering) and records `GRAPH_START` failures for a boot-time START probe; a failed `GRAPH_START` is retried up to twice with a fresh token and a 5 ms pause after the synchronous result wait. | Userspace AudioReach PAL / audio HAL routing is not operational on this port yet; cellular calls need the APM VCPM graphs configured from the kernel to bring up the CS35L41 TDM downlink and WCD9385 CODEC_DMA TX3 uplink. | Replace kernel-side ACDB payload injection and VCPM sequencing with a native AudioReach/ACDB loader service and remove the OOB graph payloads from AudioProbe. Exit after MO/MT calls with handset, speakerphone, and microphone audio hardware-verified on the native path. |
| P-010 | Camera daemon | removed in latch106 | `com.apple.cameracaptured` runs again. | Idle it takes about 0.9 % of a core (2 Jan 2027); the loop is gone. | Done. |
| P-011 | PosterBoard | removed in latch107 (not run yet) | `com.apple.PosterBoard` runs again: wallpaper and lock screen editing. | It was off since latch23 because poster extensions aborted with `CAMetalLayerInvalid: unsupported extended range format`. NativeMetal has these formats since 80333c5 (28 Dec 2026). | Watch for poster extension crashes and resets; `disable-jobs=com.apple.PosterBoard` turns it off again. |
| P-012 | Boot background indexing storm | `package/BootWatchdogPolicy.c` `always_disabled_jobs` temporary section: `com.apple.mediaanalysisd`, `com.apple.photoanalysisd`, `com.apple.momentsd`, `com.apple.duetexpertd`, `com.apple.coreduetd`, `com.apple.siriinferenced`, `com.apple.siriknowledged`, `com.apple.siriactionsd`, `com.apple.biomesyncd`, `com.apple.coresymbolicationd`, `com.apple.callintelligenced` | Disables photo/media analysis, suggestions/biome and Shortcuts/Call-Intelligence background indexing daemons that run on every boot. | Latch22 showed the first ~4 minutes burning 3–4 CPU cores at 90–95 °C (thermal lvl2, charge throttled) dominated by these jobs (mediaanalysisd 36%, momentsd 24%, BackgroundShortcutRunner 20%, duetexpertd 11%); this caused first-boot/app-launch lag. | Re-enable selectively once indexing has proper throttling/cache warm-up and boot stays below ~80 °C without frame drops. |
| P-003 | GPU / NativeMetal GMEM 1X | `board.toml` launchd env `NATIVE_METAL_PREFER_GMEM_1X=1` for `backboardd`/`SpringBoard`/`PosterBoard`/`iconservicesagent` | Forces 1x compositor render passes to stay in on-chip GMEM (reinstated in latch24). | Latch23 telemetry showed fence-slow +126 / e1 timeout +23 / GPU max 11.8–16.7 ms @680 MHz during Maps/app launches with upstream NativeMetal defaults; latch20 with this env had a smoother compositor. | Remove once NativeMetal chooses GMEM for 1x passes natively and frame pacing stays clean without the env. |
| P-004 | GPU / display sync | `board.toml` same launchd env: `NM_DISABLE_PRE_VSC_FB_GUARD=1` | Disables the pre-VSC framebuffer guard in NativeMetal emission (reinstated in latch24). | Guard previously caused display timing stalls on fuxi; remains disabled while GPU-DPU sync is stabilized. | Fix GPU-DPU fence/scanout timing so the guard can stay enabled, then remove. |
| P-005 | CoreAnimation / compositor | `board.toml` `backboardd` env `CA_DISABLE_DETACHED=1` | Disables CoreAnimation detached rendering in backboardd (reinstated in latch24). | Host-verified backboardd compositing workaround; latch23 app-launch drops suggest keeping it while compositor timing is tuned. | Verify detached rendering with NativeMetal/display sync, fix root cause, then remove. |
| P-008 | Apple shared-cache binary fixups | `board.toml` `[payload] text_fixups` (see table below) | Static dyld shared cache byte patches for V57AP `24A446`. | Binary patches are OS-build-specific and bypass Apple API/driver contracts; some may be replaceable by drivers, profiles, or runtime configuration. | Review each fixup below; replace with driver/device-tree/profile behavior where feasible, otherwise keep only with a per-build rebase test. |
| P-013 | AppleAuthStore / Anisette resync | `patches/drivers/fuxi-apple-auth-store-resync-throttle.patch` applied to `drivers/AppleAuthStore` (`6078d22`) | The four `syncWithSIMData:` hooks report a successful resync at most once per 10 minutes and otherwise return `NO` instead of falling back to the original method. | `6078d22` dropped the guard of `d2f55f1`; without it `akd` signs in again at once after a resync that succeeded and loops (one TLS sign-in per second, 8 % of a core, measured on `d2f55f1`). | Remove when `UniXNU/AppleAuthStore` main carries the resync throttle again (or a resync no longer loops); then drop the workflow patch step. |

### P-008 shared-cache `text_fixups` detail

| Fixup | Framework / symbol | Purpose | Native exit path |
| --- | --- | --- | --- |
| P-008a | QuartzCore `-[CASecureIndicatorLayer _copyRenderLayer:layerFlags:commitFlags:]` | Avoid secure-indicator render-layer failure on fuxi. | Reproduce via native GPU/secure-layer path or profile; remove if layer renders natively. |
| P-008b | UIKitCore dictation (`isDictationLanguageEnabled`, `UIDictationController init`, `postNotificationName:userInfo:`) | 3 patches taming dictation paths on this port. | Re-evaluate with native keyboards/dictation services; replace with profile/plist configuration if possible. |
| P-008c | VirtualAudio (7 patches) | Bypass built-in speaker protection paths and fix `IsVirtualized()` handling for AID8023/V57AP audio. | Provide proper virtual/real audio device properties in NativeIOA2Audio/CoreAudio; validate speaker/mic with unpatched VirtualAudio, then remove. |
| P-008d | `dasd` `-[_APRSMLFreezerRecommendation loadModel]` | Branch to clean epilogue when `freezer_app_ranking_model.mlmodelc` is absent (prevents nil NSURL crash). | Ship/provide the model in the image or disable the feature via configuration; remove branch patch. |
| P-008e | WeatherUI `-[MetalDeviceInfo supportXR10ForDevice:]` and `supportXR10` | Force `false` because Adreno 740 has no XR10 hardware. | Report the capability from NativeMetal/driver or profile so WeatherUI chooses sRGB naturally; remove binary patch. |

## Open issues (no workaround recorded yet)

If a temporary workaround is added for any of these, give it a `P-xxx` entry
above in the same change.

- **Camera preview is black:** sensors and H16ISP streams probe; live preview
  stays black. Logs also show `warpFrameWithBlendingWeight`/LTM AIR compile
  errors and `ShaderPreloader Deferred shader copy failed`. Target: real sensor
  frames through the native ISP/Metal path, no overlays/static fallbacks.
- **cameracaptured CPU hog:** `cameracaptured` still consumes one core at
  ~100% even with `CI_SKIP_PREWARMING_SDOF_RENDERING=1`. Target: fix prewarm
  graph/render cost, then remove P-002.
- **WebKit/Safari display-swap freeze:** some video pages trigger a display-swap
  freeze (`verify_swap`); separate display/WebKit fix pending.
- **5G:** auto mode stays on LTE and does not switch to 5G yet.
- **Thermal/GPU power telemetry:** iOS-side thermal telemetry incomplete;
  compositor/GPU power tuning ongoing.
- **In-call voice hardware validation:** earpiece/speaker/mic/proximity
  end-to-end tests pending. latch9 boot self-test opened/calibrated/registered
  the RX handset graph (status=0) but TX_HANDSET graph open returned APM
  status=1 (EFAILURE), so DUPLEX never started and calls had no audio; latch10
  closed the normal MIC/CAPTURE graphs before voice bring-up, gave voice its
  own GPR source port, moved capture slots off the OOB scratch window, and
  still saw APM status=1 for both TX_HANDSET and TX_SPEAKER (RX graphs both
  status=0, RX close now status=0). latch11 tried 16 TX GRAPH_OPEN payload
  transforms (VCPM-last/canonical ordering, dangling MODULE_CONN pruning,
  merged/single/stripped VCPM) plus TX-only open; all returned APM status=1.
  latch12 diagnostic tests alternate handset TX GKVs (#316/#317/#318/#319/#491),
  alternate speaker TX GKVs (#308-#312), and isolated #315 subgraphs 0x3f/0x3e/0x39
  to find which graph payload this APM firmware accepts (latch12's build failed
  on BootLog compile errors; probe data is now wired in latch15).
  latch13/latch14 added an APM graph validator sanitizer (variant 16): drop
  data connections and control links with endpoints outside the open payload,
  drop duplicate output/input/control ports, keep VCPM `iid=4` voice-config
  params. Sanitized RX_H (len 3464) opens/calibrates/registers/closes with
  status=0; sanitized TX_H (len 3280), TX-only sanitized open and all 16 other
  TX payload transforms still return APM status=1 (EFAILURE), so DUPLEX never
  starts. The phone's real HyperOS 4 ACDB was pulled and its voice GKVs are
  byte-identical to the local Tutu ACDB copy used for the blobs. latch15 reads
  the OOB payload back after failed opens: APM writes no per-param error_code
  for TX GRAPH_OPEN failures (bad=0; close failures do get err=1), so rejection
  happens after payload parsing at container/module creation. Isolated #315
  probes: SG 0x3f and SG 0x39 open/close status=0, SG 0x3e alone fails.
  Alternate GKV probes: TX handset #316 (SGs 0x3f/0xb1/0x39) and speaker #308
  (SGs 0x3f/0xaf/0x03) open/close status=0; #317/#318/#319/#491/#309-#312
  stay status=1. latch16 switches the TX handset/speaker payloads and
  subgraph lists to #316/#308 with their non-persistent cal + persist CAL_TABLE
  blobs from the same ACDB. latch16 selftest: all TX open/cal/persist
  (3696/17704 handset, 3696/17512 speaker) return status=0 and VCPM/TDM/
  CODEC_DMA SET_CFG all status=0, but in-band START still fails on RX handset
  (status=1) and TX speaker (status=1); a real MO call on SIM2 reached DUPLEX
  and open/cal/persist/SET_CFG all returned 0, yet RX START tok63 returned
  status=1 while TX START tok65 returned 0, so the call had no downlink audio.
  latch17 makes `rtGprSend` wait synchronously for every in-band APM basic
  result before returning (matching GSL command ordering) and, only when a TX
  or RX `GRAPH_START` fails, runs an isolated START probe at boot (rx/tx solo,
  handset/speaker pair with retries, full 3-blob persist registration).
  latch17 result: serialization alone did not change START outcomes (selftest
  RX_H START 1, TX_H 0, RX_S 0, TX_S 1; live SIM2 call RX_H START tok63 1,
  TX_H START tok65 0, switch to speaker TX_S START tok88 1), but the probe
  showed the graph payloads are valid: in `hs_pair` and `spk_pair` both first
  STARTs returned status=1 and an immediate retry with a fresh token returned
  status=0 for both RX and TX. latch18 retries a failed `rtGprSend`
  `GRAPH_START` up to twice (fresh `0x75xxxxxx` token, 5 ms pause) before
  recording `gVoiceStartFail`. latch18 result: retries returned status=0 on
  both the boot selftest and the live SIM2 call (RX_H START 1 -> retry 0,
  TX_H 0, speaker switch TX_S START 1 -> retry 0), yet the call stayed silent.
  Checking stock PAL (`ConfigSessionAlsaVoice`/`SessionAlsaVoice`) against the
  Tutu ACDB tags showed two missing runtime configs: `build_rx_mfc_payload`
  sends `PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT` (0x08001024) to the two RX MFC
  modules tagged PER_STREAM_PER_DEVICE_MFC (RX_H 0x465b / RX_S 0x448d) and
  TAG_DEVICE_PP_MFC (RX_H 0x4411 / RX_S 0x41c5) with 48 kHz/24-bit/1ch (C)
  handset or 2ch (L,R) speakerphone format, and `payloadCalKeys` sends only
  the three AP-side VCPM CAL_KEYS (volume level/vol boost/BWE). latch19 adds
  the MFC output-format SET_CFG on each RX graph open, trims VCPM CAL_KEYS to
  PAL's 3-key payload, and adds GPR payload decodes (VSID/TX_CH/CAL_KEYS/MFC
  cfg) plus 2 s CS35L41 PLL/IRQ status telemetry during active voice phases.
  latch19 result: the boot selftest and live SIM2 call reached status=0 for
  every dynamic config (MFC output-format SET_CFG, CAL_KEYS n=3, VSID
  0x11dc5000, TX_CH, TDM/CODEC_DMA, START retry) yet handset and speakerphone
  stayed silent both ways. Telemetry showed the handset TOP CS35L41 never
  asserts PLL_LOCK (IRQ1_STATUS3 PLL_UNLOCK set) while the speaker pair clears
  it after ~2 s; a temporary kprobe on the stock HyperOS 4 kernel's
  `gpr_send_pkt` during a working Android call captured the real GSL/PAL
  voice sequence for comparison. Stock dynamically re-programs
  `PARAM_ID_HW_EP_MF_CFG` (0x08001017): RX TDM sink 0x4120/0x4433 =
  48 kHz/24-bit/1ch (handset) or 2ch (speaker), TX CODEC_DMA source
  0x43af/0x43ad = 48 kHz/16-bit/2ch, DATA_FORMAT_FIXED_POINT; the embedded
  ACDB non-persist cal values are only stale defaults (RX handset 2ch, TX
  1ch) and our kernel never sent the dynamic override. Stock also programs
  `PARAM_ID_CODEC_DMA_INTF_CFG` active_channels_mask=0x0a on both routes (we
  sent 0x04/0x06), VCPM TX_DEV_PP_CHANNEL_INFO num_channels=2 on both routes
  (we sent 1 on handset), and CAL_KEYS volume level (live XML maxVolIndex=11;
  live ACDB cal blobs are byte-identical to the embedded ones). latch20 adds
  the dynamic `HW_EP_MF_CFG` SET_CFG for the RX TDM sink and TX CODEC_DMA
  source, sends TX_CH=2 and CODEC_DMA mask 0x0a on both routes, uses the
  2-mic endfire mask for handset voice too (live XML VOICE_CALL dual-mic 2ch),
  and logs the new `gpr hwepmf` decode. latch19 stayed up >407 s kernel time
  until the manual reboot to Android (no reset), so resets are not
  deterministic; reset gates are unchanged in latch20. Still open: latch20
  audio verification, missing background-call UI indicator (no status bar /
  notification indicator when InCallService is backgrounded), and the reset.
  latch20 result: dynamic RX/TX HW_EP_MF_CFG, TX_CH=2 and CODEC_DMA mask 0x0a
  reached status=0 and the first GRAPH_START succeeded on the first try at boot,
  but the live call UI stayed in `TUCallStatusSending` (alias route cid 4) and
  the handset amp still had PLL_UNLOCK, so no audio was verified; boot1 reset at
  ~131 s without a call and boot2 reset at ~268 s after two call attempts.
  Voice/modem work is frozen while stability is addressed.
- **Spontaneous reset/hang during UI activity:** latch8 (~5 min), latch9 (~21 min
  after UI activity), latch10 (~128 s) and latch11 (~121 s on three boots)
  stop kernel logging while apps/PosterBoard extensions launch, then reset
  roughly 15 s later with Android bootreason=bootloader, pureason=0x80011 and
  no panic text in kernel.development or CrashReporter/Panics. monitor now
  captures all kernel.development plus watchdogd logs and auto-boots latch11
  after reset to Android (suppressed after 2 test rounds). latch13d/R1 showed
  the latch9 graphics stack (Adreno740/GopFramebuffer/QcomDsiDcsDisplay/GpuPowerProbe)
  still resets at ~103 s, so the upstream graphics stack is back in latch14.
  latch14 reset at ~121 s kernel time ends mid-msgbuf line with empty
  panic_text; BootLog rounds (65) and GPU IFPC telemetry run to the reset
  (state=1/GX=3, 635 retries, 0 fails, 0 GPU faults). Opening apps early keeps
  the device alive ~27-30 min but it still resets in the delayed PosterBoard
  extension batch. latch15 passed `gpu-ifpc=0` and `stall-diag=5` inside
  `PE_builtin_boot_args` (fastboot --cmdline does not reach XNU); telemetry
  confirmed IFPC fully off (st=0/0, off=0, fw=0/0/0/0) yet the device still
  reset at ~147 s kernel time in the PosterBoard extension batch, ruling out
  GMU IFPC. latch16 keeps `gpu-ifpc=0` and sets `armcpu-psci-idle=0` to gate
  the custom CPU PSCI idle power-down hook (mode 2 ran 337 power-downs).
  latch16 still reset at ~232 s kernel (~210 s iOS) in the PosterBoard
  extension batch with FXUFSLOG rounds=105, empty panic_text, and
  gpu_ifpc_diag=(0,0,0,0,0), ruling out both GMU IFPC and CPU PSCI idle.
  latch17 adds `gpu-acd=0` alongside `gpu-ifpc=0`/`armcpu-psci-idle=0` to gate
  GMU adaptive clock droop next; it still reset at ~152 s kernel (~120 s iOS),
  FXUFSLOG rounds=78 with no panic_text, right as Camera launched and
  fuxi-cam ICP boot failed (rc=-4, CICP FW heap-corruption banner). latch18
  adds `gpu-preempt=0` (keeping IFPC/ACD/CPU idle off) as the next bisect gate;
  it still reset at ~168 s kernel right after the PosterBoard extension batch
  (WeatherPoster/AegirPoster/KaleidoscopePoster appex launches), FXUFSLOG
  rounds=73 with no panic_text. latch19 keeps those same reset gates and ran
  >407 s kernel time without resetting (manual reboot to Android), so the
  resets are not deterministic; `gpu-metal=0` was not used because it
  disables Metal accelerator publication entirely (NativeMetal is required
  for the compositor); the next reset bisect candidate remains disabling the
  PosterBoard extension job batch via `disable-jobs`.
  latch20 kept the same reset gates and again reset twice (boot1 ~131 s
  kernel time with no call; boot2 ~268 s kernel time after two live call
  attempts). latch21 stops the gate bisect and adopts upstream UniXNU-fuxi
  main (`a9ba2cf`) on top of the 8+128 dual-boot layout, plus the newest
  merged p1p5 graphics drivers (`Adreno740 9bf9160` #48, `NativeMetal 6e484f5`
  #140, `GopFramebuffer 526b52c` #32, `FuxiCamera 9931de9`). It restores the
  upstream boot policy (`armcpu-psci-idle=2`, IFPC/ACD/preemption enabled,
  no `stall-diag=5`), upstream GPU DCVS defaults, and retires P-003..P-006 so
  the reset test runs the unmodified upstream graphics/display/power stack
  with our dual-boot/data-seed and frozen voice patches only. The next test
  is a RAM-only boot with no calls, UI/PosterBoard load, to see whether the
  spontaneous reset persists with upstream fixes enabled.
  latch21 link required the GopFramebuffer #32 standby contract in fuxi glue
  (`scripts/build-fuxi-legacy-display-27.py`): provide
  `sheng_display_standby_mmio_ready()` and a `bool`-returning
  `sheng_display_standby_wait_awake()`, both returning `true` because the
  fuxi iOS display path has no physical standby rail shutdown; this matches
  the previous weak-symbol-absent behavior.
  latch21 result (kernel t=771 s before reset; archived
  `latch21_final_logstream.log.gz` and
  `latch21_perf_telemetry.txt`): widget color corruption is fixed
  (NativeMetal/Adreno UBWC/YCbCr), but UI lag and a new display/PM
  regression appeared. GPU DCVS upstream defaults kept the GPU mostly at L1
  220 MHz with 13–35 ms GPU jobs, `fence slow=22`, latch avg ~5.4 ms/max
  8.7 ms; CPU averaged ~4 busy cores with `cameracaptured` at 99% of one
  core, SpringBoard/backboardd ~61% each, 92–95 °C (`lvl=2`, charge
  throttled to 300–500 mA). GopFramebuffer 526b52c produced 7×
  `IOMFB swap_wait_gated: CommandWake didn't happen after 5 seconds`
  (0 in latch20) plus backlight power toggling; the device still reset
  during the PosterBoard extension crash loop (`WeatherPoster`/`AegirPoster`/
  `PhotosPosterProvider`, repeated `Corpse allowed`). latch22 restores the
  proven latch20 GPU DCVS defaults (`gpu-dcvs-min=3`, `active-min=6`,
  `idle-ms=400`, `span=1`) in `GpuPowerProbe.cpp`, reverts GopFramebuffer to
  upstream `94af491` (#30) with upstream fuxi glue (dropping #32's PM-standby
  MMIO hook contract), and temporarily disables `com.apple.cameracaptured`
  (P-010); P-003..P-005 were reinstated in latch24 (see latch23 result below); P-006 stays retired.
  latch22 result (boot 15:58:05, reset ~16:06:00 at kernel t≈441 s; archived
  `latch22_final_reset_logstream.log.gz`, `latch22_perf_samples_snapshot.log`):
  cameracaptured is gone (`0` logs), display 5 s stalls are gone
  (`swap_wait_gated/CommandWake=0`), GPU stayed at L6–L8 (550–680 MHz) and
  idle temps recovered (56–60 °C). Remaining issues: first ~4 min still
  burns 3–4 cores at 90–95 °C from background analysis/indexing jobs
  (mediaanalysisd 36%, momentsd 24%, BackgroundShortcutRunner 20%,
  duetexpertd 11%, callintelligenced, geod); app launches spike to 87–94 °C
  and 13 ms GPU frames at 680 MHz; reset still happened right after the
  PosterBoard poster-extension crash loop with the concrete exception
  `CAMetalLayerInvalid: unsupported extended range format` (AegirPoster /
  WeatherPoster, plus `CoreData` model errors in other extensions).
  latch23 disables `com.apple.PosterBoard` (P-011) and the boot background
  indexing daemons (P-012) via the temporary `always_disabled_jobs` list,
  and raises `gpu-dcvs-boost-ms` 100 → 1000 for app launch/close/Home
  animations (one-second top OPP hold after HID/touch).
  latch23 result (boot 16:40:43; continuous logs part1
  `/tmp/opencode/live_logs/logstream-20261227-164110.log` + slimmed part2
  `logstream-20261227-164328.log` + `latch22_perf_samples.log`): disabled
  jobs took effect (disabled.plist confirmed; cameracaptured/PosterBoard/
  indexing daemons absent), idle CPU temps fell to 36–47 °C lvl0, no 5 s
  display stalls, no CAMetalLayerInvalid crash and no reset while observed
  (>10 min). App/Maps launch window (t=425–455 s) still produced
  fence-slow +126, e1 timeout +23, GPU max 11.8–16.7 ms @680 MHz,
  backboardd 25–65% + SpringBoard 21–36% CPU and temps up to 89 °C lvl1;
  `Maps` RSS 745–813 MB + compressor 324 MB (memory pressure level 1).
  Logging observer overhead under active use was still ~0.4 core
  (diagnosticd 19.6% + fuxi-sh 14.8% + logd 5.5% in 16:49 sample).
  latch24: reinstate P-003/P-004/P-005 launchd env for the compositor,
  add `logstream -p` process-only fast path in fuxi-sh.m (skip text
  formatting for unmatched processes, use a slim process-only filter list)
  to cut logging overhead, and test app-launch frame pacing again.
  latch24 result: with P-003/P-004/P-005 active but continuous logstream
  stopped, app switching/App Store scroll still dropped frames: AppStore
  84%, backboardd 70% CPU / RSS peaks 772 MB, SpringBoard 32%, compressor
  945 MB, GPU 11–15 ms @680 MHz, latch avg 5.2 ms/max 8.6 ms; logging
  overhead under active use measured ~0.6 core (diagnosticd 35–40% +
  fuxi-sh 13% + logd 10%) and removing it only slightly improved feel, so
  the compositor/GPU/memory bottleneck is real. latch25 tests adaptive
  refresh cadence (`vsync-fixed=0`) so CoreAnimation can step the frame
  interval down (like ProMotion) instead of missing the locked 120 Hz
  deadline on heavy frames.
  latch25 result: `vsync-fixed=0` published the 24–120 Hz IOMFBDisplayRefresh
  range (step 0) and DPU9 scanout kept latching ~117 frames/s during an App
  Store scroll with only +2 fence-slow/+0 e1-timeout; however backboardd's
  display.primary thread still burned 55–74% CPU, AppStore reached one full
  core, GPU jobs hit 10–12.5 ms @680 MHz, fence slow rose to 41, and the user
  still felt the compositor was capped near 60 Hz. backboardd footprint also
  grew to ~1 GB while App Store was open (IOKit 0.5 GB + CoreAnimation 0.45 GB)
  and fell back to 134 MB after the app was killed. latch26 therefore adds
  native CPU/kernel hotpath fixes (adopt upstream perf PRs #112/#115:
  DEVELOPMENT sanitizer/debug-tracking strip, `edge-pe-spill=1`, Prime X3
  reservation gated on >=25% GPU busy) plus NativeMetal GMEM policies (PRs
  #142/#138: default-on GMEM clear UBWC and VSC multi-draw GMEM promotion,
  fork `excuted-ex/NativeMetal` `fuxi-gmem-perf` 7bb993c), and temporary
  diagnostics (`phase1-obs=1 gpu-timeline=1 stall-diag=10`, `[fuxi-latch]`
  inter-present histogram, `[fuxi-jobs]` job table, `fuxi-sh display`) to
  measure 120 Hz cadence and attribute long GPU jobs before retiring them.
  latch26 result (boot 20:41, commit 8dcf9eb, run 52138476413): synthetic
  widget/App Store tests showed healthy cadence (widget swipe: 1919/2048
  intervals 7.6-9.2 ms, ~112 latches/s; fence slow 6, e1 timeout 0) and zero
  new >8 ms GPU jobs during the test windows (o8=18 since boot, max 13.2 ms);
  same 16-swipe widget test cut CPU (SpringBoard 7.72->4.73 s,
  WidgetRenderer 3.15->0.99 s, backboardd 5.47->5.77 s). Real-finger test still
  reported laggy widget page and app-open/home-return drops: `[fuxi-job-slow]`
  caught backboardd (pid 67, Ring 0, queue 1) 15.5 ms and 14.1 ms single-frame
  jobs in that window with fence slow 6->9 and e1 timer timeout +1, while a
  memorystatus idle-exit sweep also killed 86 processes/freed 1054 MB in
  938 ms. Remaining drops are therefore long single-frame compositor GPU
  passes (likely Liquid Glass compute blur / FMA-heavy shaders), not general
  saturation. latch27 adds NativeMetal fork v2 2e9b89c (PR #139 WebKit GPU +
  focused PR #134 ir3_nosalu VALU routing for FMA-heavy compute/fragment
  shaders on top of #138/#142), removes inherited GpuPowerProbe runtime
  overhead (2 s `proc_iterate` + global kauth fileop/vnode listeners; heartbeat
  now opt-in via `gpu-diag-heartbeat=0`, observers via `gpu-diag-observe=0`),
  fixes the `native_legacy_frame_lag` word width and focuses `[fuxi-latch]`
  on the newest 1024 records with idle-gap exclusion, bumps FuxiCamera to
  22dc46b (upstream main), adds `fuxi-sh swipe … [step_ms]` for 120-250 Hz
  synthetic touch, and dlopens QuartzCore before CADisplay in `fuxi-sh display`.
  latch27 result (boot 21:59, commit e80fc83, run 52148300761): NativeMetal v2
  #139/#134 plus the new cache tag invalidated the AIR shader cache, so Weather
  compiled 118 shaders on CPU (2 cores, 92-97 °C, thermal level 2) and Maps rose
  to 523 MB RSS while available pages fell to ~94k; `kern.memorystatus_swap_all_apps`
  stayed 0 and swap/frozen stayed 0. A controlled widget-swipe test showed
  96-100 fps with 15-20% of active latch intervals at 11-14 ms; GPU jobs stayed
  below 8 ms (`+o8=0`) and GPU busy was 2-17%, so the drops were CPU/compositor
  and display pacing, not GPU saturation. Logstream itself added ~0.6 core
  (diagnosticd/fuxi-sh/logd), so only short kernel-only captures were used.
  Upstream audit: UniXNU/NativeMetal main moved to 7634a87 (#144/#145:
  macOS YCbCr/XR10/UBWC fixes + A750 optimizations, live UBWC4/XR10 companion
  protection + linear-anchor hotpath guard); our fork branch was 4 commits
  behind and #145 changed the WindowServer IOSurface budget to 256 MiB. Branch
  fuxi/ycbcr-csc-turnip and the old topic branches were already merged/reverted.
  latch28: NativeMetal fork branch `fuxi-gmem-perf-v3` (d3ae54b = origin/main
  7634a87 + #142/#138 + #139 + iOS cache budgets 96 MiB/env-overridable,
  preserving #145 live-companion protection; #134 parked for a later A/B
  because its cache tag change contributed to the cold-shader storm), ADT
  `kern.swap_all_apps=1` to enable iOS 27 App Swap (swapfile scaling / freeze
  budget), GPU DCVS idle floor poll 100 ms -> 8 ms so post-idle bursts do not
  run at 220 MHz, and cache-budget validation. Outside low-bank RAM adoption
  (~495 MiB candidate) is staged after latch28's swap/cache baseline.
  latch29: drop the `vm_compression_limit=163840` boot-arg (`board.toml`).
  Measured on latch28: the compressor sat at its ceiling (127-133k of 131072
  segment-pages) and memorystatus killed 307 processes in 5 min with
  vm-compressor-space-shortage while ~115k pages were still available. The arg
  fixes the pool size and also skips XNU's raise of the limit to max_mem/16K
  (`vm_compressor.c`). Why it was added is unknown (present since a94d4b8).
  Exit criteria: pages-compressed limit ~381119 (computed, not measured), zero
  space-shortage kills in the same scenario, no panic; late-frame ratio and
  temperature re-measured. Cool-phone late frames and the non-writing swap stay
  open and are deliberately not changed in this build.
  latch29 device check (latch28 image minus the boot-arg, RAM-only): limit
  381119, space-shortage kills 309 -> 0, no panic record; late frames did not
  improve (24% -> 27%, usage not identical). A spindump of App Store scrolling
  showed backboardd's display thread ~96% busy, ~38% of its running samples in
  NativeMetal `supportsFamily:` -> `dladdr` (PR #139, since latch27). latch29
  therefore also takes NativeMetal 55c56b3, which memoises the caller-image check
  per return address. Exit criteria: that share ~0 in the same spindump, late
  frames re-measured, WebKit GPU/ANGLE still reports Apple7.
  latch30: CPU governor UI efficiency (`cpufreq-ui-eff`, default 1).
  Measured on the F1 image: idle is cool (0.2 core, 42 C), but 25 s of App Store
  scrolling heated d1 from 48 to 90 C while d2 ran at 2956 MHz with 9-25% load:
  framing pinned Prime at 100% and touch pinned d1+d2 at maximum. In heavy use
  the hardware then ran d1/d2 at ~63-80% of the vote. The same scroll with
  `cpufreq-cap=2100` peaked at 71 C with ~10% fewer GPU jobs/s (single runs).
  With GPU busy < 25% the Prime frame floor is now 60% and touch floors are 75%
  (d1) / 60% (d2); from 78 C a graded ceiling applies below 50% GPU busy. Games
  keep the old policy. Device result (same 190 s scripted App Store / Safari /
  Settings / Home run, 3 runs each, started from a phone cooled to 30 C; latch29
  differs only by this change): cpu3-6 peak 94.3/94.3/93.1 -> 89.6/88.0/86.8 C,
  mean of averages 80.6 -> 76.3 C at the same mean load (2.7 cores), thermal
  level 2 in 3/57 -> 0/57 samples, late frames 7.1% -> 7.7% and fps 110.8 ->
  110.0 (within run spread). F1 (1 run, without the NativeMetal supportsFamily
  fix): 95.1 C, 15.0% late, 103.7 fps. Games and charging were not measured.
  latch31: `fuxi-libexec-union-readdir.patch`. The three runtime mounts on
  /usr/libexec made readdir stop at our files, so gamed could not find its
  bundled GKCentralCache.momd (nil URL, CoreData abort): 11 crashes in four
  190 s runs; ReportCrashService used 2.1 s CPU in an 8 s App Store launch
  profile. Device result (2 scripted runs): /usr/libexec lists 438 entries
  instead of 6, gamed stays up with no abort; late frames 7.4%, fps 110.6 and
  d1 peaks 84.8/91.5 C are within the latch30 spread. /usr/lib, /usr/sbin and
  /System/Library/Extensions still list only the runtime files.
  latch32: FuxiCamera 22dc46b (#92) -> 3dd6e44 (#112), upstream's 3-pass IPE,
  native 4096x3072 dual-IFE and per-slot IPE DMI work; camdbg input 160 -> 512
  bytes as upstream. cameracaptured stays in always_disabled_jobs (P-010); the
  camera is tested with a separate `enable-jobs=com.apple.cameracaptured`
  image. Upstream's host suites pass here; not yet run on the device.
  latch33: `patches/drivers/fuxi-fts-touch-report-rate.patch`, applied to
  FuxiFtsTouch by package.yml. Xiaomi's fts_spi driver sets the controller's
  report rate with C0 20 <rate>; ours never sent it. The command is off by
  default and sent at run time with `kern.fuxi_touch_rate` (or the boot-arg
  `fuxi-touch-rate`). New log lines: [fuxi-touch-iv] (time between real finger
  reports, repeats sent while moving) and [fuxi-late] (late frames at the start
  of a motion or later). Device result (28 Dec, finger): the command returns 0
  but changes nothing, report intervals stay 7-9 ms with rate 0 (94.6%) and
  1 (90.6%). It stays off; only the counters are useful.
  latch34 (removed): `fuxi-staged-apps-browse.patch` cleared MNT_DONTBROWSE on
  the /Applications union with boot-arg `ls-keep=1`, to stop lsd losing the
  staged system apps when its store is kept across boots. Device result (28
  Dec): the mount no longer showed nobrowse, but Weather, Calendar, Notes,
  Maps, Safari and App Store were still refused on two boots in a row (lsd 1.2 s
  of CPU). A normal boot opened all six (lsd 41 s). The store is still deleted
  at every boot.
  latch99: the store stays. The apps had been copied into Data on 24 Dec but
  never installed, because the Data seed says the migration of this build is
  done. With an older LastSystemVersion iOS ran SystemAppMigrator once (30 Dec,
  latch97 with other boot switches): 49 of 52 apps installed. The next start
  with `ls-keep=1` and without the union opened 7 of 7 tested apps (lsd 2.3 s).
  Built in now: `staged-apps=1 owner-staged-apps=0 ls-keep=1`.
  latch35: FuxiCamera 3dd6e44 (#112) -> 76a4c1c (#113). Device result of
  3dd6e44 (latch33 camera image): preview stays green. IFE ran 603 frames, but
  the IPE finished exactly 3 jobs per session start (15 in 5 starts), then
  cameracaptured logged NoDataTimeout and restarted. Upstream reports three
  consecutive frames without IPE errors for #113. Device result of 76a4c1c:
  black preview, cameracaptured crashes on the first frame of each session
  (see latch38).
  latch36: `package/LegacyDisplayProbe.cpp` + `package/BootDiagExport.c` add
  the read-only `kern.fuxi_frames` (frame cadence of the last 10 s of screen
  activity, computed when read). In a 20 s widget-page test, our own live log
  stream, shell and spindump took about 38 s of CPU, so they skewed the result;
  the sysctl replaces the log stream. The sysctl works on the device (28 Dec).
  latch37 (experiment): `patches/drivers/fuxi-camera-ipe-one-in-flight.patch`,
  applied to FuxiCamera in CI. On 3dd6e44 the ICP firmware log shows
  "CDM received an invalid command" and frame error 0xa0008, after which the
  IPE stops. All in-flight frames of a stream use the same CDM buffer and
  scratch memory. The overlap is a suspect, not a proven cause. The patch is
  off by default (it breaks the 4-frames-in-flight case of cam_darwin_host):
  `camdbg cfg2 0x4000000` submits a frame only when the IPE is idle, and
  `camdbg cfg2 0x8000000` skips frames the app gave no buffer for. latch37 was
  not built.
  latch38: FuxiCamera 76a4c1c (#113) -> d238be7 (#115). Crash reports from the
  device (3dd6e44, and the same fault on 76a4c1c): CFDataGetBytePtr(NULL) in
  CMCapture processBuffer, called by the autofocus processor. The driver
  announced a frame histogram without its green channel; #114 stops announcing
  it. #115 turns off horizontal AA on dual-IFE, fixes the AE/AWB statistics
  layout and drains the IPE before teardown. On the device (28 Dec) the crash on
  the first frame is gone and the ultra-wide runs, but the main camera
  delivers no frame and the preview is black.
  latch39: `patches/drivers/fuxi-camera-main-single-ife.patch`, applied to
  FuxiCamera in CI. IMX800 4096x3072@30 no longer uses the Dual-IFE route,
  which delivered at most 4 frames before NoDataTimeout in every session.
  Forcing one IFE on latch38 (`camdbg cfg 0x200`) gave 130 zero-copy frames in
  the same boot. One IFE handles lines up to 4608 px. 50MP, 8K and 32MP modes
  keep the Dual-IFE route, which has not been shown to work on the device. The
  preview is still black; that is a separate, open problem.
  latch39: `patches/drivers/fuxi-camera-sof-timestamps.patch`. Frames carry the
  sensor start time from the CSID latch instead of the time the IPE finished,
  and ultra-wide frames take the start time of the nearest main frame (`camdbg
  cfg2 0x10000000` turns that off, `0x20000000` restores completion stamps).
  latch39 NativeMetal: MTLPixelFormat 540/543 bind read-only. On the device
  (28 Dec) iOS logs no dropped preview frame (638 with latch38) and no refused
  540/543 texture, but the rear preview is still black, the main camera runs at
  22.6 fps, and the front camera shows a green picture and stops after one frame.
  latch40: FuxiCamera d238be7 -> b7313ce (#116, #117) and ArmCpu 3c8744f ->
  eac4e92 (#18). #116 writes the multi-camera sync ID and primary-stream flag
  into the frame metadata; without them iOS cannot pair the main and ultra-wide
  frames. #117 keeps IPE output surfaces below 4 GiB and routes 4096x3072 to one
  IFE, so fuxi-camera-main-single-ife.patch is removed. ArmCpu has 64 SPI slots
  instead of 24. The timestamp patch is rebased. On the device (28 Dec) 1 of 240
  main frames is dropped at 30 fps and the preview reaches the display, but it is
  plain green: iOS gets an empty valid rectangle, its rotation step fails with
  -12914, and NativeMetal refuses a compute dispatch in the same frames. The
  front camera still stops after one frame (IPE read hang, firmware 0xa0007).
  latch43: FuxiCamera b7313ce -> 7e87b79 (#118, #119, #120), which writes the
  valid rectangles into the frame metadata and corrects the exposure and white
  balance scale. NativeMetal 702fc29 skips empty dispatches. Not run on the
  device yet.
  latch43 (experiment): `patches/drivers/fuxi-camera-front-input.patch`. The IPE
  reads 2432 instead of 2448 lines of a front frame, so that the 1/16 image has
  an even number of lines (152; 153 was declared as 154). The first 3264x2448
  frame hangs in the IPE read stage, also with the TF/DSX/MFHDR programs off
  (cfg2 0x800000, which the rear camera tolerates). That the odd line count is
  the cause is not proven. `camdbg frontin <w<<16|h>` sets another input size at
  run time; 0xcc00990 restores 3264x2448.
  latch43 result: the rear camera stops after 2-3 IPE jobs (3 of 3 boots; the
  ICP log says "CDM received an invalid command"); latch40 in the same test
  finished 84 of 84. So the Slot 1 rects and the front input size are not
  tested yet.
  latch44 (experiment): `patches/drivers/fuxi-camera-ipe-no-ispcfg-284.patch`
  clears ispConfig word 0x284, the only change to the IPE job between the two
  (upstream 2a0da9d). That it is the cause is not proven: `camdbg cfg2
  0x40000000` sets it again, `cfg2 0x80000000` restores the linear IFE gamma.
  latch44 result: the rear camera still stops, so word 0x284 is not the cause.
  latch46: `patches/drivers/fuxi-camera-ipe-ltm-serial.patch` fixes two faults that were
  measured on the device (28 Dec):
  1. In the dark (lux_idx > 460) the driver switched the LTM module off in the
     IPE settings, but every frame still carries the LTM CDM programs. The CDM
     then waits forever and each job ends in 0xa0007. With one job in flight on
     latch40: flag 1 = 30 of 30 frames per second good (192 and 100 in a row),
     flag 0 = no good frame, switched back and forth in one boot. LTM now stays
     on. latch43 hit this more often because its corrected exposure scale
     raises lux_idx by 80.
  2. All jobs of a stream share one firmware CDM buffer. With several jobs in
     flight one failure kills the ICP firmware (Exception 13, it reads past the
     end of the work buffer). The driver now submits only when the IPE is idle;
     `camdbg cfg2 0x4000000` restores the overlap.
  Host tests: 14 of 14 pass.
  Device result (28-29 Dec, latch46): rear jobs finish without errors on most
  boots (245 of 247 frames at 24-25 fps; 224 of 225; 478 of 479), one boot failed
  every job (cause unknown). Rule 2 counted the jobs of all streams, so in two
  sessions one stream took every turn and the other stopped (283 jobs, then
  none). The preview stayed flat green although the jobs were good. The front
  camera fails every job (0xa0007, 3264x2432 -> 2112x2112).

  latch48:
  - `fuxi-camera-ipe-ltm-serial.patch`: only a job of the same stream blocks the
    next one. Each stream has its own work buffer, so streams do not conflict.
  - FuxiCamera 7e87b79 -> 165dc3e (UniXNU): zoom factor in the frame metadata is
    UQ6.10 (the preview crop was about 4x too tight), IMX800 exposure, gain and
    temperature follow the sensor manual. All five local patches still apply.
  - `board.toml` text_fixups: eight CMCapture words from UniXNU-fuxi b2ebe07 turn
    the dual-camera preview stitching off. It computes a zero-height rotation
    rectangle, which gives the flat green preview. Upstream saw a normal picture
    after clearing the same fields at run time; the fixup form is unverified.
  - NativeMetal (excuted-ex fork): textures of the private formats 540 and 543 are
    bound in the native (Cr, Y, Cb) order. VideoToolbox's scaling shader applies
    `.gbra` itself, so the driver's own rotation (added in latch42) shifted the
    channels twice. A dark frame then shows as flat green. Test on a latch46
    image with only the eight text fixups: the flat colour changed from
    (0, 223, 118) to (115, 173, 0), as one pass less of that shift predicts.
  Host tests: 14 of 14 pass. Runs on the device (29 Dec): the rear preview shows
  a live picture (torch on in a dark room), 118 of 119 frames, no error.
  latch49: `patches/drivers/fuxi-camera-ipe-input-width.patch`. The IPE reads the
  next smaller input width of 1920, 2400, 3200 and 4000. Every front camera job
  failed with 0xa0007 because the driver's stripe layout does not work for 3264
  pixels. Found by changing the front input width on latch46 (29 Dec): 1920,
  2400 and 3200 ran at 30 fps with no error and a 2112x2112 output at 2400 and
  3200; 16 other widths failed. The front view loses 64 of 3264 columns. Remove
  once upstream computes stripes that work for every width. Host tests: 14 of 14
  pass. Runs on the device (29 Dec): front and rear without an error when
  switching rear, front, rear. The front picture was not judged (dark room).
  latch56: `patches/drivers/fuxi-camera-wc-pageable.patch`. The log of latch55
  (29 Dec) shows why the ultra-wide camera has no ICP work buffer: XNU refuses
  the 66.5 MiB allocation itself (step 3), 16 times in 8 minutes, from the second
  opening on, with 397 of 528 MiB of the driver's budget in use. Free memory is
  not the reason: on latch54 it also failed with about 2 GB free and after a
  restart of cameracaptured. In `kernel_memory_allocate` the size limit is 2 GiB
  and the page loop waits instead of failing, so what is left is
  `kmem_find_space`: the shared data range has no free address run of that size.
  What fills the range is not known. The patch marks the write-combined buffers
  over 64 KiB as pageable, as NativeMetal does for its buffers. They are wired by
  `prepare()` as before, but get their kernel address from IOKit's own 1.5 GiB
  map. Such a mapping is filled at the first access, which would panic with
  interrupts off, so the driver writes every page once after mapping. Remove once
  upstream does the same. Host tests pass, with new checks for the options. Not
  run on the device yet.
  latch55: `patches/drivers/fuxi-camera-dma-failure-log.patch` (diagnostic). On
  latch53 (29 Dec) the ultra-wide camera started on path 2 in 7 of 7 starts
  while the main camera ran on path 1; the rear preview then shows about 2 fps.
  Its four TP10 slots were there, so by elimination the 66.5 MiB ICP work buffer
  was missing. The driver's own limits do not explain it: on the host both
  cameras need 455 of 528 MiB and the shared pool keeps 452 MiB free, and the
  main camera's addresses on the phone are the same as on the host. The driver
  did not log the failure. The patch logs the step, the size and the budget in
  use, and adds the read-only `camdbg dma`. On the host, 100 MiB taken from the
  budget gives the same picture (main path 1, ultra-wide path 2 with four slots).
  Remove once the cause is fixed. Runs on the device (29 Dec); result under latch56.
  latch54: `patches/drivers/fuxi-camera-icp-window-scatter.patch`. The driver asks
  for the 7 MiB window of the camera coprocessor (ICP) as one physical run. On
  latch52 (29 Dec) no such run was free: `vm_page_find_contiguous(num=448)` found
  0 pages 35 times in a minute, the ICP never started, every stream fell back to
  path 2 and the preview stayed empty until reboot. The patch maps the window
  from scattered pages, as the driver already does for its other large buffers,
  and logs a failure. Remove once upstream does the same. Host tests pass, with
  a new one for a window without two neighbouring pages. Runs on the device (29
  Dec): the ICP started in 5 of 5 starts after 2.5 minutes of app launches.
  latch53: FuxiCamera e35c090 -> d20a3b6 (UniXNU main, 29 Dec). The phase focus
  runs on its own thread; in latch51 the main camera lost about a fifth of its
  frames because buffers were armed too late. Runs on the device (29 Dec): the
  front camera is steady at 30 fps, launches and scrolling are as on latch51.
  The rear frame rate is not proven, because the ultra-wide camera had no work
  buffer (see latch55).
  latch51: FuxiCamera 165dc3e -> e35c090 (UniXNU main, 29 Dec). All local
  fuxi-camera patches are removed; upstream has its own fix for each one still
  in use: a firmware command buffer per frame (10219ca), sensor start times and
  busy buffers (3377ce5), tone mapping in the dark (bf53074), the IPE input
  width as a multiple of 160 and equal scale for square targets (8bcb485), and
  focus settling (8eeecdd). Seen on latch50 in daylight (29 Dec) and to be
  checked again:
  - rear picture out of focus. Upstream found the CAF10 sharpness engine
    bypassed, so every score was 0. A local patch that only waited for the lens
    (8fb3929, never built) would not have been enough.
  - after a switch to the front camera and back, the rear jobs run at 30 fps but
    iOS drops every frame (VideoDeviceDroppedFrame, 180 in 6 s) and shows a still
    picture. Cause unknown.
  - the front preview is exactly black, every pixel Y=16. Cause unknown; upstream
    6a74a86 corrects the front black level and clamps.
  - the strips above and below the rear frame come from the ultra-wide camera and
    do not match the main frame in position and colour (stitching is off since
    latch48).
  `scripts/stage-cmcapture-v57.py` follows UniXNU-fuxi night/integration
  (f651741): Audio Mix, green ghost mitigation and neural distortion correction
  are off, and the overlay carries a revision so that cameracaptured drops its
  cached devices. Not taken from that branch: the trust entry for a camera probe
  library, the M2M scaler and planar 10-bit render targets; still photos and
  10-bit video may need the last two. Host tests of e35c090: 13 of 13 pass.
  Not run on the device yet.
  latch58: FuxiCamera d20a3b6 -> b1864a9 (UniXNU main, 29 Dec). Seen on latch56
  at 1x: the strip above the picture shows the wrong part of the ultra-wide
  frame, the strip below is empty. d5e12c8 corrects the crop rectangles that
  iOS places both cameras with, and e4a07e8 keeps the aspect ratio of every
  output. It also brings phase and contrast focus after the official library
  (bb1234b, 7ff384b), focus windows in the coordinates of the picture, and an
  ICP workspace of 37 instead of 66.5 MiB (07ab917). The three local camera
  patches apply unchanged. Host tests: 13 of 13 pass. Not run on the device
  yet. Preview stitching stays off; the zero-height rectangle behind it came
  from the same metadata and is to be checked again.
  latch59, two camera patches for lens and camera switches:
  - `patches/drivers/fuxi-camera-idle-linger.patch`. A switch stops the last
    stream and starts the next some 100 ms later; the driver switched off rails,
    sensors and ICP in between and booted them again, about 180 ms per switch in
    a latch56 profile. The board now stays powered for 1.5 s after the last
    stop. A stream that is being started is counted, so a stop cannot collapse
    the board under it. `camdbg linger <ms>` changes the time (0 = as before).
  - `patches/drivers/fuxi-camera-keep-focus.patch`. A stop parks the lens and
    kept the park position as the focus position, so every start searched the
    focus from there. The focused position is kept now.
  Host tests cover both; device result below.
  latch59: `patches/xnu/fuxi-jetsam-floor.patch` gives `cameracaptured` an
  inactive memory limit of 768 MB. It compiles its photo processors at every
  launch (about 14 s, 454 MB), because the Apple pipeline libraries do not run
  on Adreno, and the 256 MB floor of `jetsam-min-mb` killed it right after. On
  latch56 it was then launched and killed again every 15 s with the camera
  closed: one little core at 100 % and 2016 MHz. With `jetsam-min-mb=768` on
  the same image: no kill in 90 s, that cluster at 787 MHz, 0.17 instead of at
  least 0.36 busy cores at idle.
  latch60 and latch61 had no effect on the device. latch60 left vsync
  notifications out while a camera streams, latch61 kept the first frame of a
  movement for a vblank; both only acted for a registered vsync client, and
  iOS 27 registers none on this display (`kern.fuxi_present_holds` stayed 0).
  The render server makes frames on a timer of its own. With the camera open
  for four minutes on latch60: 1173 to 1200 frames in 10 s with every
  setting, 0.9 to 1.2 busy cores, SoC 93 C, skin 53 C, 1.8 A from the
  battery.
  latch57 result (29 Dec, jetsam-min-mb=768 on both images): NativeMetal
  7bbfc07 does not change late frames beyond the spread of equal runs. App
  switching 7.4 and 10.9 % against 7.3 and 12.0 % on latch56, Control Center
  10.6 and 11.8 % against 9.4 and 10.3 %, Safari 22.0 and 22.4 % against 20.1
  and 24.2 %. Load and temperatures while scrolling are the same.
  latch63: `patches/drivers/gop-framebuffer-present-hold.patch` is rewritten
  and replaces the vsync skip patch. A held frame arms the hardware vblank
  itself, is offered again at the next one, and goes after 25 ms if none
  comes. `package/PresentHold.h` decides:
  - Camera pace, on by default: while a camera streams and there was no input
    for 2 s, every second vblank shows a frame. The full swap queue makes the
    render server wait. `kern.fuxi_camera_vsync` sets the divider (1 = off).
  - Reserve, an experiment that is off by default: with
    `kern.fuxi_present_hold=1` the first frame of a movement waits for one
    more vblank. The render server runs with triple-buffered latency, but
    each frame is flipped at once, so a delay of 1 ms costs a vblank.
  Host test `package/tests/present_hold_host.cpp`.
  Result on latch64 (29 Dec, one boot, phone hot from the camera test):
  - Camera pace, order 1/2/2/1: 1208, 604, 604 and 1195 frames in 10 s, total
    CPU load 103, 81, 84 and 109 % of one core. The skin still rose from 46
    to 52 C over the test, so the CPU is not the only source of heat.
  - Reserve, order 0/1/1/0: no gain. Control Center 113, 123, 129 and 139
    late frames, notifications 44, 44, 58 and 65. It stays off.
  latch64: `patches/drivers/gop-framebuffer-refresh-period.patch` lets the
  board name the refresh period, and `native_legacy_refresh_period_ns()` in
  `package/LegacyDisplayProbe.cpp` answers 8276 us. The driver told iOS
  8333 us, but the panel runs on its own oscillator at 8281 to 8283 us. The
  render server has no vsync client and paces frames by that number alone,
  so each frame slipped 50 us and one missed its vblank every 1.35 s.
  Tested on latch61 with changed boot arguments, 3 x 10 s of drags in
  Settings: 19 frames missed by the display in 3064 with `vsync=120`, 0 in
  3074 with `vsync=121`, 0 in 3140 with `vsync=121 vsync-fixed=1`. The total
  stayed at 1.0 % there because the played touches came at exactly 120 Hz and
  left one frame a second without a new report; they follow the panel now.
  Built value on latch64, 3 x 10 s of drags: 6 frames missed by the display in
  3010, but 56 late requests, more than on latch61. The cause is open, and
  the phone was hot; this has to be measured again on a cool one.
  Most frames counted as late at the end of a free scroll are no drops: the
  list moves less than a pixel per frame and iOS draws none.
  latch59 result (29 Dec), camera: the strips above and below the 1x picture
  show the right part of the scene in matching colours. Rear focus runs on
  phase data (confidence 684 of 350 needed) and stays put across lens
  changes. No IPE error in 3900 frames and `cameracaptured` was not killed.
  Time without a picture at a camera switch, `camdbg linger 1500`: 714, 733,
  678 and 771 ms; `linger 0`: 1111, 758 and 802 ms. The front camera delivers
  30 fps without an error but black pictures (`camdbg ae 1`: luma 12, average
  15 of 1023 at full gain, the same numbers as in daylight on latch51).
  latch62: FuxiCamera b1864a9 -> 77a4dca (UniXNU main, 29 Dec), local patches
  rebased. `patches/drivers/fuxi-camera-front-sensor-access.patch` waits 5 ms
  after the software reset of the OV32C, as the ultra wide start does, and
  adds `camdbg i2c <stream> <reg> [value] [aon]` to read and write registers
  of a running sensor. All 1685 start writes of the OV32C are acknowledged,
  so the delay is a precaution; the command is there to find the cause of the
  black picture. NativeMetal a9642a8 adds three ordering and metadata fixes
  from upstream (1a15702, 044b9ce, e162c42). Not run on the device yet.
  latch65: `patches/drivers/fuxi-camera-front-lens-shading.patch` fixes the
  black front camera. The driver set bit 4 of `0x4360` (IFELSC421) for the
  OV32C, as the captures do. That bit multiplies by the maps in LUT 4 to 7,
  which the driver fills with zeros. Found on latch62 by writing the register
  between frames of the running camera: with the bit clear the average rose
  from 15 to 126 and the preview showed the room in natural colours; the
  ultra wide geometry went black too when the bit was set.
  `patches/drivers/fuxi-camera-command-engine-recover.patch` fixes the camera
  that stands still after a switch. After an error of the command engine the
  driver wrote 2 (PAUSE without RUN) to `CORE_EN`. In that state the engine
  ignores the reset, so it stayed paused until a reboot. A forced error
  (`camdbg w cdm2 0x3c 0x10000`, `camdbg w cdm2 0x40 1`) froze the running
  camera with `CORE_EN` = 2, and the same value was read after a freeze that
  came by itself. With 3 the reset works. The patch also drains and resets the
  engine when a stream stops, sends the first configuration again when it was
  lost, restarts the engine when updates are not taken for four frames, and
  adds `camdbg cdm`. The built patches have not run on the device yet.
  latch66: FuxiCamera 77a4dca -> 73edff5 (UniXNU main, 30 Dec); all local
  patches still apply. It reports a contrast focusing method only while the
  lens searches, takes the lens choice and FocusDistance from the factory
  focus points of the telephoto, corrects the colour filter order of the
  S5K3K1 and the ExposureBias.
  `patches/drivers/fuxi-camera-focus-window-width.patch` was upstream commit
  1a1834b: a focus region wider than the filters accept had one column of
  constant energy that hid the change of contrast.
  latch67: FuxiCamera 73edff5 -> a55b63b (UniXNU main, 30 Dec). It contains
  1a1834b, so the focus window patch is gone, and 196221d, which found the
  same stopped command engine: the interrupt handler now completes a reset
  and the core is programmed after a timeout too. Our engine patch keeps what
  upstream lacks: RUN stays set while pausing, the engine is drained and reset
  when a stream stops, a lost first configuration is sent again, stalled
  updates restart the engine. `camdbg cdm` no longer reads the engine
  registers while the camera has no power. Not run on the device yet.
  latch67 is built with NativeMetal branch fuxi/ws-ios-async (experiment, off
  by default): while `/private/var/tmp/nm_ws_async` exists, backboardd hands
  command buffers that write no IOSurface to its submit thread. On iOS all of
  them were submitted on the display thread, about 30 % of its busy samples
  while scrolling Settings. `/private/var/tmp/nm_ws_stat` logs the counts.
  Result on latch65 (29 Dec): the front camera shows a picture. A forced engine
  error recovers (recover=1, rst_fail=0). In 20 camera switches the picture
  stopped in the third round of four and the engines kept failing: over 350 and
  470 recoveries, each with an invalid command (status 0x10004) in a list of
  940 bytes, before the first CHANGE_BASE. Later it ran again by itself.
  latch68: 940 bytes is the first of the five lists of a staged start, the way
  every stream starts on this device. The five were written over each other in one
  buffer, with a wait of at most 5 ms that also ends at a cookie left by an
  earlier start. The engine then reads a list while the next one replaces it,
  and each recovery repeats that. The lists now follow each other in the
  buffer. `cam_darwin_host` checks that no list of a start overlaps another; it
  fails without the change. Not run on the device yet.
  latch68 is built with NativeMetal branch fuxi/shader-cache-ios: latch67's
  branch and three upstream commits (UniXNU/NativeMetal night branches):
  f610e77 parses a metallib once instead of once per shader lookup (upstream:
  0.72 to 0.20 ms of CPU per pipeline on a cache hit), 03486a2 allocates
  compute scratch memory at the first dispatch instead of at pipeline creation,
  a9172f3 logs lookup times. The shader cache key changes, so the first start
  fills the cache again. The camera service used 238 MB while idle on latch65
  but was not restarted.
  Scrolling on latch65 six minutes after boot: 19 late frames in 3151 (0.6 %),
  against 62 in 3010 on latch64 right after boot, so most of those come from
  background work after boot.
  latch69, three parts taken from upstream, none run on our device yet:
  Triple camera: `scripts/stage-cmcapture-v57.py`, `scripts/ipsw_remote.py`,
  `package/fuxi-camera-caps.m`, `patches/xnu/fuxi-camera-caps-inject.patch` and
  `patches/xnu/fuxi-cmcapture-v57-overlay.patch` are those of UniXNU-fuxi branch
  night/integration. A second CMCapture overlay adds the rear telephoto and the
  Back Triple Camera; XNU mounts it with `h16-plat=0x61`, and `camera-caps=1`
  loads the library that gives the camera interface the same capabilities. Both
  arguments are in `board.toml`. The same script turns off video tone
  stabilization and HDR gain maps, which need data only the Apple ISP reports.
  Not taken: the probe paths in fuxi-appsync-user-trust.patch, the hardware
  scaler (m2m) and the HDR output format of CoreAnimation.
  Autofocus: FuxiCamera a55b63b -> c07c859 (UniXNU main), and
  `patches/drivers/fuxi-camera-official-autofocus.patch` is upstream 2300cd3
  (branch night/camera-af-lowtex): search, failure, refocus and lens range by the
  rules and values of the official autofocus libraries. The far and near margins
  of the lens range were swapped before. Drop it once main has it.
  GPU: `patches/drivers/adreno740-freeze-recover.patch` is upstream Adreno740
  4aaf13e and c91ec2c (branch night/gpu-hang). A ring switch refused once ended
  in a screen that stayed frozen until a reboot; it is now tried again, and an
  idle command processor is recovered without a GPU restart. `gpu-recover=0`
  turns it off. We have not seen this freeze in a log of our own. Drop it with
  the next Adreno740 bump that has both commits.
  latch70, NativeMetal excuted-ex branch fuxi/a740-hw-paths (836e01f), not run
  yet: upstream night/gpu-turnip merged into our branch. It adds the hardware
  paths Turnip uses on Adreno 740 (visibility binning, empty bin skip, draw
  state groups, generic clear, full GMEM layout). They stay off: none has run on
  a device, and upstream e915ba9, which turns them on, is reverted.
  `nm-env=NM_A740_ENABLE:<list>` turns them on one by one. `board.toml` holds that
  argument with a padded value that names no path, so an image can be given a
  list without a build. backboardd also reads `/private/var/tmp/nm_env` when it
  starts, for comparisons without a reboot.
  latch71, not run yet: `package/FuxiMmRails.cpp` lowers MMCX and MXC again after
  camera and video. The camera's probe votes both to NOM at every boot, and the
  votes were never lowered, so display and idle ran at NOM all day. The level now
  follows from the MDP clock read from DISP_CC (vendor dispcc-kalama.c: 325 MHz at
  SVS, 375 at SVS_L1, 514 at NOM; anything unclear keeps NOM). MXC stays at SVS_L1
  or above because the GPU's clock controller uses it. `kern.fuxi_mm_level` shows
  the state and sets a level by hand for a measurement (0 = automatic).
  latch72, not run yet: FuxiCamera c07c859 -> 0970c75 (UniXNU main). It has the
  autofocus change, so fuxi-camera-official-autofocus.patch is gone. New in it:
  automatic exposure was one stop too bright without a compensation (b227f2e),
  photos were black because the colour matrix was written to an old place
  (a2ad637), telephoto focus follows the sensor temperature (3eac501), and the
  command engine is paused and reset before a stream's buffers go (ef3881a).
  fuxi-camera-command-engine-recover.patch uses that code at a stop and for the
  registers of an error; it keeps RUN set while it pauses, the restart with the
  first configuration, the stall check and the separate lists of a start.
  latch74: `package/M2mScaler.cpp` with `scripts/m2m/` is upstream's
  service for IOSurfaceAccelerator.framework (night/integration d52dc6f), on by
  `m2m=1 m2m-vt=1` in PE_builtin_boot_args as there.
  `patches/drivers/adreno740-service-client.patch` is Adreno740 561839f, the GPU
  connection it uses; drop it with a bump that has the commit. Without the service
  VideoToolbox scales with its Metal shader VTMTSComputeFunction. On the phone the
  camera preview was a field of coloured blotches in every session whose log shows
  that scaler (latch69 with three lenses, latch69 with edge stitching on), and
  clear in the one without it (latch69, two lenses, stitching off). latch74 also
  takes NativeMetal fuxi/camera-merge (74a5561: upstream cdcfa6c, bicubic sampler,
  null texture test, writable two-plane formats). On the phone (30 Dec, three
  lenses): latch73, with the NativeMetal part only, still had the blotches and a
  black 1x; latch74 is clear at 0.5x, 1x and 3x, with 11868 transforms and no
  failure. So the scaler service cures the preview. One boot of each.
  latch76, not run yet: `patches/drivers/fuxi-camera-flush-translations.patch`.
  The driver ended a buffer's address translation with TLBIVAL, a 64-bit command
  that it wrote in two 32-bit halves; Linux writes it at once, since the address
  space number is in the upper half. On latch74 one of 3 to 6 switches from the
  front to the rear camera left the rear one without frames: engine 0 ran a list
  whose base was the front camera's IFE2 (0x1e000) at the address of its own new
  list, and stopped there. Ranges above 2 MiB already used TLBIASID, a 32-bit
  command; now all do. Drop when upstream has it (origin/main db59c12 does not).
  latch76 also keeps the scaler's GPU connection for 2 s after its last client:
  cameracaptured opens one about 90 times a second, and each last close tore the
  connection down. ioreg shows M2mClientOpens, M2mGpuConnects and
  M2mSumMicroseconds.
  latch76 on the phone (30 Dec): 19 switches between front and rear in one boot
  worked, against a stall after 3 to 6 before; the scaler opened its GPU
  connection once for 7073 clients. The 20th left the ultra wide and tele
  cameras without frames, for another reason: "sendBuffers: surface cannot be
  mapped", at 251 mappings of a table of 256. iOS sends surfaces that it never
  announced with selector 81, so it does not release them with 82, and the
  driver kept each with its memory wired.
  latch85, run on 30 Dec: the front picture is upright.
  `patches/drivers/fuxi-camera-front-upright.patch`. The front
  camera was upside down: its sensor is mounted at 270 degrees, the rear ones at 90,
  and iOS expects the same for all. The OV32C is now read turned by 180 degrees (bit
  2 of 0x3820 set, bit 2 of 0x3821 clear); the lens shading mesh and the gyro axes
  turn with it. Tried on latch83 by writing the registers of the running stream: the
  picture is upright and its colours stay right in the 2x2 mode, so the colour order
  does not change. The full resolution, 720p and always-on modes got the same bits
  and were not tried.
  latch85, not run yet: `patches/drivers/fuxi-camera-lens-calibration.patch` is
  upstream a1092ac (night/camera-tele): lens positions and focal lengths from
  /private/var/ngpu/camera-calibration.bin. Without the file nothing changes. Drop
  when the submodule has it.
  latch84, run on 30 Dec: 111 camera sessions and 30 switches between rear and front
  without a freeze. The ICP went silent once (its watchdog had fired) and answered
  again 0.1 s later; that camera start took 0.8 s.
  `patches/drivers/fuxi-camera-icp-restart.patch`. On latch82
  every stop frees its slot, but the ICP firmware can still stop answering: no
  reply to CREATE_HANDLE or CONFIG_IO, and none to anything after it, until the
  camera is closed. Seen at the 26th stream start of one ICP boot and at about the
  30th of another, while 34 and 36 starts passed in two more, with and without a
  stop running at the same time. The cause in the firmware is not known. The patch
  restarts the ICP inside the start that notices the silence, as cam_icp_hw_mgr.c
  cam_icp_mgr_trigger_recovery does, only while no other stream runs; empties the
  firmware's debug queue after every interrupt, as cam_icp_mgr_process_msg does and
  this driver never did; and logs the queue indices and the firmware's last text
  ("icp silent:"). Drop when upstream has it.
  latch82 (on the phone 30 Dec: 21 starts, all slots freed, stop of st2 0.6 ms instead of 35): `patches/drivers/fuxi-camera-icp-destroy-packet.patch`
  sends the packet that ends an IPE session with 44 bytes, as cam_icp_hw_mgr.c
  cam_icp_mgr_destroy_handle does (LineageOS android_kernel_xiaomi_sm8550-modules,
  lineage-23.0), instead of 36. The session table shows that the firmware never
  answered the short one: every stop waited its 25 ms for nothing and left one of
  the 16 slots taken. On latch80 the 17th start after the ICP got its power had no
  slot ("ipe config failed", err=0), twice in a row at that count. Every frame then
  fails and its metadata stays empty, so H16ISP reports "frame -1 dropped" for each
  and AVCaptureSession waits 9 s per switch until the ICP loses its power. A slot
  whose DESTROY has no answer can also be taken again now, and `icp_used=` in the
  stop line counts the slots. Drop when upstream has it (22dc46b does not).
  latch80: `patches/drivers/fuxi-camera-first-frame-number.patch`
  starts the frame numbers of a channel over before its start, not after it. A
  first frame that completed before the start returned got number 1, then the
  counter went back to 0 and the second frame was 1 again. H16ISP reports that as
  "discontinuity detected: frame -1 dropped", the capture graph never becomes
  live, and AVCaptureSession gives up after 9 s: the viewfinder stays closed and
  the flip button does nothing. On latch78 three of seven switches took 9 s, with
  the message each time; the rear camera failed when its first frame came
  16 to 21 ms after the start and worked at 23 to 30 ms. Drop when upstream has it.
  On the phone (30 Dec) the message and the 9 s are still there, so this was not
  the main cause; see latch82. The order in the code was wrong all the same.
  latch78: `patches/drivers/fuxi-camera-release-sent-surfaces.patch`
  releases what a send mapped when the channel stops, and `map=` in the
  `[fuxi-h16]` line is now the number held. Drop when upstream has it
  (origin/main a10d10a does not). On the phone (30 Dec) `map=` stays between 0 and
  11 over 14 returns to the rear cameras.
  latch77, did not link (fuxi_camera_set_bw missing; FuxiMmRails.cpp now answers
  -ENODEV), so latch78 is its first image: FuxiCamera 0970c75 -> a10d10a (UniXNU main, 30 Dec), the
  local patches rebased. New in it: autofocus on near objects, exposure and tone,
  the front sensor's second exposure and gain registers and its quad pixel
  calibration, a lens factor in the frame metadata (without it CMCapture's shift
  after a lens change was not a number), a JPEG encoder (off). Upstream now gives
  each list of a start its own memory, so that part of the command engine patch
  is gone. The camera and the scaler call IOSurface's end of a device write
  (0xfffffe000a336048, upstream f8c830e): NativeMetal keeps its RGB copy of a
  420v surface until the surface's seed moves.
  latch93, not run yet: `patches/drivers/fuxi-camera-tele-range.patch`. From 3x on
  the driver keeps the wide camera while the telephoto's subject is nearer than
  60 cm. That distance is the telephoto's own locked lens position, and only a
  changed scene starts a new search, so a near position from an earlier subject
  kept the telephoto out until the phone moved (seen by the user, 30 Dec). A wide
  camera locked beyond 150 cm now overrules it and asks the telephoto to check its
  focus. `kern.fuxi_rest_vsync` = 2 shows a frame at every second vblank 4 s after
  the last input, as the camera already does; a touch ends it at once. The render
  server otherwise draws Weather 120 times a second (30 Dec: 6 to 7.4 W, GPU 66 %
  at 680 MHz, CPU 0.6 of a core). The default is 1, off, until it is measured.
  latch92: `kern.fuxi_layers` also counts the layers QuartzCore asks for and the
  refused requests. The driver offers four layers, yet every frame measured so far
  showed one. `fuxi-sh screenshot` waits 50 ms for the GPU; before, the top rows
  could miss layers. NativeMetal since latch91 has `vsc` and `subpass-fence` off on
  Adreno 740: with all its paths on (latch86 to latch90), switching applications
  quickly locked up the phone within 12 to 95 s; without these two it ran eight
  rounds of 100 s.
  latch90 (30 Dec: the cleaning takes 4 to 13 ms and 68 MiB a second in the camera and
  the switch changes nothing, so it stays off): `patches/drivers/adreno740-device-writes.patch` and
  `patches/drivers/fuxi-camera-device-writes.patch`. The camera ends each frame with
  IOSurface's call for a device's write, which advances the surface's seed. The GPU
  driver takes a new seed for a write of the CPU and cleans the whole surface from
  the caches before the GPU reads it, although the CPU never wrote it. In the
  camera three kernel threads (most likely this driver's cleaning workers) took 0.6
  to 1 core together, in Weather none did. The camera now reports its writes, and
  with `kern.fuxi_cache_skip` = 1 the driver leaves the cleaning out when the seed
  advanced exactly as often as the camera wrote and the GPU only reads. The default
  is 0: `kern.fuxi_cache_stat` first has to show how much there is to save.
  latch89: `kern.fuxi_power_stat` shows the CPUs' estimated power and
  the voltage table, and `kern.fuxi_power_budget` = mW limits that power averaged
  over 0.9 s (`package/PowerBudget.h`). The estimate is the stock energy model
  without leakage, caches, memory and GPU. The iPhone 17's device tree gives a
  sustained power target (3.6 W, the unit is inferred) for its whole package, so
  short bursts stay fast; ours had frequency limits only. The default is 0, no
  budget. The value to use has to be measured first.
  latch97, not run yet: `kern.fuxi_cpu_camera` = 2, the new default, adds the stock
  software's hints for a burst (vendor/etc/powerhint.xml): every cluster at its top
  for the first 3 s of the camera (0x1337, camera open) and at least 2189 MHz for the
  A715 cores for 2 s after a lens change (0x1345, "SAT ZOOM"). Setting 1 had neither,
  and it was never measured during a lens change. In the logs of latch78 to latch85
  the preview fell from 30 to 18 to 22 frames per second for 0.6 to 1.5 s after a
  change and iOS ran out of its 8 preview buffers; those images had no such rule,
  so the rule cannot be the only cause. `patches/drivers/fuxi-camera-lens-event.patch`
  reports the change, and `[fuxi-lens]` in the kernel log says how busy the CPUs and
  the GPU were during it. The thermal limits still come after the minimum.
  latch88, on by default since latch92: `kern.fuxi_cpu_camera` = 1 sets the CPU speeds by the
  stock software's rule while the camera is on (`package/CameraClock.h`): 1.25
  times the demand, 1.27, 1.56 and 1.73 GHz for a CPU that is busy all the time,
  no UI floor. Ours goes to the highest speed from 70 % busy on, and the frame
  floors hold it there. The first 3 s after opening keep our rule; the stock
  software also opens the camera at the top. The rule covers the camera alone,
  because the whole stock governor (latch52, 29 Dec) made app launches take 1.4 s
  instead of 0.8 s. On the phone (30 Dec) 8.1 to 8.3 W instead of 8.3 to 8.9 W, the estimate of the
  CPUs 0.35 instead of 0.7 W, all frames shown. `fuxi-small-cores.patch` now moves at the
  stock software's limits for the A510 cores (51 and 61 % of a core).
  latch87 (30 Dec: no gain in the camera, idle or scrolling, so it stays off): `patches/xnu/fuxi-small-cores.patch`. XNU leaves the choice
  of a cluster for each thread group to a performance controller, and this board
  has none, so all work from default priority up prefers the A715 cores. In the
  camera (30 Dec, 8.5 to 8.7 W with or without a log stream) they ran at 1.9 GHz
  and about 85 %, with the A510 cores mostly at 10 to 35 %. Android's camera on the
  same phone took about 3.9 W (2.2 W of it assumed from USB, brightness not
  matched) with the A510 cores at 65 %, the A715 cores at 1.1 GHz, the X3 asleep
  and every layer on a display plane. `kern.fuxi_small_rule` = 1 lets the default
  and user-initiated threads of a group prefer the A510 cores while each of them
  fits there; 2 adds the higher threads of groups that are neither an application
  nor critical. The default is 0. `kern.fuxi_small_stat` counts the moves,
  `kern.fuxi_layers` the flips by number of display planes, and `[fuxi-top]` shows
  where a kernel thread goes on. Host test: `scripts/test-small-cores.py`.
  latch94: `kern.fuxi_psci_idle` (0..4) and `kern.fuxi_panel_park` (0..2) switch the
  idle state of the cores and the cores parked with the panel off while the phone
  runs; `kern.fuxi_autorefresh` reads whether INTF_1 sends frames by itself. The
  defaults do not change.
  latch94 (not run yet): `patches/drivers/qcom-display-send-once.patch`
  (QcomDsiDcsDisplay 45aaa4f and ed67acb, night/integration) turns off the
  automatic refresh that the boot loader leaves on. The display hardware read and
  sent the whole frame 120 times a second with nothing new to show, also with the
  panel off. `kern.fuxi_dpu_auto` = 1 (boot argument `dpu-autorefresh=1`) brings it
  back for comparison; `kern.fuxi_autorefresh` also counts the frames.
  `patches/drivers/qcom-display-panel-sleep.patch`: with `kern.fuxi_panel_sleep` = 1
  the panel gets Sleep In (0x10) after Display Off, and Sleep Out with 120 ms on the
  way back. The registers that turn its regulators off are not sent. Off by default.
  `package/GpuPowerProbe.cpp` takes the last accepted vote as the GPU level (UniXNU-fuxi
  04a29a6): after the display had been off, the GPU could stay at the lowest level.
  `kern.fuxi_gpu_governor` = 1 selects the GPU governor of Linux's msm driver
  (UniXNU-fuxi 0c854f0): no level held for a touch, twice the frequency for 50 ms when
  the display still waits for a frame 3 ms before its refresh
  (`native_legacy_fence_wait` of GopFramebuffer names that frame). Its authors
  measured the same frame rate at 518 instead of 648 MHz in Weather. 0, the rules so far,
  stays the default until it is measured here.
  ArmCpu 3e255bb: `kern.fuxi_psci_idle` = 5 selects the idle state as the stock kernel
  does; `armcpu-psci-idle=2` stays the default.
  NativeMetal: a second write of a surface through another wrapper refreshes the copy
  that a rotated wrapper keeps, and a shader that needs a longer uniform range than the
  one copied for the shader before it gets it (UniXNU-nuwa 0011).
  latch83: `patches/xnu/fuxi-walt-demand.patch` (UniXNU-fuxi
  night/integration d2d9fc2) keeps the demand of every thread as the stock
  scheduler does. With `kern.fuxi_prime_rule` = 2 the X3 runs only threads that
  need more than 95 % of a gold core, and the governor gives a CPU the speed for a
  task as soon as the task runs there. The default stays 1 (upstream's is 2): the
  X3 for threads that submit GPU work, and for any foreground thread while the GPU
  is below 25 % busy. On the phone (30 Dec) 2 gave no gain in a scroll (4.7 to
  4.9 W, 1.3 to 1.5 % late frames with both) and took 0.4 W more in the camera
  (9.1 against 8.7 W), so the default stays 1.
  Measured on latch82 (30 Dec, 64 s per arm, arms alternated): scrolling takes
  5.22 W with 1.3 % late frames at `kern.fuxi_skin` = 0 and 4.18 W with 4.4 % at 2.
  The camera takes 8.8 W at both 0 and 1, with the case at 45 to 53 C. The default
  stays 0.
  latch81: `kern.fuxi_skin` limits the CPU speeds by the case
  temperature with the tables of the stock software (`package/ThermalSkin.h`, from
  UniXNU-fuxi night/camera-power-cpu 5cc7025): 0 = no limits as before, 1 = the
  stock camera scene while the camera is on, 2 = the normal scene as well.
  `kern.fuxi_skin_mc` reads the temperature. It is the stock sum of four
  thermistors and the battery, not the `vskin=` of the charge limits. The governor
  had no limit from the case at all: Gold and Prime ran at 1.9 to 2.3 GHz in the
  camera with `vskin=` above 50 C, where the stock tables allow at most 1.5 GHz
  from 41 C on. The default follows from power and frames on the phone.
  latch79 (30 Dec): `kern.fuxi_mem_cap` limited the governor's memory request to
  the top, half or none. A scroll drew 5.4, 5.6 and 5.0 W with 1.3, 1.2 and 1.3 %
  late frames, the camera 8.7, 8.8 and 8.7 W, two runs each and single samples
  4.9 to 6.0 W apart. No gain outside the noise; the switch is gone again.
  latch75: two switches for the speeds under a touch, both at the
  behaviour so far. On latch71 (30 Dec) a scroll in Settings drew 4.5 to 5.0 W and
  held the GPU at 680 MHz while 25 to 30 % busy, and the Gold and Prime votes at
  2.8 and 2.96 GHz with Prime about 5 % busy. The cause of the CPU part: the UI
  floors end at 25 % GPU load, which a scroll passes. `kern.fuxi_cpu_ui` (TTAABB,
  257560) sets that threshold and the floors of Gold and Prime;
  `kern.fuxi_gpu_touch` (0) makes a level the floor under a touch instead of
  holding the top one. On the phone (30 Dec, scroll in Settings, four
  settings, two passes): 4.9 W as before, 4.8 W with 604540, 5.6 W with GPU level
  5, 5.7 W with both; single samples from 4.2 to 6.7 W, late frames 1.3 to 1.6 %.
  No gain outside the noise, so the defaults stay.
  latch45 (diagnostic): `patches/drivers/gop-framebuffer-multilayer-frame-records.patch`,
  applied to `drivers/GopFramebuffer` in `package.yml`. The multi-layer flip
  path now records the request time, flip time and GPU fence wait, so
  `kern.fuxi_frames` can tell the cause of a late frame. Remove once upstream
  fills these fields. Runs on the device (28 Dec): most late frames are late
  requests, few are GPU or display.
  latch47 (diagnostic): `patches/drivers/fuxi-fts-touch-lag.patch`, applied to
  FuxiFtsTouch after the report-rate patch. The touch thread logs each contact
  set it hands to the HID source; `kern.fuxi_touch_lag` joins that log with the
  frame records (finger down to first frame, age of the newest position at the
  latch, gaps under a moving finger). A root write to `kern.fuxi_touch_play`
  (decimal AABBCCDDD, see `package/BootDiagExport.c`) plays a drag at the
  controller's pace through the same path,
  because `fuxi-sh swipe` injects in user space and skips this driver. Runs on
  the device (29 Dec): 10.5-12.3 ms from a new position to its frame, 15-28 ms
  from finger down to the first frame, without the panel's own delay. Remove
  once the scroll lag seen with a real finger is explained.
  latch49: `package/ShaderCacheKeep.h` with the launchd job
  `org.unixnu.fuxi.shadercache`. `iconservicesagent` can only write below
  `/var/tmp`, which iOS empties at boot, so it compiled about 340 GPU shaders
  on every boot. The job puts the saved cache back at boot and saves it again
  150 s later. Remove once NativeMetal has a cache place that this process can
  write and that survives a boot. Host test:
  `scripts/test-shader-cache-keep.py`. Runs on the device (29 Dec): 345 of 352
  pipelines come from the cache, and the agent used 11.5 s of CPU by second 68
  instead of 18.5 and 18.8 s. One saved cache was gone after the next boot.
  latch50 only: a scheduler patch moved foreground threads to an idle Prime core
  after 1 ms. Prime's share of foreground time rose from 10% to 15%, launches
  did not get shorter (median 655 ms off, 648 ms on, 16 each), so it is removed.
  latch50: `fuxi-sh reboot-fastboot` resets the SoC without unmounting, so
  changes that APFS still held in memory were lost (the likely cause of the lost
  cache). It now commits the data volume (`F_FULLFSYNC`) before the reset. A file
  written right before the reset was there after the next boot (29 Dec).

## Permanent port infrastructure (not planned for removal)

These are our native platform implementation, not temporary patches. Keep them
out of the shim count; upstreaming individual fixes is optional.

- XNU platform patch series under `patches/` (SM8550 memory, scheduler, idle,
  auth store, appsync, display/GPU support, etc.).
- Pure-kernel drivers and their tests: `NativeIOA2Audio`, `QcomCs35l41Audio`,
  `FuxiCamera`, `FuxiVirtualUvc`, `QcomPmicFlash`, `QcomQshSensors`,
  `QcomSdx70Baseband`, `QcomDsiDcsDisplay`, `QcomIris`, `Adreno740`/`NativeMetal`,
  `ShengUfs`, `FuxiFtsTouch`, `QcomPmicHaptics`, `Ath12kWifi`, `QcaBluetooth`,
  `QcomDwc3`, `ShengHidInput`, `GopFramebuffer`.
- `AppleAuthStore` compatibility stack (`apple_auth_compat=true`,
  `ios-auth-compat=1`, `ios-store-compat=1`; `libunixnu_apple_auth_store.dylib`,
  `unixnu-anisetted`, `unixnu-nacd`, optional `unixnu-sapd`) for non-Apple-SEP hardware. It is
  an architectural compatibility component, not a quick shim; revisit only if
  a cleaner native auth path becomes feasible.
- Board definitions in `board.toml` / `dts/fuxi.dts` (memory map, 16 KiB/4 KiB
  paging, partition layout, peripherals, boot arguments).

## Retired

| ID | Area | What it was | Retired by / reason |
| --- | --- | --- | --- |
| P-000 | Baseband Voice bind guard | `da6afd7` rejected excess host `Bind Subscription` requests locally with `QMI_ERR_CLIENT_IDS_EXHAUSTED`. It kept the modem from crashing but left CommCenter's MO Dial client unbound, so outgoing calls failed with `QMI_ERR_NO_SUBSCRIPTION (0x5f)`. | Replaced by P-001 (`418218e`, `c234575`): alias the extra host clients to the bound primary and drive the native call lease for MO/MT. |
| P-006 | Display / DPU9 latch | `drivers/GopFramebuffer` fork `ec3e090` latch frame-counter fallback. | latch21 retried upstream `526b52c` (#30+#32); #32 introduced 5 s `IOMFB swap_wait_gated` stalls on fuxi, so latch22 pins upstream `94af491` (#30 HW VBlank CoarseOvershoot) with upstream fuxi glue instead; strict counter guard retained. |

  latch99: `patches/drivers/adreno740-surface-order.patch` (Adreno740 5caf765),
  applied to drivers/Adreno740 after adreno740-device-writes.patch: the two rings are
  ordered around shared surfaces. `patches/drivers/fuxi-fts-touch-bus-retry.patch`
  (FuxiFtsTouch 482a3b1, aa3f8d0), after fuxi-fts-touch-lag.patch: shared locks and
  repeated SPI transfers. modelcatalogd stays off (8 s of CPU after a start).
  latch98: reading `kern.fuxi_system_cache` reset the chip on latch97 (it read all 32
  slices); a read no longer touches a register, and a written offset reads that one.
  latch98: `scripts/data/fuxi-air-fc-manifest.jsonl` holds 634 shader specializations that
  the phone compiled on its first start of latch97 (`nm-fc.jsonl` in the caches of
  cameracaptured, backboardd, Camera and videocodecd) and that UniXNU 8cf5077c does not
  list; `build-fuxi-runtime.py` adds them to its list, so the build compiles them. On
  latch97 the camera service compiled 125 shaders itself, 24 s of CPU time over all cores;
  the first opening showed its picture after about 4 s, later ones after 1.0 to 1.4 s.
  latch96 (not run yet): NativeMetal `fuxi/latch96` compresses the full-screen surfaces of
  the window server. On latch93 linear full-screen passes took 78 to 89 % of the GPU time of
  a frame (app switching 6.2 ms, Control Center 4.7 ms, Weather sideways 13.1 ms) although
  the display reads UBWC. `rot-ubwc`: the image of a sideways frame is UBWC. `display-ubwc`:
  a display surface moves to its UBWC companion while other work is in flight, and a rotated
  wrapper writes that companion. Off with `NM_A740_DISABLE:rot-ubwc,display-ubwc`.
  latch95 (not run yet): `kern.fuxi_system_cache` (`package/SystemCache.h`) shows the
  slices of the SM8550's shared cache and turns on the processors' one (1) or the five
  that Linux turns on at every start (2); 0, the default, leaves the boot loader's state.
  Only the GPU's two slices were set up before. Encodings are those of Linux
  `llcc-qcom.c` for version 4.1; the ones of the nuwa port differ and are not used.
  `kern.fuxi_layers` counts layers by their surfaces instead of the request's second mask
  and keeps the masks and rectangles of the last frame with more than one.
  package.yml builds with the shader compiler that UniXNU 8cf5077c pins for iOS (Mesa
  3fd4d5d, compiler only) and caches it; NativeMetal is UniXNU fdd5aefa merged into the
  fuxi branch (compositor shaders compile in 10 ms instead of 62 ms on its authors' host).
  `kern.fuxi_rest_vsync` is 2 by default: 4 s after the last input a moving picture is
  shown at every second vblank. Weather on latch93: 6.78 W at 120, 5.26 to 5.52 W at 60
  frames a second, every frame on its vblank; input brings 120 back at once.
  `gop-framebuffer-fence-wait.patch` did not build for iOS (run 52771278069): the time a
  swap asks to be shown at is only known in the macOS request layout. On iOS the record
  now says 0, unknown, and the governor takes the next refresh. `com.apple.modelcatalogd`
  (models of Apple Intelligence, 13 s of CPU after a start) is among the disabled services.
  latch101: GopFramebuffer 3b5b00c (UniXNU `night/frame-log`) instead of 94af4914, three
  faults of the frame timing. iOS is told when each frame was shown, so that its timer
  follows the panel (120.78 Hz) instead of running at 120.00; a finished frame waits for
  the refresh CoreAnimation asked for (`kern.fuxi_timed_present` = 2, 0 shows it at once);
  apps start a frame together with the compositor instead of 4 ms earlier (`board.toml`).
  `kern.fuxi_frame_log` holds the last 1024 frames. `gop-framebuffer-fence-wait.patch`
  went, the driver has it. Not measured here; before it the authors saw 156 of 1023
  frames of a fling a refresh early.
  latch102 (built apart from latch101): fewer wakes at rest. Orientation and raise-to-wake
  come from the sensor hub (QcomQshSensors e8166f67, `kern.fuxi_sensors`), peripheral
  interrupts go to the small cores (`armcpu-spi-mask=7`), akd no longer signs in again
  once a second (AppleAuthStore d2f55f1), and the speaker no longer runs the iPhone
  closed-loop protection that failed 375 times a second. `kern.fuxi_usb_pause` measures on
  battery with the cable in. Not measured here.
  latch101 did not link: GopFramebuffer 3b5b00c refers to `native_legacy_canvas`, which
  `package/LegacyDisplayProbe.cpp` now answers with false (size of the boot framebuffer).
  latch106 = latch105 + rule 2 by default + `patches/drivers/fuxi-sdx70-calls.patch` + the camera and
  call services (`cameracaptured`, `callintelligenced`) on. latch107 = latch106 + `PosterBoard` on +
  `patches/drivers/fuxi-camera-steady-exposure.patch` + NativeMetal 44702e4 (tile drawing fixes of latch104;
  `vsc` passed five rounds of app switching on 2 Jan 2027). Try with a SIM: a call in both
  directions with sound, the speaker button, the screen at the ear, the call while another
  app is open, 4G and 5G in Settings, data and SMS. Not run yet.
  latch105 = latch101 + latch102 + `patches/drivers/fuxi-camera-focus-reference.patch`. A phase
  offset found at the contrast peak of one scene was used for every later scene. On latch100
  (2 January 2027) a laptop screen left -31 DAC and the next object, a calculator on a desk, was
  locked with all 25 windows asking for 37 to 59 lens steps farther. Offsets above 17 steps are
  measured again. Host test with the old code fails, with the new one passes; not run on the phone.
  Rule 2 of `kern.fuxi_prime_rule` is the default now (`edge-gpu-render-boost=2`). Measured on
  latch100 with the owner opening search, widgets and apps, rules 1, 2, 1 in turn: 61, 102 and
  61 frames a second while the screen changed, 52, 14 and 45 % late, 78, 18 and 34 ms from a tap
  to its frame. Under rule 1 SpringBoard's main thread ran 100-200 ms at a time and was seen on
  the X3 in 3 of 64 samples. The rounds were not identical, and the case went from 38 to 42 C
  under rule 2, so its power is still to be measured.
  A new or emptied Data partition needs one start with `data-reset=1`: without it RamBlock reports
  state 7, every write fails and the launch policy panics with error 16 (latch100, 2 January).
  latch100: `patches/xnu/fuxi-walt-demand.patch` follows UniXNU-fuxi main 9c0aa52. With
  `kern.fuxi_prime_rule` = 2 the scheduler also takes the frames that CoreAnimation
  reports for each app (start, end, deadline): a thread that builds them belongs on the
  X3 (`kern.fuxi_frame_prime`), a tick every 4 ms moves a thread that a gold core cannot
  carry, and a CPU that gets such a thread has its speed raised at once
  (`waltRaise` in `package/CpuFreqProbe.cpp`, within the limits of the last window;
  `kern.fuxi_walt_raises` counts them). Left out: the launch boost and the performance
  counters. Under rules 0 and 1 no report is read, no tick runs and no speed is raised.
  Not measured here yet; the authors saw frames above 16.6 ms fall from 3.2 to 0.2 %.
  Host test: `scripts/test-walt-frames.py`.
  NativeMetal: compute blurs without a barrier (UniXNU/NativeMetal pull request 191),
  14 to 23 ms of a frame became 3 to 4 on Adreno 690; not measured on Adreno 740.
  `kern.fuxi_wakes` lists how often each kernel thread ran.
  latch99: `kern.fuxi_stall` (`package/BootProcessProbe.c`, off until root writes 1) samples
  the threads while a frame is missing. A recording of the owner's own use of latch97 (30 Dec)
  had late frames that were mostly requested late, up to 56 ms, with four to six cores busy;
  the scripted drags had shown mostly late GPU work. The samples say whether backboardd's
  render thread, SpringBoard and the application in front run, wait for a core or are blocked,
  and what the cores run. Host test: `scripts/test-stall-recorder.py`. 13 more recorded
  shader specializations are compiled by the build.
  iCloud (`fuxi/icloud`, not run yet): AppleAuthStore `6078d22` (zero-VM iCloud NAC/APNs,
  self-2FA, store GUID alignment), `unixnu-nacd` on `127.0.0.1:19836` with a launchd job
  (first start downloads the pinned macOS 27.0.1 AppleAccount/apsd slices from Apple's CDN),
  the 8 iCloud sync/mail/Find My daemons in the XNU auth allowlist, and P-013. Test iCloud
  sign-in and account creation with a data connection.
