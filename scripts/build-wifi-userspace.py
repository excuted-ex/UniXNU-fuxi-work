#!/usr/bin/env python3
"""Stage the native wpa_supplicant daemon, launchd job, and WCN7850 firmware for fuxi's Data addon."""
import argparse
import hashlib
import http.client
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

DEVICE = Path(__file__).resolve().parents[1]


def fetch(req: urllib.request.Request) -> bytes:
    """The whole answer. A short loss of the network must not end a build that already ran for an hour."""
    for attempt in range(8):
        try:
            with urllib.request.urlopen(req, timeout=120) as response:
                return response.read()
        except (OSError, http.client.HTTPException) as error:   # URLError, timeouts, resets, a cut answer; HTTPError of 4xx ends it at once
            if attempt == 7 or 400 <= getattr(error, 'code', 0) < 500:
                raise
            print(f'  {req.full_url}: {error}, again in {5 << attempt} s', flush=True)
            time.sleep(5 << attempt)
    raise AssertionError


def find_ath12k(explicit, unixnu):
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if (p / 'tools/build-supplicant.py').is_file():
            return p
        raise SystemExit(f'Ath12kWifi missing tools/build-supplicant.py: {p}')
    candidates = [DEVICE / 'drivers/Ath12kWifi', unixnu / 'drivers/Ath12kWifi']
    feeds = unixnu / 'out/feeds'
    if feeds.is_dir():
        candidates.extend(sorted(feeds.glob('Ath12kWifi-*')))
    for c in candidates:
        if (c / 'tools/build-supplicant.py').is_file():
            return c.resolve()
    raise SystemExit('Cannot locate Ath12kWifi component checkout; pass --component')


