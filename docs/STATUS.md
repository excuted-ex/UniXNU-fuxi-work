# State of the port (31 December 2026, work resumed on 2 January 2027)

Xiaomi 13 (`fuxi`), Snapdragon 8 Gen 2 (SM8550), 8 GB + 128 GB, iOS 27.0.1 `24A446`. Details for each build are in [PATCHES.md](../PATCHES.md), for each subsystem in [porting.toml](../porting.toml).

## Builds

| Build | Commit | State |
| --- | --- | --- |
| `latch97` | `06eea23` | Ran on the phone; most measurements below are from it |
| `latch98` | `1ae4f16` | Built and started on the phone; not measured |
| `latch99` | `8f0438c` | Pushed; its build was cancelled, so it never ran |
| `latch100` | `ca9633e` | New prime-core rule with frame deadlines, blurs without a barrier, `kern.fuxi_wakes`; not run yet |

**New installation (2 January 2027).** The iOS partition had been deleted in between. It was created again with 40 GiB instead of 32 (LBA `20124416..30610175`); Android kept its data. `latch100` is built for it, with a new, empty Data volume of 22 GiB. Do not start images before `latch100`: they look for Data in the old place.

The first start runs the iOS migration once, which installs the system apps in Data. The first attempt to build `latch100` failed because cached build files held the repository's old name in their paths; the caches are now kept per repository name.

New in `latch98`: 634 shader specializations are compiled by the build instead of on the phone, and reading `kern.fuxi_system_cache` no longer resets the phone.

New in `latch99`:

- `kern.fuxi_stall`, a recorder of what the threads do while a frame is missing (off by default).
- GPU work waits for a surface that the other ring still writes.
- Three attempts for each transfer from the touch controller.
- The app list is kept between starts through built-in boot arguments.
- 13 more shader specializations are compiled by the build.

## Measurements

Battery readings plus an assumed 2.2 W from the USB port; the CPU share is an estimate from the stock energy model. "Rest" is GPU, memory, camera hardware and everything else together.

| Situation | Total | Screen on, idle | CPU | Rest |
| --- | --- | --- | --- | --- |
| Screen on, idle | 2.1 W | 2.1 W | – | – |
| Scrolling | 4.5 W | 2.1 W | 0.8 W | 1.6 W |
| Switching apps | 7.6 W | 2.1 W | 2.2 W | 3.3 W |
| Camera preview | 8.3 W | 2.1 W | 0.6 W | 5.6 W |

Android's camera preview on the same phone takes about 3.9 W, with the display at 60 Hz and every layer blended by the display hardware.

Late frames on `latch97` with played touches: 14 to 23 % when opening Control Center, 1.4 to 3.9 % when opening and closing apps, about 8 % in Weather. A frame of Control Center takes up to 6.7 ms of GPU time, with 14 to 19 full-screen passes.

## The stutter

A ten-minute recording of real use by hand gave a different picture than the played touches:

- 4 to 6 of the 8 cores were busy while browsing, against 1 to 3 in the tests.
- Most late frames were requested late, up to 56 ms, while the GPU wait in the longest ones was mostly 0 to 5 ms.
- After some touches the first new frame came only after 120 to 200 ms.
- The phone warmed from 45 to 49 °C. The tests had started at 41 °C, with two or three apps already open.

**Test with many apps that are not running yet, and on a warm phone.** The lighter tests miss this problem.

### Ruled out as the main cause

| Suspect | Why |
| --- | --- |
| GPU time | Short GPU waits in the longest stalls |
| Shaders compiled on the phone | About 12 in ten minutes, most in the first three; the stalls go on without them |
| Core types not recognised | The Edge scheduler runs and knows 5 performance and 3 efficiency cores |

### Settings without a measurable gain

GPU governor of Linux msm, deeper PSCI idle state, lower memory votes, a small-core rule, a prime-core rule, fixed GPU levels under touch, slower hidden telephoto sensor, `vsc` tile skipping. With `vsc` and `subpass-fence` both on, fast app switching locked up the phone; which of the two does it is not known.

## Next steps

The ordered list with sources is in [ROADMAP.md](ROADMAP.md). First: measure `latch100`, then the frame timing fixes.

To read `kern.fuxi_stall`: `R` is the render thread of backboardd, `S` SpringBoard's main thread, `A` the main thread of the app in front. `r` means running, `q` waiting for a core, `w` blocked. Many `q` point to load and scheduling, `w` to a service that answers late, `r` to the thread's own work.

iCloud sign-in and account creation wait for the `fuxi/icloud` build (AppleAuthStore `6078d22` + `unixnu-nacd`; see [ROADMAP.md](ROADMAP.md) section 8).

Also open: animations with the phone held sideways, USB charging with the screen on, camera colours, focus and flash, 3x on far objects, in-call voice, 5G, frozen video on some Safari pages, iCloud sign-in.
