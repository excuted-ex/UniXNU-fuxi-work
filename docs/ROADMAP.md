# Roadmap

What to do next, in order, and where each piece comes from. Written on 2 January 2027 after going through 1,047 repositories (found by search and through the forks of UniXNU, UniXNU-fuxi, NativeMetal and FuxiCamera), the commits since 15 December of the 737 that changed since then, all branches of our drivers and the open pull requests. 13 repositories could not be read, and at most the newest 100 commits of each were. The commit lists were filtered by words and by device; only the work named here was looked at more closely. Another project's numbers are theirs; nothing here counts for this phone until it is measured on it.

**Rules for every step:** one subject per image; a switch where one is possible; measure old, new, old in the same start; keep what helps, leave the rest off. The boot partition is never flashed. Mark a step here when it is done, with its result.

State: `[ ]` open, `[~]` built but not measured, `[x]` done, `[-]` dropped.

## 0. Full reading of Kerfand-0721/UniXNU-fuxi (2 January 2027)

Every file, patch, boot argument, driver pin and side branch of its `main` (`596ca63`) was compared with ours. The pieces that are
not listed in the steps below:

- [~] **Stock CPU speed rules** (latch109, `kern.fuxi_cpu_rule=1`, not measured; ours from CameraClock.h, already used with the camera) (`49a733b`, `61e4a4f`, `a2651a1`, `FuxiCpuDcvs.h`). Ours asks for 1.5 times the load, goes to the top from
  70 % busy and holds the big cores at 75 and 60 % (100 % with the GPU at 25 % or more) for 1 s after each touch. Stock asks for 1.25 times
  the load, and a touch raises only the small cores, for 100 ms; 1.0 GHz for the others while a list scrolls. Upstream gives no power
  figure. Lower floors alone were within the noise here (latch75), so this needs a switch and a measurement of power and late frames.
- [x] **Linux GPU speed rule**, `kern.fuxi_gpu_governor` 0, 1, 1, 0 on latch105, 2 January: no gain. Late frames, rule 0 and 1: Control Center 7.4 and 6.8 %,
  Settings 2.2 and 2.7 %, Weather opened and closed 13.1 and 15.5 %. While scrolling 3.8 and 3.4 W against 3.5 and 3.7 W. 0 stays. The power at rest in
  Weather varied too much (2.3 to 4.7 W) to say anything. The rule of the secure world (0b) is another one and still open.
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
- [ ] **NPU as Apple Neural Engine** (Hexagon v73, `cdsp=1 native-ane=1`), after calls, camera, heat and stutter. Three parts:
  - kernel: `package/BaldurCdsp`, `package/BaldurANE` in Kerfand-0721/UniXNU-fuxi (`7b777ee`, `d0a530c`), off by default there;
  - the program that hands the models over: PiPiGaui/NativeHexagon (`baldur_aned.mm`, HTP modules for v73). Checked on macOS 27.3 with small models on a Xiaomi
    Pad 6S Pro, same chip; large models and iOS are not. A second way without that program: DinnerABC/NativeANE (macOS 27.3). For Metal: NativeMetal PR 170;
  - modem: its RMTFS window overlaps the memory of the NPU; it moves to 0x9c200000 first (`cec2f55`). Repeat the SIM test after that.
  Look first whether iOS asks for it at all and measure power; no speed or power figures were given.
- [ ] **Writable shader module cache** (NativeMetal `892233c`, in main): Kerfand gives 4.1-5.5 s to 97 ms for the first start of a Safari WebGL/WebGPU test.
  May help first starts of programs that compile shaders. Missing here; comes with `ec57ce5`. Same for the CoreImage and Genshin Impact fixes.
- [ ] **Three performance modes** that switch CPU, GPU and heat limits together, with the slider in Settings.
- [ ] **Boot self-check** (`fuxi-selfcheck`, 13 tests at each start) and **hardware JPEG** (`cam-jpeg=1`).
- [ ] **Boot arguments that differ**: `native-ufs-ah8=5`, `armcpu-psci-idle=5`, `gpu-dcvs-boost-ms=100`, three more background jobs off
  (ReportMemoryException, siriactionsd, modelcatalogd). `mi-pps=1` is the 67 W charging: ask the owner first.
- [ ] **Shader compiler fast path** (`ir3-fuxi-tight-sy-icache-fastopt.patch`) and nine CPU-saving NativeMetal commits.

## 0b. Third scan, 2 January 2027, afternoon

1,079 repositories, 160 changed since the morning, all of their 1,033 branches, 1,510 commits not seen before. Titles and descriptions
were read for the repositories of this chip, the code for the pieces marked (code). HackiOS is set aside on the owner's wish.

For the next image, by expected use:

