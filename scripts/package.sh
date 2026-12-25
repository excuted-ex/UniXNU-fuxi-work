#!/usr/bin/env bash
# UniXNU-fuxi packaging entrypoint.
# Builds and packages boot.img, payload.img, kernel.macho and package.manifest.json
# via UniXNU's "unixnu release" pipeline for Xiaomi 13 (fuxi, SM8550).
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/package.sh [OPTIONS] [-- EXTRA_UNIXNU_ARGS...]

Options:
  --os <PROFILE>          Target OS profile (default: ios-27.0.1-24A446-v57ap).
  --unixnu <path>         Path to UniXNU checkout (overrides UNIXNU_ROOT and board.toml).
  --page-size <16k|4k>    CPU page size (default: 16k; GPU SMMU always uses 4 KiB pages).
  --ram <12gb|8gb|all>    UEFI RAM memory-map target (default: 12gb).
  --uefi <path>           Path to uefi-fuxi checkout (forwarded to unixnu).
  --init-data             Create a new installation Data seed if none exists (forwarded).
  --skip-extract          Skip official HyperOS ROM firmware download/extraction.
  --dry-run               Print resolved paths and command without building.
  -h, --help              Show this help text and exit.

Any other options (such as --no-deps, --check, --unique-chip-id, --data-ramdisk, --ipsw)
are forwarded directly to "unixnu release".
EOF
}

DEVICE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OS_PROFILE="${FUXI_OS_PROFILE:-ios-27.0.1-24A446-v57ap}"
UNIXNU_ARG="${UNIXNU_ROOT:-}"
PAGE_SIZE_RAW="${UNIXNU_PAGE_SIZE:-16k}"
RAM_RAW="${FUXI_RAM_GB:-12gb}"
UEFI_ARG="${UNIXNU_UEFI:-}"
INIT_DATA=0
SKIP_EXTRACT=0
DRY_RUN=0
NO_DEPS=0
EXTRA_ARGS=()

while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help)
      usage
      exit 0
      ;;
    --os)
      [ $# -ge 2 ] || { echo "error: --os requires a value" >&2; exit 2; }
      OS_PROFILE="$2"; shift 2
      ;;
    --os=*)
      OS_PROFILE="${1#*=}"; shift
      ;;
    --unixnu)
      [ $# -ge 2 ] || { echo "error: --unixnu requires a path" >&2; exit 2; }
      UNIXNU_ARG="$2"; shift 2
      ;;
    --unixnu=*)
      UNIXNU_ARG="${1#*=}"; shift
      ;;
    --page-size)
      [ $# -ge 2 ] || { echo "error: --page-size requires 16k or 4k" >&2; exit 2; }
      PAGE_SIZE_RAW="$2"; shift 2
      ;;
    --page-size=*)
      PAGE_SIZE_RAW="${1#*=}"; shift
      ;;
    --ram)
      [ $# -ge 2 ] || { echo "error: --ram requires 12gb, 8gb, or all" >&2; exit 2; }
      RAM_RAW="$2"; shift 2
      ;;
    --ram=*)
      RAM_RAW="${1#*=}"; shift
      ;;
    --uefi)
      [ $# -ge 2 ] || { echo "error: --uefi requires a path" >&2; exit 2; }
      UEFI_ARG="$2"; shift 2
      ;;
    --uefi=*)
      UEFI_ARG="${1#*=}"; shift
      ;;
    --init-data)
      INIT_DATA=1; shift
      ;;
    --skip-extract)
      SKIP_EXTRACT=1; shift
      ;;
    --dry-run)
      DRY_RUN=1; shift
      ;;
    --no-deps)
      NO_DEPS=1
      EXTRA_ARGS+=("$1"); shift
      ;;
    --)
      shift
      EXTRA_ARGS+=("$@")
      break
      ;;
    *)
      EXTRA_ARGS+=("$1"); shift
      ;;
  esac
done

case "$PAGE_SIZE_RAW" in
  16k|16K|16384)
    PAGE_SIZE_LABEL="16k"
    PAGE_SIZE_BYTES="16384"
    ;;
  4k|4K|4096)
    PAGE_SIZE_LABEL="4k"
    PAGE_SIZE_BYTES="4096"
    ;;
  *)
    echo "error: unsupported --page-size '${PAGE_SIZE_RAW}' (expected 16k or 4k)" >&2
    exit 2
    ;;
esac

case "$RAM_RAW" in
  12|12gb|12GB)
    RAM_LABEL="12gb"
    RAM_TARGETS=(12)
    ;;
  8|8gb|8GB)
    RAM_LABEL="8gb"
    RAM_TARGETS=(8)
    ;;
  all|ALL)
    RAM_LABEL="all"
    RAM_TARGETS=(12 8)
    ;;
  *)
    echo "error: unsupported --ram '${RAM_RAW}' (expected 12gb, 8gb, or all)" >&2
    exit 2
    ;;
esac
PRIMARY_RAM_GB="${RAM_TARGETS[0]}"

if [ -n "$UNIXNU_ARG" ]; then
  UNIXNU="$UNIXNU_ARG"
else
  UNIXNU=$(python3 - "$DEVICE/board.toml" <<'PY'
import sys, tomllib
package = tomllib.load(open(sys.argv[1], 'rb')).get('package', {})
if 'unixnu' not in package:
    sys.exit('board.toml needs [package] unixnu = "<path of the UniXNU checkout>"')
print(package['unixnu'])
PY
  )
