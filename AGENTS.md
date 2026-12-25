# Device agent guide

This repository owns the Xiaomi 13 (`fuxi`, SM8550) board DTS, peripheral wiring,
component selections, firmware manifests, partition layout, kernel driver wiring,
and packaging for `ios-27.0.1-24A446-v57ap`.

## Read first

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [device repository](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components), UniXNU `components.toml` |
| Hardware | [Device tree](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), `UniXNU-sm8550-common` `soc.toml` and DTSI |
| Kernel | [Source and patches](https://unixnu.com/xnu/source-and-patches), [patch reference](https://unixnu.com/xnu/patch-reference), `os-profiles/ios-27.0.1-24A446-v57ap/profile.toml` |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up), [records](https://unixnu.com/porting/records) |

## Architecture invariants (`fuxi`)

1. **All submodules & feeds live under `https://github.com/UniXNU/`** (`feeds.toml`, `.gitmodules`, `.github/workflows/package.yml`).
2. **16 KiB CPU + 4 KiB GPU hybrid**: keep `board.toml [arch].page_size = 16384`, `CONFIG_XNU_ARM64_16K_PAGES=y`, `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`, and `--pagesize 16384` for all runtime/trustcache signing.
3. **Pure-kernel drivers**: Audio + Haptics (`NativeIOA2Audio` + `QcomCs35l41Audio` + `QcomPmicHaptics`), Camera + Virtual UVC (`FuxiCamera` + `FuxiVirtualUvc` + `QcomPmicFlash`), Sensors + Proximity (`QcomQshSensors`), Display (`QcomDsiDcsDisplay`, locked 120 Hz, `vsync=120 vsync-fixed=1`, ProMotion disabled), Video (`QcomIris` with `-DQCOM_IRIS_ENABLE_ENCODER=1 -DQCOM_IRIS_HEAP_TABLES=1`), Baseband (`QcomSdx70Baseband` + `ModemProbe.cpp`), and `NativeMetal` (`gpu_backend = "native"`).
4. **12+256 GB LUN 0 `userdata` & OOBE skip**: `[userdata]` targets LUN 0 `userdata` (`first_lba = 3110976`, `last_lba = 62165000`, `lba_bytes = 4096`) via upstream `UniXNU/ShengUfs`; persistent Data (`data_gib = 195`) uses `skip_setup = true` (`--skip-setup`).
5. **Boot image, cmdline, and fileset budgets**:
   - Keep `boot.img <= 192 MiB` (`max_image_bytes = 201326592`) and `board.toml` `kernel_args < 1000` bytes (move always-on switches to `PE_builtin_boot_args[]` in `package/BootWatchdogPolicy.c`).
   - Build board kernel archives with `-Oz` to stay inside the V57AP `__TEXT_EXEC` gap; avoid large static arrays in `__DATA`.
   - Guard hot-path board XNU patches with `#if DEVELOPMENT || DEBUG` so the `RELEASE` LTO reference kernel keeps leaf instruction counts within XnuPrelink tolerance.
6. **Pre-push gate**: always run `python3 scripts/pre-push-check.py` and keep `porting.toml` updated for every changed subsystem area.