- [~] **Stock GPU speed rule of the secure world** (latch109, `kern.fuxi_gpu_governor=2`, not measured), `msm-adreno-tz` (UniXNU-fuxi `c204971`, `6f3882c`) (code): asked every 10 ms while
  there is work, more than 50 ms busy goes to the top, 80 ms without work to the bottom. It is upstream's default since today; no figures
  given. A third choice next to `kern.fuxi_gpu_governor` 0 and 1.
  Kerfand-0721/UniXNU-fuxi took it on 2 January (`3b81fc1`, switch `kern.unixnu_gpu_governor`, state `kern.unixnu_gpu_tz`). `5e0b0f5` is needed with it:
  the level table must be published as a whole 16 KiB page, or the rule reports a failure and the old one runs on. No measurement upstream.
- [ ] **NativeMetal main `ec57ce5`** (PR 196) (code): passes of one draw and small passes skip the tile memory on the Adreno 740 too, short
  present, fewer barriers in compute, less work at each submit. Ours is 44702e4 on an older base. New and large: try it in an image of its own.
- [ ] **NativeMetal PR 195** by Kerfand, open: measured on a Xiaomi 13 with iOS 27.0.1, offscreen 1080p 1466 to 2415 frames a second,
  fill rate 17.2 to 26.7 GPixel/s. Synthetic tests; no result for late frames.
- [ ] **Front camera photos in 4:3** (FuxiCamera `afd2848`) (code): the size 4896x3672 is missing in our stripe table as well, so the
  driver refuses it and iOS drops the photo. Needs `2dc7df0` first. Take the camera series in order: `42fd1e5`, `d1d8f83`, `eaf50af`, `2dc7df0`, `afd2848`.
- [ ] **Demanding threads on the prime core** (lesser-panda/xiaomi-13-ultra-macos `25da99c`) (code): a busy thread loses priority and so the
  fast core. Measured there on this chip: one thread 25 % faster, 3.74 to 4.42 W, 5 % less energy for the same work. May help app starts;
  costs peak heat. Has a live switch. Our rule 2 chooses differently: compare first.
- [ ] **Tap and scroll told apart** (wh1stl3/UniXNU-nuwa `b925c57`), Xiaomi 13 Pro, iOS 18.6.2: a tap raises the small cores only, for 100 ms. Late
  frames there stayed about the same (82 to 88 in four tests), so it costs no smoothness; power was not given. Supports the stock CPU rules of section 0.

Later:

- [ ] **L3, system cache and memory clocks from measured misses and traffic** (UniXNU-fuxi `night/busdcvs` `9b4f0ca`): merged and taken back
  the same day (`2b08efe`), never run on a phone when written. Wait.
- [ ] **QcomIris**: players that finish after each frame keep their decoder (`1091bed`, was 11 frames a second in QQ); H.264 headers of
  animated covers (`7facd1a`). Add to step 7.
- [ ] **OpenGL ES in apps** (NativeMetal `808e847`, `6bcf9a4`, `d7a4bb8`, `75570f5`): upside down, black or wrongly coloured pictures.
- [ ] **Speaker through the stock graph** is in upstream's main now (`8bc506d`, `080ebdd`, `a9a5920`), **haptics** too; Kerfand took the
  haptics back (`3cbfbc6`).
- [ ] **Load of the wallpaper service**: measured here on latch105, 2 January, on, off, on: late frames in Control Center 7.7, 3.4, 6.9 %,
  the difference on the GPU side; Settings 2.7, 2.2, 2.6 %; Weather 18.1, 16.9, 17.5 %. Keep the wallpaper, find what it makes the GPU draw.
- [ ] **Touch polled less often at rest** (AizawaHikaru233/UniXNU-dada-ios27 `1cd7b80`, Xiaomi 15): 4, 12, then 25 ms; kernel at rest 5.3 to
  1.6 % of the CPU there, together with other changes. First check whether our touch driver polls at all.
- [ ] **16-bit address space numbers** (same commit; +15 to 17 % in three CPU tests there, other chip). UniXNU-enuma put it off. Check the chip first.
- [ ] **Scheduler, storage and GPU wake races** (UniXNU-nuwa `0b37216`, `a1537f8`, `db18732`, `4b77de5`, `5b5a120`, `a769f39`): same chip,
  iOS 18; Control Center there 0 to 1 late frames in a test. Read the code of each piece before taking it.
- [ ] **Large USB transfers** (melvincarroz/ios-hyper `4a89a10`, `974cc10`), **HEVC capabilities** (QcomIris PR 8, open), **Wi-Fi signal
  bounds for joining by itself** (UniXNU-socrates `60b2a7b`).
- [ ] **Modem keeps its service at a cold start and a SIM change** (GIT-LINCC/nx789j-hakios-ios26 `264dbc0`, `b758948`, other modem): compare
  only if the SIM test of latch106 shows lost service.
