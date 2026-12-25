# fuxi · iOS 27 on Xiaomi 13

Native iOS 27.0.1 (`24A446`, V57AP) port for Xiaomi 13 (`fuxi`, SM8550) with an **8+128 GB dual-boot** layout. HyperOS 4 stays intact; iOS boots **RAM-only** from a `boot-8gb.img` image, so a normal reboot always returns to Android.

Built on [UniXNU](https://github.com/UniXNU/UniXNU), [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) and [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi).

## Status

| Area | Status | Details |
| --- | --- | --- |
| Boot & storage | Working | 16 KiB CPU / 4 KiB GPU hybrid paging, persistent 14 GiB APFS Data, Memory Freezer + swap, RAM-only boot with `boot_a` untouched |
| Display & input | Working | DPU 9.0 direct scanout at 120 Hz, UBWC 4.0, native touch + HID buttons, OLED backlight |
| Audio & haptics | Partial | Speaker playback, WCD9385 microphone recording, CS35L41 amplifiers and PMIC haptics work; CS/LTE ringtone and call setup work, in-call voice (microphone + earpiece/speaker) fix is under hardware test |
| Connectivity | Partial | WCN7850 Wi-Fi + Bluetooth, USB/DVT; SDX70 baseband/QMI: LTE data and incoming CS calls work (ring + answer), in-call audio under test; 5G does not switch yet in auto mode |
| Graphics | Optimizing | Adreno 740 NativeMetal, AIR shader cache, GPU DCVS; framebuffer-fetch passes now stay in GMEM (`fb_sysmem=0`), compositor CPU/pass-count tuning continues |
| Media | Working | QcomIris hardware video decode; YouTube playback works in Safari |
| Apple services | Working | App Store, Settings, Photos, Music, Safari; Apple ID sign-in reaches 2FA (SMS code needs a trusted phone) |
| Camera | In progress | Sensors and H16ISP streams probe with V57AP logical IDs; live preview is still black |

### Known limitations

- In-call voice (microphone and earpiece/speaker) is not verified yet: ringing, call answer/control and LTE data work; a 4-channel HPMic uplink DSP fix is under test.
- 5G stays on LTE in auto mode and does not switch to 5G yet.
- Camera preview is not ready yet (sensor streams initialize; live preview remains black).
- Some Safari/WebKit video pages can trigger a display-swap freeze (`verify_swap`); a separate display/WebKit fix is pending.
- iOS-side thermal telemetry is incomplete; compositor/GPU power tuning is ongoing.

## 8+128 GB layout

- **32 GiB `unixnu` partition** carved from the end of `userdata` (`/dev/block/sda33`, LBA `22221568..30610175`). Android keeps `sda32` and boots by default.
- **RAM:** XNU sees **5.82 GiB** of the 8 GB RAM (4.875 GiB high-DRAM window + ~922 MiB outside bank; firmware/secure/GPU/modem reservations and the ABL FDT hole are excluded).
- **Data:** persistent 14 GiB APFS Data volume inside `unixnu`; iOS updates do not wipe it.
- **Never flash `boot_a`.** Flash only the `unixnu` root image; test iOS with `fastboot boot`.

## Quick start

Build with [`package.yml`](.github/workflows/package.yml):

```text
use_github_hosted=true   macos_label=macos-26-intel   ram=8gb
init_data=true           data_size_gib=14             unique_chip_id=<8 hex>
ios_air_cache=true       root_image=false
```

Install (dual-boot `unixnu` partition only):

```sh
fastboot flash unixnu userdata-root-sparse-unixnu-32g.img
fastboot reboot
```

Boot iOS from RAM (does not modify any partition):

```sh
fastboot boot boot-8gb.img
```

## Repository map

| Path | Purpose |
| --- | --- |
| `board.toml` | Board configuration, memory map, boot arguments, runtime environment |
| `drivers/` | Pinned UniXNU driver submodules (including `excuted-ex/FuxiCamera`) |
| `package/` | Kernel probes and runtime helpers |
| `scripts/` | Build, packaging, firmware and validation scripts |
| `os-profiles/` | iOS 27.0.1 `24A446` V57AP profile |
| `porting.toml` | Detailed per-subsystem verification record |
| `PATCHES.md` | Temporary workarounds, compatibility shims, and their native replacement/removal criteria |

## Credits and references

- [UniXNU](https://github.com/UniXNU/UniXNU) and [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)
- [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi)
- [NativeIOA2Audio](https://github.com/UniXNU/NativeIOA2Audio) and [QcomCs35l41Audio](https://github.com/UniXNU/QcomCs35l41Audio)
- [excuted-ex/FuxiCamera](https://github.com/excuted-ex/FuxiCamera)
- [excuted-ex/QcomSdx70Baseband](https://github.com/excuted-ex/QcomSdx70Baseband)
- [HackiOS / hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) — related Darwin-on-Android reference project and community registry at [hakios-developers.com](https://hakios-developers.com/)