fi
case "$UNIXNU" in
  /*) ROOT="$UNIXNU" ;;
  *) ROOT=$(cd "$DEVICE/$UNIXNU" && pwd) ;;
esac
[ -f "$ROOT/unixnu" ] || { echo "error: UniXNU entrypoint not found at $ROOT/unixnu" >&2; exit 1; }

export UNIXNU_PAGE_SIZE="$PAGE_SIZE_BYTES"
export UNIXNU_GPU_BACKEND="native"
export UNIXNU_UNIQUE_CHIP_ID="${UNIXNU_UNIQUE_CHIP_ID:-00000001}"
export FUXI_RAM_GB="$PRIMARY_RAM_GB"
if [ -n "${UNIXNU_FIRMWARE_DEFINES:-}" ]; then
  BASE_FW_DEFINES="${UNIXNU_FIRMWARE_DEFINES},"
else
  BASE_FW_DEFINES=""
fi
export UNIXNU_FIRMWARE_DEFINES="${BASE_FW_DEFINES}FUXI_RAM_GB=${PRIMARY_RAM_GB}"

RELEASE_ARGS=(release -D "$DEVICE" --os "$OS_PROFILE" --gpu-backend native)
[ -n "$UEFI_ARG" ] && RELEASE_ARGS+=(--uefi "$UEFI_ARG")
[ "$INIT_DATA" = 1 ] && RELEASE_ARGS+=(--init-data)
[ ${#EXTRA_ARGS[@]} -gt 0 ] && RELEASE_ARGS+=("${EXTRA_ARGS[@]}")

if [ "$DRY_RUN" = 1 ]; then
  echo "device:        $DEVICE"
  echo "unixnu:        $ROOT"
  echo "os:            $OS_PROFILE"
  echo "page_size:     $PAGE_SIZE_LABEL ($PAGE_SIZE_BYTES bytes)"
  echo "gpu_backend:   native"
  echo "ram_target:    $RAM_LABEL (FUXI_RAM_GB=${RAM_TARGETS[*]})"
  echo "skip_extract:  $SKIP_EXTRACT"
  echo "command:       python3 $ROOT/unixnu ${RELEASE_ARGS[*]}"
  exit 0
fi

# Fetch Ath12kWifi Linux sources on first build.
if [ "$NO_DEPS" = 0 ] && [ ! -d "$DEVICE/drivers/Ath12kWifi/deps/linux" ]; then
  if [ -f "$DEVICE/drivers/Ath12kWifi/tools/fetch-sources.py" ]; then
    python3 "$DEVICE/drivers/Ath12kWifi/tools/fetch-sources.py"
  elif [ -f "$DEVICE/drivers/Ath12kWifi/tools/fetch-sources.sh" ]; then
    bash "$DEVICE/drivers/Ath12kWifi/tools/fetch-sources.sh"
  fi
fi

# Zero-config official Xiaomi 13 HyperOS ROM firmware download & extraction.
if [ "$SKIP_EXTRACT" = 0 ]; then
  python3 "$DEVICE/scripts/download-fuxi-firmware.py" --device "$DEVICE"
  python3 "$DEVICE/scripts/extract-fuxi-firmware.py" --device "$DEVICE" --delete-archive
fi

python3 "$ROOT/unixnu" "${RELEASE_ARGS[@]}"

WORK_DIR="$ROOT/out/fuxi/$OS_PROFILE/fuxi"
INPLACE_SHIM=""
if [ -n "$UEFI_ARG" ] && [ -f "$UEFI_ARG/BootShim/InPlace.S" ]; then
  INPLACE_SHIM="$UEFI_ARG/BootShim/InPlace.S"
fi
if [ -f "$WORK_DIR/boot/boot.img" ]; then
  if [ -n "$INPLACE_SHIM" ]; then
    python3 "$DEVICE/scripts/repack-fuxi-inplace-boot.py" "$WORK_DIR/boot/boot.img" --shim "$INPLACE_SHIM"
  fi
  cp -f "$WORK_DIR/boot/boot.img" "$WORK_DIR/boot/boot-${PRIMARY_RAM_GB}gb.img"
  for RAM_GB in "${RAM_TARGETS[@]:1}"; do
    export FUXI_RAM_GB="$RAM_GB"
    export UNIXNU_FIRMWARE_DEFINES="${BASE_FW_DEFINES}FUXI_RAM_GB=${RAM_GB}"
    FW_ARGS=(build firmware -D "$DEVICE" --os "$OS_PROFILE" --skip-preflight)
    IMG_ARGS=(bootimg -D "$DEVICE" --os "$OS_PROFILE" -o "$WORK_DIR/boot/boot-${RAM_GB}gb.img")
    if [ -n "$UEFI_ARG" ]; then
      FW_ARGS+=(--uefi "$UEFI_ARG")
      IMG_ARGS+=(--uefi "$UEFI_ARG")
    fi
    python3 "$ROOT/unixnu" "${FW_ARGS[@]}"
    python3 "$ROOT/unixnu" "${IMG_ARGS[@]}"
    if [ -n "$INPLACE_SHIM" ]; then
      python3 "$DEVICE/scripts/repack-fuxi-inplace-boot.py" "$WORK_DIR/boot/boot-${RAM_GB}gb.img" --shim "$INPLACE_SHIM"
    fi
  done
fi