- [x] The Weather fault of the Xiaomi 13 Pro (`70394ec`, a lost register in jump tables): our build tool already leaves jump tables alone.

## 0c. From the catalogue of every scanned change (2 January 2027)

27,224 changes were collected; the titles of those on phones and tablets with this chip, and of the shared drivers, were searched by subject for pieces
missing above. **Known by title only**: read the code and compare with ours before taking one; some may be here already. Repositories: F = UniXNU/UniXNU-fuxi,
N = wh1stl3/UniXNU-nuwa (13 Pro), M = Mrioosts/UniXNU-fuxi, J = justin-wg/UniXNU-fuxi, K = huoxk/UniXNU-socrates (K60 Pro), Z = ZMZMB/fuxi-mrioosts,
R = shuoYun114/UniXNU-marble, S = SadNutWall/UniXNU-fuxi, KF = Kerfand-0721/UniXNU-fuxi, L = lhdswl/UniXNU-fuxi.

**Stutter**
- [ ] Prime core for the main thread of the app, not the compositor (S `1a15eeb`), demand from frame deadlines (S `2e9811c`), scheduler tick for running
  threads (S `0caf3da`), the thread that builds frames (S `c8d6816`): compare with our rule 2.
- [ ] Frame released inside the refresh before its target (S `1b3bbd6`); scanout woken when the GPU fence retires (R `77521bc`); low-load frames paced (R `9d39d74`).
- [ ] A715 cores preferred over A710 and debug checks of the scheduler off (KF `0a79daf`, N `a1c81d9`).
- [ ] 120 Hz smoothness audit (M `9be3ca8`), render gate and AIR cache in memory (M `a162944`), frame pacing and edge filter (N `15e0eed`, `6215b91`).
- [ ] Shared read-only shader modules and shader compiles on the large cores (Kerfand NativeMetal `9e91fd9`).
- [ ] Prime core parked when it is not needed (N `3008bc1`).

**Heat, power and sleep**
- [ ] Stock thermal curves and governor (J `bda55cf`), stock case limits for the CPU (F `fbe785b`), board temperature sensors (K `29cef7f`).
- [ ] Slower polling of the CPU and GPU governors when quiet or dark (KF `58178fb`), idle burn cut in six places (J `f7cf5e6`).
- [ ] Apple's own performance controller bridged, AppleCLPC (M `656b8e0`): large, look only after the stock rules.
- [ ] Motion service obeys the report interval (M `4177849`); log service drains the CPU (Z `f514f6a`); noisy background daemons on small cores (N `5874a7b`).
- [ ] System sleep: wake filter and order (F `09198cd`, `70e7a95`), Wi-Fi radio off in sleep (F `b6f6506`, L `b104f9c`), sound and Bluetooth after sleep (F `8f6604f`),
  mobile data wakes the phone (S `355c68f`), long sleep and wake resets (N `743a71e`).
  Kerfand-0721/UniXNU-fuxi switched it on for iOS on 2 January (`3b81fc1`: `platform-sleep=1 platform-sleep-votes=1`); ours is on for macOS only. Needs
  their newer `FuxiSleep.cpp` and its own image: a phone that does not wake is the risk.
- [ ] Case sensors: a failed reading leaves the old value marked as good (`3b81fc1`, `FuxiAdc5Therm.h`). Small; the case limit itself already drops failed readings here.
- [ ] Fault to avoid: `gpu-ifpc=1` froze a Xiaomi 13 for 20 s (M `a8e5309`), against M `2086ef7`; fix offered in J `b6c9fa1`. Bluetooth heat (N `ab1370d`).
- [ ] UFS write booster (R `e482f53`), asynchronous UFS (N `67ea24e`): faster app starts.

**Display**
- [ ] Brightness: sunlight mode (QcomDsiDcsDisplay `7b4f3d3`), smooth ramps at wake and sleep (N `aa4748b`, `0ef5b3e`, K `6f52724`), no clash of brightness and frames (`2ee278c`).
- [ ] **Hardware layers**: video straight to the display (`c6133dd`, J `f810c7f`, `e0605c7`), latching of several layers (`00a2ace`): read for section 6.
- [ ] Always-on display (UniXNU-nuwa `b3d00db`, `0cb64d8`, `7e4c108`), corner radius 118 px (F `09b2093`). Dynamic Island and status bar (F `98386a3`, `3c0c467`) are in latch113.

**Modem, calls and position**
- [ ] IMS calls with sound in the handset and local ringback (R `1be2d21`, `afd843a`), signal bars with calls over 4G (S `14dea20`), hang at a lost bearer (xiaocao-chn/UniXNU-fuxi `cfef90c`).
- [ ] GPS: positioning unlocked at the start of a session (S `71e4643`), bridge to CoreLocation (hanzi123-bilp/fuxi-camera-kerfand `f241c32`).