def main():
    default_pagesize = int(os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('target', choices=('ios27', 'macos27'))
    parser.add_argument('--unixnu', type=Path, default=DEVICE.parent / 'UniXNU')
    parser.add_argument('--component', type=Path, default=None, help='Path to Ath12kWifi checkout')
    parser.add_argument('--firmware', type=Path, default=DEVICE / '.cache/firmware/wcn7850')
    parser.add_argument('--pagesize', type=int, default=default_pagesize, choices=(4096, 16384),
                        help='Code-signature page size in bytes (default: UNIXNU_PAGE_SIZE or 16384)')
    args = parser.parse_args()

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    (out / 'report.json').unlink(missing_ok=True)

    unixnu = args.unixnu.expanduser().resolve()
    component = find_ath12k(args.component, unixnu)
    firmware_prefix = re.search(
        r'^#define SHENG_WIFI_FIRMWARE_PREFIX "([^"]+)"$',
        (DEVICE / 'package/WifiFirmware.h').read_text(),
        re.M,
    ).group(1)

    firmware_source = args.firmware.expanduser().resolve()
    firmware_identity = json.loads((DEVICE / 'firmware/wcn7850/manifest.json').read_text())
    firmware_manifest = firmware_identity['files']
    if not {'amss.bin', 'm3.bin', 'board-2.bin'} <= firmware_manifest.keys():
        raise SystemExit('missing required WCN7850 firmware inputs in manifest')

    shutil.rmtree(out / 'firmware', ignore_errors=True)
    (out / 'firmware').mkdir()
    for name, expected in firmware_manifest.items():
        if name not in ('amss.bin', 'amss2.bin', 'm3.bin', 'board-2.bin'):
            raise SystemExit('unsupported WCN7850 firmware name: ' + name)
        source = firmware_source / name
        if source.is_file():
            data = source.read_bytes()
        else:
            url = (
                firmware_identity['repository'].rstrip('/') + '/-/raw/'
                + firmware_identity['revision'] + '/'
                + firmware_identity['directory'].strip('/') + '/' + name
            )
            req = urllib.request.Request(url, headers={'User-Agent': 'UniXNU-fuxi/1.0'})
            data = fetch(req)
        if len(data) != expected['bytes'] or hashlib.sha256(data).hexdigest() != expected['sha256']:
            raise SystemExit(f'WCN7850 firmware differs from manifest: {name}')
        if not source.is_file():
            source.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=source.parent, prefix=name + '.', delete=False) as cache:
                temporary = Path(cache.name)
                cache.write(data)
            try:
                os.replace(temporary, source)
            finally:
                temporary.unlink(missing_ok=True)
        (out / 'firmware' / name).write_bytes(data)

    join = os.environ.get('UNIXNU_WIFI_JOIN')
    if join:
        (out / 'firmware/join.txt').write_bytes(Path(join).read_bytes())

    macos = args.target == 'macos27'
    supplicant_target = 'macos' if macos else 'ios'
    subprocess.run(['bash', str(component / 'tools/fetch-sources.sh')], check=True)
    subprocess.run([sys.executable, str(component / 'tools/build-supplicant.py'), '--target', supplicant_target], check=True)

    for name in ('bin', 'etc/wifi', 'daemons'):
        (out / name).mkdir(parents=True, exist_ok=True)
    binary = out / 'bin/unixnu-wpa_supplicant'
    shutil.copy2(component / f'out/wpa-{supplicant_target}/bin/wpa_supplicant', binary)
    binary.chmod(0o755)

    entitlements = out / 'entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({} if macos else {'com.apple.private.security.no-container': True}))
    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', str(args.pagesize),
        '--identifier', 'org.unixnu.wifi.supplicant',
        '--entitlements', str(entitlements), str(binary),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit('signed supplicant has no CDHash')

    (out / 'etc/wifi/wpa_supplicant.conf').write_text(
        '# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n'
    )
    job = {
        'Label': 'org.unixnu.wifi.supplicant',
        'ProgramArguments': [
            '/private/var/ngpu/bin/unixnu-wpa_supplicant' if macos else '/usr/libexec/unixnu-wpa_supplicant',
            '-Dsheng', '-ien0', '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s',
        ],
        'RunAtLoad': True,
        'KeepAlive': True,
        'ThrottleInterval': 3,
        'UserName': 'root',
        'Umask': 0o77,
        'ProcessType': 'Interactive',
    }
    (out / 'daemons/org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))

    if not macos and (DEVICE / 'package/fuxi-logdump.m').is_file():
        sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
        logdump_bin = out / 'bin/fuxi-logdump'
        subprocess.run([
            'xcrun', 'clang',
            '-target', 'arm64e-apple-ios27.0',
            '-isysroot', sdk,
            '-O2', '-g0', '-fobjc-arc',
            '-framework', 'Foundation',
            str(DEVICE / 'package/fuxi-logdump.m'),
            '-o', str(logdump_bin),
        ], check=True)
        logdump_bin.chmod(0o755)
        logdump_ent = out / 'logdump-entitlements.plist'
        logdump_ent.write_bytes(plistlib.dumps({
            'com.apple.private.security.no-container': True,
            'platform-application': True,
            'com.apple.private.logging.diagnostic': True,
            'com.apple.diagnosticd.diagnostic': True,
            'com.apple.private.logging.stream': True,
        }))
        subprocess.run([
            'codesign', '--force', '--sign', '-', '--pagesize', str(args.pagesize),
            '--identifier', 'org.unixnu.fuxi.logdump',
            '--entitlements', str(logdump_ent), str(logdump_bin),
        ], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(logdump_bin)], check=True)
        logdump_job = {
            'Label': 'org.unixnu.fuxi.logdump',
            'ProgramArguments': ['/usr/libexec/fuxi-logdump'],
            'RunAtLoad': True,
            'KeepAlive': {'SuccessfulExit': False},
            'ThrottleInterval': 5,
            'UserName': 'root',
        }
        (out / 'daemons/org.unixnu.fuxi.logdump.plist').write_bytes(plistlib.dumps(logdump_job))

    files = [
        path for name in ('bin', 'etc/wifi', 'daemons', 'firmware')
        for path in sorted((out / name).rglob('*')) if path.is_file()
    ]
    (out / 'report.json').write_text(json.dumps({
        'built': True,
        'target': args.target,
        'cdhash': match[1],
        'hardware_verified': False,
        'firmware_prefix': firmware_prefix,
        'daemons_prefix': 'Library/LaunchDaemons' if macos else 'daemons',
        'files': {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files},
        'supplicant': json.loads((component / f'out/wpa-{supplicant_target}/report.json').read_text()),
    }, indent=2) + '\n')
    print(f'staged signed native Wi-Fi service: {out}; CDHash {match[1]}')


if __name__ == '__main__':
    main()
