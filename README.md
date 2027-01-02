# iOS 27 on Xiaomi 13 (fuxi) · Snapdragon 8 Gen 2 (SM8550)

An experimental native port of iOS 27.0.1 (`24A446`, V57AP) to the **Xiaomi 13**, code name **`fuxi`**, with the **Qualcomm Snapdragon 8 Gen 2 (SM8550, `kalama`)** and the Adreno 740. It runs the XNU kernel on the phone itself, not in an emulator, and boots from RAM beside Android (dual boot, 8 GB RAM + 128 GB storage).

It is built on [UniXNU](https://github.com/UniXNU/UniXNU). This repository holds the board part: device tree, drivers' wiring, patches, build and packaging.

> **Work resumed on 2 January 2027.** The system starts and most hardware works, but it is not fit for daily use: it stutters in real use, gets warm and drains the battery. The last build that ran on the phone is `latch98`; `latch99` is in `main` but was never built to the end. Where to go on: [docs/STATUS.md](docs/STATUS.md).

*Türkçe özet: [aşağıda](#türkçe-özet).*

## Device

| | |
| --- | --- |
| Phone | Xiaomi 13 |
| Model numbers | `2211133C` (China), `2211133G` (global) |
| Code name / board | `fuxi` (`xiaomi,fuxi`) |
| Processor (SoC) | Qualcomm Snapdragon 8 Gen 2, `SM8550`, platform `kalama` |
| Board identifiers | `qcom,board-id = <0x10008 0x0>`, `qcom,msm-id` 519 (`0x207`) and 536 (`0x218`), reference board `qcom,kalama-mtp` |
| CPU | 3 small cores (Cortex-A510), 4 big cores and 1 prime core (Cortex-X3) |
| GPU | Adreno 740 |
| Modem | Snapdragon X70 (SDX70) |
| Wi-Fi / Bluetooth | WCN7850 |
| Audio | WCD9385 codec, two CS35L41 amplifiers |
| Touch | ST FTM5 (FTS) |
| Display | 1080 × 2400 OLED, 120 Hz |
| Tested variant | 8 GB RAM + 128 GB storage |

Not for the Xiaomi 13 Pro (`nuwa`) or 13 Ultra (`ishtar`): they share the SM8550, but not the board, display or cameras.

## What works

Seen on the phone up to `latch98` (December 2026).

| Area | State | Notes |
| --- | --- | --- |
| Boot, storage | Works | RAM-only boot, Android untouched; persistent Data; 49 of 52 system apps are installed in Data and stay there |
| Display | Works | 120 Hz, compressed surfaces, brightness |
| Graphics | Works, slow in places | Adreno 740 through NativeMetal; some frames need 6.5 ms of the 8.3 ms |
| Touch, buttons, haptics | Works | Touches are sometimes answered late, see below |
| Camera | Works, unfinished | Front and three rear cameras show a live picture; colours, focus, flash and 3x switching are not finished |
| Speaker, microphone | Works | In-call voice is not verified |
| Wi-Fi, Bluetooth | Works | |
| Video | Works | Hardware decoding (Iris); some Safari pages freeze the picture |
| Cellular | Partial | LTE data and incoming calls worked; no switch to 5G; not tested again since |
| App Store, Safari, Photos, Music, Settings | Work | iCloud sign-in is not finished |

## Known problems

- **Stutter in real use.** With many apps opened by hand, frames arrive up to 56 ms late (8.3 ms is normal). The frame is requested late on the CPU side; the GPU is not the main cause. The exact cause is not known yet.
- **Power and heat.** About 4.5 W while scrolling, 7.6 W while switching apps and 8.3 W in the camera; Android's camera preview takes about 3.9 W. The figures assume 2.2 W from the USB port.
- **USB charging in iOS** does not keep up with the screen on.
- **Camera:** the first opening took about 4 s on `latch97`. `latch98` compiles those shaders ahead, but this was not measured.

Measurements and ruled-out causes: [docs/STATUS.md](docs/STATUS.md). Next steps in order, with their sources: [docs/ROADMAP.md](docs/ROADMAP.md).

## Before you try it

- Unlocking the bootloader and changing partitions can erase the phone. Back up first.
- **Never flash `boot_a`.** iOS is started with `fastboot boot`, so a normal restart returns to Android.
- The port needs its own `unixnu` partition of 32 GiB, taken from the end of `userdata`. The build's default full-size image **replaces Android's `userdata`**.
- Apple's and Xiaomi's system files are not part of this repository; the build fetches what it needs from their original sources.

### Build

Run [`package.yml`](.github/workflows/package.yml) in GitHub Actions:

```text
use_github_hosted=true   macos_label=macos-26-intel   ram=8gb
init_data=true           data_size_gib=14             unique_chip_id=<8 hex digits>
ios_air_cache=true       root_image=false
```

### Install and start

Write the root image to the separate partition only:

```sh
fastboot flash unixnu userdata-root-sparse-unixnu-32g.img
```

Start iOS from RAM; this writes to no partition:

```sh
fastboot boot boot-8gb.img
```

An image older than `latch99` needs `staged-apps=1 owner-staged-apps=0 ls-keep=1` in its boot arguments once the system apps are installed in Data. Without them the apps appear twice and the app list is rebuilt at every start.

### Memory and storage layout

- **Partition:** `unixnu`, 32 GiB, `/dev/block/sda33`, LBA `22221568..30610175`; Android keeps `sda32`.
- **RAM:** XNU sees 5.82 GiB of the 8 GB. The rest is reserved for firmware, secure world, GPU and modem.
- **Data:** a persistent 14 GiB APFS volume inside `unixnu`.

## Repository map

| Path | Content |
| --- | --- |
| [docs/STATUS.md](docs/STATUS.md) | Last state, measurements, ruled-out causes |
| [docs/ROADMAP.md](docs/ROADMAP.md) | Ordered next steps, where each piece comes from, what not to take |
| [PATCHES.md](PATCHES.md) | Every patch and workaround, by build |
| [porting.toml](porting.toml) | Findings and evidence for each subsystem |
| [board.toml](board.toml) | Memory map, boot arguments, partition layout |
| `dts/` | Device tree of the board |
| `drivers/` | Pinned driver submodules |
| `package/` | Board code compiled into the kernel, and helper tools |
| `patches/` | Patches for XNU and the drivers |
| `scripts/` | Build, packaging, checks and host tests |
| [AGENTS.md](AGENTS.md) | Rules for changing this repository |

## Credits

[UniXNU](https://github.com/UniXNU/UniXNU), [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common), [UniXNU-fuxi](https://github.com/UniXNU/UniXNU-fuxi), [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi), [NativeMetal](https://github.com/UniXNU/NativeMetal), [FuxiCamera](https://github.com/UniXNU/FuxiCamera), [NativeIOA2Audio](https://github.com/UniXNU/NativeIOA2Audio), [QcomCs35l41Audio](https://github.com/UniXNU/QcomCs35l41Audio) and [HackiOS](https://github.com/oosexgang/hakios-xnu-kernel).

This project is not affiliated with Apple, Xiaomi or Qualcomm. Their names are used only to say which hardware and software it concerns.

## Türkçe özet

Bu repo, iOS 27.0.1'i **Xiaomi 13 (`fuxi`)** telefonda, **Snapdragon 8 Gen 2 (SM8550)** işlemci üzerinde Android'in yanında çalıştıran deneysel bir projedir. Sistem RAM'den açılır, normal yeniden başlatmada telefon Android'e döner.

Ekran, dokunmatik, ses, Wi-Fi, Bluetooth, kameralar ve App Store çalışıyor. Gerçek kullanımda takılma, ısınma ve hızlı pil tüketimi sürdüğü için günlük kullanıma uygun değil. Çalışma 2 Ocak 2027'de yeniden başladı. Son durum: [docs/STATUS.md](docs/STATUS.md), sıradaki adımlar: [docs/ROADMAP.md](docs/ROADMAP.md).