**Wi-Fi, Bluetooth, AirDrop**
- [ ] Joins by itself and shows the signal: RSSI bounds (Z `3aa9b0a`), event filter that ends a 60 s reconnect loop (Z `bf4b597`), 60 s icon delay (Z `c000fde`).
- [ ] AirDrop next to Wi-Fi (M `806f9ea`, `6c600fa`, Z `f959840`), AirPods window (M `8657fcb`).

**Sound, touch and sensors**
- [ ] No stutter and drift of sound (J `16bdaf1`, `e034d62`), quiet start of the amplifier (N `c5e869c`), microphone position (J `5c29efc`), sound after wake (M `20d139b`).
- [ ] Compass, level and motion for apps (M `17ae1ee`), automatic brightness (Z `4b13edc`, K `7952ef9`, `2205855`), no priority inversion in the sensor link (QcomQshSensors `c6d6e7a`).
- [ ] Palm and edge filter of the stock system (N `6215b91`), double tap to wake (N `5f0848c`).

**Camera and video**
- [ ] IFE settings checked against the stock ones (FuxiCamera `5d050df`, `677cdd6`), ISO in the photo data (`9d2e032`), tone curve of linear stills (`2bc848c`).
- [ ] Motion data for the video stabilizer, 10 bit video, HLG and P3 photos (yiteei/UniXNU-fuxi `4d19f86`, `43222c2`, `dd6af1a`).
- [ ] Scaler: fence waits, mapped surfaces kept for 1 s, coherent target (F `9762be8`, `03b51a1`, `264c76a`): less CPU in the camera.

**Security and the rest**
- [ ] Fingerprint stored across restarts, unlocking (KF `0af978a`, `fe546c0`, L `4f9edbc`); face unlock in 2D of mjq-3/unixnu-fuxi-main `d8bfeba` is weak: not as a lock.
- [ ] All apps use the whole screen (1952160545/fuxi-ci-safe-ttbr1-20261229 `5cca641`); restart and power off through the firmware (wansui976/UniXNU-fuxi `dc3d58e`).
- [ ] Measuring tools: per-frame display times (S `68af1d9`), stacks of running threads (yiteei/UniXNU-fuxi `3d7cace`), counters of one thread (S `71e4643`).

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
- [~] **Call sound and buttons** (latch108c, not run yet): own voice (TX decimators 1 and 3), volume keys, mute button, answers to Apple's AUDIO
  service for the 2.0 s wait of VirtualAudio.plugin at a speaker change. Not proven that CommCenter sends that request here; the kernel log line
  `COACHZ audio: message 0x31` of the first call shows it.
- [~] **Mobile data opened by iOS itself** (latch113, not run yet): CommCenter may Start and Stop the Internet call on `pdp_ip0`; the driver's
  bearer stays until that call is connected and comes back when it is lost for a minute. `kern.fuxi_ios_data` tells the owner and the Starts.
  Not proven that CommCenter starts one: it has no free context yet, and a log of its start at boot is needed when `starts=0`.
- [~] **"Could Not Activate Cellular Data Network"** at the first start of Safari although mobile data works: our own bearer carries the data on
  `pdp_ip0`, while CommCenter has no context for it (`pdp=-3`, `kDataNotSupported{context is not assigned}`) and reports every start as failed.
  CommCenter has to get our bearer as its internet context. Until then a wrong alert must not be shown while the bearer is up.
- [ ] **Modem comes back after a crash without a restart**: after the crash of 2 Jan 2027 (`vs.c:227`) CommCenter's reset only cleared the
  crash flag and the message link; the modem firmware was not loaded again and the phone stayed at "No Service".
- [~] **Mobile data with the card in slot 2** (latch108c, not run yet): the modem keeps the empty slot 1 for data, so the bearer never starts.
  `[fuxi-data]` lists every condition every 10 s.
- [ ] **Apple's noise suppression and microphone modes** (Voice Isolation, Wide Spectrum). Cellular calls go from the microphone to the modem on the
  audio DSP with Qualcomm's own voice processing (graph of the stock firmware); Apple's modes do not touch that sound. They need the call sound as
  PCM through iOS. WhatsApp and FaceTime use Apple's processing; whether the modes appear and work there is not checked.
- [~] **Minimised call visible again** (latch113, not run yet): SpringBoard took the iPhone X status bar without an island for the 360x800 pt screen,
  so a call in the background had no indicator. The status bar with the Dynamic Island on the camera hole is taken over from UniXNU-fuxi.
- [ ] **Rest of the call screens**: screen off at the ear, hang up from both sides, incoming call, SMS.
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
