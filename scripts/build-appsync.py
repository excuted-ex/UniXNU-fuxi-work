#!/usr/bin/env python3
"""Build the V57AP (iOS 27.0.1 24A446) AppSync adapter for all user applications.

Reuses UniXNU/scripts/appsync/{AppSync.m,Signing.m,Signing.h,appinst.m,macho.py,signer.py}
against the V57AP OS executables (installd, MobileInstallationHelperService, SpringBoard)
without hardcoding J820AP SHA-256 pins or patching backboardd (fuxi hooks backboardd
brightness inside NativeAdrenoMetalPlugin.mm).
"""
import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import subprocess
import tempfile
from pathlib import Path


DYLIB = '/usr/lib/UniXNUAppSync.dylib'
HELPER = ('System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/'
          'com.apple.MobileInstallationHelperService.xpc')
SPRINGBOARD = 'System/Library/CoreServices/SpringBoard.app'
SPRINGBOARD_COPY = 'coreservices/SpringBoard.app'
TARGETS = {
    'usr/libexec/installd': 'libexec/installd',
    HELPER + '/com.apple.MobileInstallationHelperService':
        'helper/com.apple.MobileInstallationHelperService',
    SPRINGBOARD + '/SpringBoard': 'coreservices/SpringBoard.app/SpringBoard',
}
MACHO = (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf')


def run(*args, capture=False):
    return subprocess.run(
        [str(arg) for arg in args],
        check=True,
        capture_output=capture,
        text=capture,
    )


def sha(path):
    digest = hashlib.sha256()
    with path.open('rb') as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def details(path):
    result = run('codesign', '-d', '--verbose=4', path, capture=True).stderr
    return {
        name: re.search(r'^' + key + r'=(.+)$', result, re.M)[1]
        for name, key in (('cdhash', 'CDHash'), ('identifier', 'Identifier'))
    }


def entitlements(path):
    value = run('codesign', '-d', '--entitlements', ':-', path, capture=True).stdout
    return plistlib.loads(value.encode()) if value.strip() else {}


def sign(path, identifier=None, entitlement_file=None, pagesize=16384):
    options = (['--identifier', identifier] if identifier
               else ['--preserve-metadata=identifier,entitlements,flags'])
    if entitlement_file:
        options += ['--entitlements', str(entitlement_file)]
    run('codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
        '--digest-algorithm', 'sha256', *options, path)
    run('codesign', '--verify', '--strict', path)


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build(unixnu, os_root, output, pagesize=16384):
    appsync_root = unixnu / 'scripts/appsync'
    macho_mod = load_module('unixnu_appsync_macho', appsync_root / 'macho.py')
    signer_mod = load_module('unixnu_appsync_signer', appsync_root / 'signer.py')

    output.mkdir(parents=True, exist_ok=True)
    (output / 'report.json').unlink(missing_ok=True)

    # Preflight every OS executable before compiling or writing outputs.
    patched = {}
    original_shas = {}
    for source, dest in TARGETS.items():
        src_path = os_root / source
        if not src_path.is_file():
            raise SystemExit(f'Missing AppSync OS executable: {src_path}')
        raw = src_path.read_bytes()
        digest = hashlib.sha256(raw).hexdigest()
        original_shas[source] = digest
        patched[dest] = macho_mod.add_dylib(raw, DYLIB, digest)

    with tempfile.TemporaryDirectory(prefix='build-', dir=output) as temporary:
        work = Path(temporary)
        for directory in ('lib', 'libexec', 'helper', SPRINGBOARD_COPY):
            (work / directory).mkdir(parents=True)

        sdk = run('xcrun', '--sdk', 'iphoneos', '--show-sdk-path', capture=True).stdout.strip()
        flags = ['-target', 'arm64e-apple-ios27.0', '-isysroot', sdk, '-fobjc-arc', '-O2',
                 '-Wall', '-Wextra', '-Werror', '-framework', 'Foundation']

        # Build UniXNUAppSync.dylib (AppSync.m + Signing.m; fuxi handles backboardd brightness separately).
        run('xcrun', 'clang', *flags, '-dynamiclib',
            appsync_root / 'AppSync.m', appsync_root / 'Signing.m',
            '-install_name', DYLIB,
            '-Wl,-reexport_framework,Foundation',
            '-Wl,-compatibility_version,3000',
            '-Wl,-current_version,5027.0.69',
            '-o', work / 'lib/UniXNUAppSync.dylib')
        sign(work / 'lib/UniXNUAppSync.dylib', 'org.unixnu.appsync', pagesize=pagesize)

        # Build static-dependency Procursus ldid library loaded by installd for offline bundle repair.
        signing = signer_mod.build(work / 'lib' / signer_mod.LIBRARY)
        sign(work / 'lib' / signer_mod.LIBRARY, 'org.unixnu.ldid', pagesize=pagesize)
        shutil.copytree(Path(signing['cache']) / 'licenses', work / 'libexec/appsync-licenses')

        # Build unixnu-appinst CLI helper.
        run('xcrun', 'clang', *flags, appsync_root / 'appinst.m', '-o', work / 'libexec/unixnu-appinst')
        entitlement_file = work / 'appinst-entitlements.plist'
        entitlement_file.write_bytes(plistlib.dumps({
            'application-identifier': 'org.unixnu.appinst',
            'platform-application': True,
            'com.apple.private.mobileinstall.allowedSPI': ['Install', 'InstallForLaunchServices'],
            'com.apple.security.exception.mach-lookup.global-name': ['com.apple.mobile.installd'],
        }))
        sign(work / 'libexec/unixnu-appinst', 'org.unixnu.appinst', entitlement_file, pagesize=pagesize)

        # Copy complete bundles so Info.plist and resource envelopes stay consistent when union-mounted.
        for source, dest in ((HELPER, 'helper'), (SPRINGBOARD, SPRINGBOARD_COPY)):
            src_dir = os_root / source
            if not src_dir.is_dir():
                raise SystemExit(f'Missing AppSync OS bundle directory: {src_dir}')
            shutil.copytree(src_dir, work / dest, dirs_exist_ok=True)
            (work / dest / 'UniXNUAppSync.runtime').write_text('24A446\n')

        originals = {}
        for source, dest in TARGETS.items():
            original, target = os_root / source, work / dest
            before = entitlements(original)
            identity = details(original)['identifier']
            target.write_bytes(patched[dest])
            target.chmod(0o755)
            sign(target, pagesize=pagesize)
            if entitlements(target) != before or details(target)['identifier'] != identity:
                raise ValueError('OS entitlements or identifier changed: ' + source)
            originals[source] = dict(sha256=original_shas[source], entitlements_preserved=True)

        files = {}
        for relative in ['lib/UniXNUAppSync.dylib', 'lib/' + signer_mod.LIBRARY, 'libexec/unixnu-appinst', *patched]:
            path = work / relative
            files[relative] = dict(details(path), sha256=sha(path))

        system_executables = {}
        for original_dir, directory in ((HELPER, 'helper'), (SPRINGBOARD, SPRINGBOARD_COPY)):
            for path in (work / directory).rglob('*'):
                if not path.is_file() or path.relative_to(work).as_posix() in files:
                    continue
                with path.open('rb') as stream:
                    magic = stream.read(4)
                if magic in MACHO:
                    original = os_root / original_dir / path.relative_to(work / directory)
                    if sha(path) != sha(original):
                        raise ValueError('nested system executable changed: ' + str(path))
                    system_executables['appsync/' + path.relative_to(work).as_posix()] = sha(original)

        report = dict(
            target='ios27',
            build='24A446',
            originals=originals,
            files=files,
            scope='all-user-bundles',
            dynamic_user_trust=True,
            signature_repair=True,
            signer=signing,
            system_executables=system_executables,
            directories={f'appsync/{name}': name for name in ('lib', 'libexec', 'helper', 'coreservices')},
        )
        for directory in ('lib', 'libexec', 'helper', 'coreservices'):
            previous = output / directory
            if previous.exists():
                shutil.rmtree(previous)
            shutil.move(work / directory, previous)
        (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')

    print(f'PASS: fuxi AppSync 24A446 adapter built ({len(files)} signed files, {len(system_executables)} nested system Mach-Os)')


def main():
    default_pagesize = int(os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, required=True, help='Path to the UniXNU checkout')
    parser.add_argument('--os-root', type=Path, required=True, help='Mounted OS image root or cached appsync OS-assets root')
    parser.add_argument('--output', type=Path, required=True, help='Output directory for AppSync addon tree and report.json')
    parser.add_argument('--pagesize', type=int, default=default_pagesize, choices=(4096, 16384),
                        help='Code-signature page size in bytes (default: UNIXNU_PAGE_SIZE or 16384)')
    args = parser.parse_args()
    build(args.unixnu.expanduser().resolve(), args.os_root.expanduser().resolve(),
          args.output.expanduser().resolve(), pagesize=args.pagesize)


if __name__ == '__main__':
    main()
