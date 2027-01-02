# Roadmap

What to do next, in order, and where each piece comes from. Written on 2 January 2027 after going through 1,047 repositories (found by search and through the forks of UniXNU, UniXNU-fuxi, NativeMetal and FuxiCamera), the commits since 15 December of the 737 that changed since then, all branches of our drivers and the open pull requests. 13 repositories could not be read, and at most the newest 100 commits of each were. The commit lists were filtered by words and by device; only the work named here was looked at more closely. Another project's numbers are theirs; nothing here counts for this phone until it is measured on it.

**Rules for every step:** one subject per image; a switch where one is possible; measure old, new, old in the same start; keep what helps, leave the rest off. The boot partition is never flashed. Mark a step here when it is done, with its result.

State: `[ ]` open, `[~]` built but not measured, `[x]` done, `[-]` dropped.

## 0. Full reading of Kerfand-0721/UniXNU-fuxi (2 January 2027)

Every file, patch, boot argument, driver pin and side branch of its `main` (`596ca63`) was compared with ours. The pieces that are
not listed in the steps below:

- [ ] **Stock CPU speed rules** (`49a733b`, `61e4a4f`, `a2651a1`, `FuxiCpuDcvs.h`). Ours asks for 1.5 times the load, goes to the top from
  70 % busy and holds the big cores at 75 and 60 % (100 % with the GPU at 25 % or more) for 1 s after each touch. Stock asks for 1.25 times
  the load, and a touch raises only the small cores, for 100 ms; 1.0 GHz for the others while a list scrolls. Upstream gives no power
  figure. Lower floors alone were within the noise here (latch75), so this needs a switch and a measurement of power and late frames.
- [ ] **Stock GPU speed rule**: `kern.fuxi_gpu_governor=1` is in our images, off and never measured. Upstream: Weather at rest 3.75 to 3.36 W.
  No build needed.
- [ ] **GPU held high after a touch**: `gpu-dcvs-boost-ms=100` there, 1000 here.
- [ ] **Prime core while scrolling**: thresholds 35 and 10 % (stock scroll hint) there, fixed 95 and 85 here.
- [ ] **Cache cleaning of large buffers by address** (`fuxi-dcache-by-address.patch`). Buffers of the size of the L3 or more are cleaned on
  the calling CPU only here: a candidate for damaged photos and 4K frames.
- [ ] **CommCenter without an eSIM**: two text fixups (`CommCenter` 0x1792224 and 0x911e44); without them SpringBoard and the Cellular page
  can wait for ever. Check in the SIM test of latch106.
- [ ] **Voltage and sleep counters of the chip** (`FuxiSleepStats.cpp`, `kern.unixnu_soc_sleep`): which part keeps the phone awake.
- [ ] **Kernel log that survives a reset** (`fuxi-log-tap.patch`, `BootLog.c`): recovery shows it as pstore.
- [ ] **Counters of one thread** (`kern.unixnu_pmu`): cycles, misses and stalls of a slow thread.
- [ ] **Stop only the Weather wallpaper** (`disable-execs=WeatherPoster`) if it ever stops the phone; the others stay.
- [ ] **Our launchd environment workarounds** of latch24 are gone there: test whether they still help.
- [ ] **Tap to wake, raise to wake, automatic brightness, performance slider in Settings** (`FuxiDisplayWake.m`).
- [ ] **Lock-screen passcode in software** (`FuxiPasscode.m`): no Secure Enclave behind it, so it protects little.
- [ ] **HDR video output as 10 bit RGB** (`CA_HDR_OUTPUT_PIXEL_FORMAT`) and an EDR headroom of 1.0 (QcomDsiDcsDisplay `1088e22`, `7584ddd`):
  otherwise HDR video is converted by the CPU and clips to white.
- [ ] **QcomIris: 21 commits missing here**, all about photos and video (see step 7). Most were written without a run on a phone.
- [ ] **NPU** (`cdsp=1 native-ane=1`): off there; its daemon is not in the repository.
- [ ] **Shader compiler fast path** (`ir3-fuxi-tight-sy-icache-fastopt.patch`) and nine CPU-saving NativeMetal commits.

## 1. Measure latch100

- [~] **Prime core by frame deadlines**: rule 2 is the default since latch105 (61 to 102 frames a second in use, 2 Jan 2027). Open: its power. Then `kern.fuxi_frame_prime` 0 and 1.
- [~] **Case temperature limit**: `kern.fuxi_skin` 0 and 2 under rule 2. It is off by default here, as in the build that reached 97 °C ([issue 128](https://github.com/UniXNU/UniXNU-fuxi/issues/128)). The chip's own limits from 90 °C are on. On `latch82` the limit saved 1 W in a scroll but raised late frames from 1.3 to 4.4 %. If rule 2 removes that cost, 2 becomes the default.
- [~] **5 MB of system cache for the processors**: `kern.fuxi_system_cache` 0 and 1. Upstream: memory stalls 21 to 18 %, 99th percentile of a frame's main thread 15.3 to 14.7 ms. Writing it may reset the phone.
- [~] **Stall record** (`kern.fuxi_stall=1`) and **wake counts** (`kern.fuxi_wakes`) while a person uses the phone.
- [~] **Blurs without a barrier**: no switch, compare Control Center with `latch98`.

## 2. latch101: frame timing (best new candidate for the stutter)

Upstream found three timing faults between CoreAnimation and the panel. They fit what we see: frames that are late although the GPU is not.

- [~] **Apps start a frame together with the compositor.** QuartzCore `MaxEarlyWakeupOffset` uses the 60 Hz value (4 ms), so a frame of about 4 ms makes the compositor's pass or misses it at random. UniXNU-fuxi `aa1fc76` (replaces `686fb75`): one shared cache patch in `board.toml`. Missing here. No live switch: compare with `latch100`.
- [~] **Tell iOS when each frame was shown.** Without it the timer of iOS runs at 120.00 Hz and the panel at 120.78 Hz; every 1.2 s a run of frames misses its refresh. GopFramebuffer `44f97d9`, UniXNU-fuxi `afabfac`. Our driver is older; check its iOS path when porting.
- [~] **Show each frame at the refresh it was asked for.** `gop-timed-present=2`, GopFramebuffer `e7ebc9d`, `1559b54`, `583d100`, `3b5b00c`. Here the option is on for macOS only.
- [x] Our GopFramebuffer patches moved from `94af491` to `3b5b00c`; one of the four was no longer needed.

Written on 2 January. Measure with `kern.fuxi_timed_present` 0, 2, 0 and `kern.fuxi_frame_log`; the first two have no live switch.

## 3. latch102: fewer wakes, less heat at rest

- [~] **End the sign-in loop of `akd`**: one TLS sign-in per second, 8 % of a core (AppleAuthStore `d2f55f1`). A related loop made the Xiaomi Pad 6 Pro overheat (hhyygg2009 `233be07`). First check in `kern.fuxi_wakes` and the process list whether it runs here.
- [~] **Peripheral interrupts to the small cores**, as stock: `armcpu-spi-mask=7` (UniXNU-fuxi `9565ff7`). Ours keep the gold cores awake.
- [~] **Orientation and raise-to-wake from the sensor hub** instead of a 25 Hz accelerometer stream that wakes four threads per sample (QcomQshSensors `e8166f6`). May also help the sideways animations; check.
- [ ] **Mobile data by interrupt** instead of a look every 20 ms (QcomSdx70Baseband `e177c44`).
- [ ] **Bluetooth receiver and modem link rest** when idle: 47 of 77 wakes per frame on the Pixel 4 XL (AlkalineDevelopment/hakios-coral `b3641c1`, `56a7082`).
- [ ] **USB log and flash log threads**: 500 wakes a second from 2 ms steps on the Xiaomi 12 Pro (amethyst8118/UniXNU-zeus `0f31fea`), 320 from usbmuxd on the Xiaomi 17 Pro Max (melvincarroz/ios-hyper `3c5bee1`). Look for the same in our threads.
- [ ] **Stock idle selection** `armcpu-psci-idle=5` by default. No gain measured here so far; try again once the wakes are fewer.
- [ ] **No battery notification every 2 s on the charger** (justin-wg/UniXNU-fuxi `129baf4`); check whether ours has it.
- [~] **Failing speaker loop**: the iPhone's closed-loop speaker protection fails 375 times a second while sound plays,
  15 to 20 % of a core in `audiomxd` (Mrioosts/UniXNU-fuxi `709bc3e`). Two VirtualAudio fixups, `latch102`. UniXNU-fuxi
  `080ebdd` turns the whole output processing off instead; take that only together with the stock speaker graph.
- [~] **Measure on battery with the cable in**: `kern.fuxi_usb_pause` (UniXNU-fuxi `0525594`), `latch102`.
- [ ] **Lower GPU clocks for video**: Mrioosts `972b567`, `6ef2282` report about 1 W less for 1080p video. First compare
  our `kern.fuxi_gpu_governor=1` (the stock rule) with 0 during a video; take their thresholds only if it does not help.
- [ ] **Jobs without hardware** (NFC, watch, accessory updates; lhdswl/UniXNU-fuxi `2136aed`): check first with
  `kern.fuxi_wakes` which of them run at all.

## 4. latch103: bus, memory and sleep

- [ ] **Stock interconnect framework** (`FuxiIcc`, UniXNU-fuxi `967c26b`): one vote made from all clients instead of drivers that overwrite each other. Needed by the next three.
- [ ] **Votes only while in use**: storage 50 ms (ShengUfs `23ae07d`, `f47a6ec`), touch 250 ms (FuxiFtsTouch `79d60fc`, `4835fbe`), USB (`99f4286`), Wi-Fi, modem.
- [ ] **L3, system cache and memory clocks from cache misses and bus monitors** (UniXNU-fuxi `9b4f0ca`, `b501b75`). Upstream has not run it on a phone.
- [ ] **Multimedia rails follow the display clock** once the camera is closed (UniXNU-fuxi `a8e0b1c`, `kern.unixnu_mm_idle`). Keep MXC at the camera domain's level (`47ba027`), or the camera gives no frames after a sleep.
- [ ] **Deep sleep**: our `FuxiSleep.cpp` exists but is off on iOS and wakes for every message of the sensor processor. Take the wake filter of the Redmi K60 Pro (huoxk/UniXNU-socrates `ae7f11c`, single sleeps above 70 s) and the staged tests, the display part and the votes of UniXNU-fuxi (`2a569ea`, `13c7ff4`, `af66b82`; Wi-Fi `a578743`; pull request 131).
- [ ] **Wake without waiting**: governor and GPU threads sleep 50 and 200 ms in fixed steps at wake
  (`CpuFreqProbe.cpp`, `GpuPowerProbe.cpp`); lhdswl/UniXNU-fuxi `3d0891a` wakes them at once.
- [ ] **Wake alarm and buttons** set up again when the power chip drops a command (UniXNU-fuxi `143fc6b`).

## 5. latch104: GPU

- [ ] **Tiled drawing**: two fixes are missing here, NativeMetal `18d42ca` (queued fragment state before the binning pass) and `456da11` (colour cache at the start of a submission). Tile skipping is off because it, or `subpass-fence`, locked up fast app switching. Apply, then turn on one of the two at a time. Elsewhere tiles saved 15 to 27 % of GPU time.
- [ ] **Imported surfaces stay mapped for a second** (NativeMetal `a1e94a8`, `413ae46`, `1d2fe3e`): fewer mappings in the camera and in lens changes.
- [ ] **Memory reclaim fixes** (`812805e`, `f2a7c28`, `d47ada9`, `b901096`) and the other merges of NativeMetal main: 96 commits we do not have. Merge into our branch and run both test suites.
- [ ] **Faster hang recovery**: Adreno740 `c91ec2c`, `4aaf13e`; compare with our `adreno740-freeze-recover.patch` first.
- [ ] **Uncached memory mapping fixes** in XNU: UniXNU pull requests 464 and 465.
- [ ] **Shader compiles do not wait for each other** (mingmingzhichu/hackios-hotdogb `6e22a95`): look for the same lock in our compiler.

## 6. Display hardware blends the layers

- [ ] **Colour matrix of video layers** from the surface itself instead of a guess by height (UniXNU-fuxi, `fb-attributes` in `build-fuxi-legacy-display-27.py`).
- [ ] The panel driver takes four layers in every fuxi tree, but CoreAnimation asks for one here. Kerfand's README claims four; the code shows the same driver default and no proof. The best lead is the Redmi Note 12 Turbo on iOS 27 (shuoYun114/UniXNU-marble `0f5536b`, `72878a6`, `7d0285f`): several layers there, video converted by Metal first. Find what makes CoreAnimation ask for more, then camera preview with two layers behind a switch, counted with `kern.fuxi_layers`.

## 7. Camera

- [ ] **Power**: voltage by clock step; PLL0 in standby without a stream (FuxiCamera `d1d8f83`).
- [ ] **Picture in other apps** (Magnifier, code scanner): `2dc7df0`. **Front lens shading**: `eaf50af`, compare with our own patch. **Settled exposure**, which the telephoto waits for: `42fd1e5`.
- [ ] **Lens calibration, integration time and zoom factor** (`a1092ac`, `93cfd73`, `1096f7e`), for lens changes and 3x.
- [ ] **Flash** (`45f5864`), **exposure compensation** (`243068a`), **HDR frame** (`b4c27f3`), **noise data** (`f4f6e05`).
- [ ] **Focus**: start without waiting for the exposure (UniXNU-fuxi `3003bcb`), nearest object (`846bc5a`), official flow (`cf93291`).
- [ ] **Photos and video**: HEIF tiles, colours, 10 bit, waiting for the GPU before reading (QcomIris `night/encoder-wait`), hardware JPEG for Live Photos (`7e0b8f5`, `c564fc2`), gyro for stabilization (QcomQshSensors `2d996ab`, `fed3995`).

## 8. Sound, touch and apps

- [ ] **Speakers through the stock protection DSP and graph** (QcomCs35l41Audio `0dc0678`, `810e169`, `b49c929`).
  Now complete upstream: `8bc506d`, `080ebdd`, `a9a5920` (25-module stock graph, 24 bit); upstream has no hardware result.
- [ ] **Haptic waveforms through the FIFO** (QcomPmicHaptics `10131a4`, NativeIOA2Audio `bb0f3af`).
- [ ] **Touch driver**: shared locks, and recovery at run time (FuxiFtsTouch `482a3b1`, `c893318`). Failed transfers are already repeated here.
- [ ] **Frozen videos**: hide AV1 from VideoToolbox (linggousi/UniXNU-fuxi `2ca6244`); decoder fixes for a change inside a stream (QcomIris `4fb6f54`, `f6c11ce`).
- [ ] **Video and screen recording**: Mrioosts/UniXNU-fuxi `43a505a`, `9461477`, `622bcf8` (large key frames lost,
  recording that stutters, wrong colours in short-video apps).
- [ ] **Games and OpenGL apps**: UniXNU-fuxi `a313c34`, `f827331`.
- [ ] **iCloud sign-in, push, App Store** (on hold): AppleAuthStore `5dcd67f`, `6078d22`.

## 9. New hardware

- [ ] **Fingerprint**: UniXNU-fuxi pull request 132 (7,018 lines), panel spot QcomDsiDcsDisplay pull request 18. No driver here yet.
- [ ] **Modem and network, next after latch105 is merged**: start without a SIM and the CommCenter state, then registration, data and SMS with a SIM. QcomSdx70Baseband fixes missing here: `ab69e26`, `f7d03b1`, `29531ac`, `108498d`; they need a cherry-pick, the pin `c6750ce` holds call fixes of its own.
- [ ] **Call audio**: QMI service 0x42 tells the modem that the audio DSP is up, and the DSP that the modem is up. Neither side is announced here (UniXNU-socrates `605106a`). Then the 4G/5G switch (NAS 0x0033), the speaker button and the microphone gain.
- [ ] **Calls over 4G and 5G**: Redmi K60 Pro, huoxk/UniXNU-socrates `a580c63`, `a670e58`, `53d080b`, `605106a`; signal bars QcomSdx70Baseband `ab69e26`. Needs a SIM card in the phone.
- [ ] **GPS**: UniXNU-fuxi `58aa8ac`, `0b78d51`, `f551014`.
- [ ] **67 W charging**: pull request 133, or UniXNU-fuxi `6a547b3`. Ask the owner first; charging faults can damage the battery.
- [ ] **Wi-Fi power save**: Ath12kWifi pull request 34, off by default there; its lost-packet fix is pull request 27.

## Not to be taken

- [-] **CPU limits off** (`cpufreq-skin=0` as a fixed choice): 97.2 °C.
- [-] **Drawing at 1206x2622**: the phone stops when Weather's wallpaper is drawn.
- [-] **The whole system cache setup at start**: it reset the phone.
- [-] **Higher heat trips** (90/95/104 °C on other phones): more speed, more heat.
- [-] **2 s of full clocks at every app launch**: only if launches stay slow after steps 1 to 3.
- [-] **TurnipMetal**: made for the Adreno 830 and macOS.

## Look again

Every few days: branches of UniXNU-fuxi, NativeMetal, GopFramebuffer and FuxiCamera; huoxk/UniXNU-socrates, justinthebergejr/UniXNU-salami, shuoYun114/UniXNU-marble, wh1stl3/UniXNU-nuwa, AlkalineDevelopment/hakios-coral, iola1999/hackios-redmi-k90-annibale (repeated start-up reads removed: 2.30 to 2.04 W), melvincarroz/ios-hyper.
