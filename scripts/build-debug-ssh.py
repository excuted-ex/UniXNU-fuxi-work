#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build Dropbear SSH server + fuxi-sh diagnostic shell for Xiaomi 13 (fuxi) iOS 27.

Stages:
  <output>/bin/fuxi-sh
  <output>/bin/dropbear
  <output>/daemons/org.unixnu.fuxi.dropbear.plist
  <output>/daemons/org.unixnu.fuxi.bootlog.plist
  <output>/daemons/org.unixnu.fuxi.shadercache.plist
  <output>/etc/dropbear/authorized_keys   (only when UNIXNU_SSH_PUBKEY env var is set)

Supports --target ios27 (default, arm64e-apple-ios27.0 + iphoneos SDK + 16 KiB codesign)
and --target macos (host build verification).
"""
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
import tarfile
import tempfile
import time
import urllib.request

DEVICE = Path(__file__).resolve().parents[1]

DROPBEAR_VERSION = '2025.88'
DROPBEAR_URL = f'https://matt.ucc.asn.au/dropbear/releases/dropbear-{DROPBEAR_VERSION}.tar.bz2'
DROPBEAR_SHA256 = '783f50ea27b17c16da89578fafdb6decfa44bb8f6590e5698a4e4d3672dc53d4'
DROPBEAR_ARCHIVE = f'dropbear-{DROPBEAR_VERSION}.tar.bz2'

LOCALOPTIONS_H = """\
#ifndef FUXI_DROPBEAR_LOCALOPTIONS_H
#define FUXI_DROPBEAR_LOCALOPTIONS_H

#define NON_INETD_MODE 1
#define INETD_MODE 0
#define DROPBEAR_REEXEC 0
#define DROPBEAR_SMALL_CODE 1

#define DROPBEAR_X11FWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 1
#define DROPBEAR_SVR_REMOTETCPFWD 1
#define DROPBEAR_SVR_LOCALSTREAMFWD 1
#define DROPBEAR_SFTPSERVER 0
#define DO_MOTD 0

#define DROPBEAR_CLI_LOCALTCPFWD 0
#define DROPBEAR_CLI_REMOTETCPFWD 0
#define DROPBEAR_CLI_AGENTFWD 0
#define DROPBEAR_CLI_PROXYCMD 0
#define DROPBEAR_CLI_NETCAT 0
#define DROPBEAR_CLI_PASSWORD_AUTH 0
#define DROPBEAR_CLI_PUBKEY_AUTH 0

#define DROPBEAR_AES128 1
#define DROPBEAR_AES256 1
#define DROPBEAR_ENABLE_CTR_MODE 1
#define DROPBEAR_ENABLE_GCM_MODE 1
#define DROPBEAR_CHACHA20POLY1305 1
#define DROPBEAR_SHA2_256_HMAC 1
#define DROPBEAR_RSA 1
#define DROPBEAR_ECDSA 1
#define DROPBEAR_ED25519 1
#define DROPBEAR_SK_KEYS 0
#define DROPBEAR_CURVE25519 1
#define DROPBEAR_ECDH 1
#define DROPBEAR_DH_GROUP14_SHA256 1
#define DROPBEAR_SNTRUP761 0
#define DROPBEAR_MLKEM768 0

#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_PUBKEY_OPTIONS 1

#define DROPBEAR_DELAY_HOSTKEY 1
#define DROPBEAR_PIDFILE "/private/var/run/dropbear.pid"
#define ED25519_PRIV_FILENAME "/private/var/db/dropbear/dropbear_ed25519_host_key"
#define ECDSA_PRIV_FILENAME "/private/var/db/dropbear/dropbear_ecdsa_host_key"
#define RSA_PRIV_FILENAME "/private/var/db/dropbear/dropbear_rsa_host_key"

#define DEFAULT_PATH "/usr/libexec:/usr/bin:/bin:/usr/sbin:/sbin"
#define DEFAULT_ROOT_PATH "/usr/libexec:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

#endif
"""


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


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


def ensure_dropbear_tarball(cache_dir: Path) -> Path:
    cache_dir.mkdir(parents=True, exist_ok=True)
    tarball = cache_dir / DROPBEAR_ARCHIVE
    if tarball.is_file() and sha256_file(tarball) == DROPBEAR_SHA256:
        return tarball
    print(f'  dropbear: downloading {DROPBEAR_URL}')
    req = urllib.request.Request(DROPBEAR_URL, headers={'User-Agent': 'UniXNU-fuxi/1.0'})
    with tempfile.NamedTemporaryFile(dir=cache_dir, prefix=DROPBEAR_ARCHIVE + '.', delete=False) as tmp:
        tmp_path = Path(tmp.name)
        tmp.write(fetch(req))
    try:
        digest = sha256_file(tmp_path)
        if digest != DROPBEAR_SHA256:
            raise SystemExit(f'dropbear SHA-256 mismatch: expected {DROPBEAR_SHA256}, got {digest}')
        os.replace(tmp_path, tarball)
    finally:
        tmp_path.unlink(missing_ok=True)
    return tarball


def replace_once(path: Path, old: str, new: str) -> None:
    text = path.read_text()
    count = text.count(old)
    if count != 1:
        raise SystemExit(f'patch anchor failed in {path} (expected 1 match, got {count}):\n{old[:160]}')
    path.write_text(text.replace(old, new, 1))


def patch_dropbear_source(src_root: Path) -> None:
    s = src_root / 'src'

    # 1. Stock iOS 27 has no /etc/shells and root's pw_shell is /bin/sh (absent).
    replace_once(
        s / 'svr-auth.c',
        '\tsetusershell();\n'
        '\twhile ((listshell = getusershell()) != NULL) {\n'
        '\t\tTRACE(("test shell is \'%s\'", listshell))\n'
        '\t\tif (strcmp(listshell, usershell) == 0) {\n'
        '\t\t\t/* have a match */\n'
        '\t\t\tgoto goodshell;\n'
        '\t\t}\n'
        '\t}\n'
        '\t/* no matching shell */\n'
        '\tendusershell();\n',
        '#ifdef FUXI_IOS_SHELL_FALLBACK\n'
        '\tif (strcmp(usershell, "/bin/sh") == 0 || strcmp(usershell, "/usr/libexec/fuxi-sh") == 0) {\n'
        '\t\tTRACE(("fuxi: allowing iOS root/dev shell %s", usershell))\n'
        '\t\treturn DROPBEAR_SUCCESS;\n'
        '\t}\n'
        '#endif\n'
        '\tsetusershell();\n'
        '\twhile ((listshell = getusershell()) != NULL) {\n'
        '\t\tTRACE(("test shell is \'%s\'", listshell))\n'
        '\t\tif (strcmp(listshell, usershell) == 0) {\n'
        '\t\t\t/* have a match */\n'
        '\t\t\tgoto goodshell;\n'
        '\t\t}\n'
        '\t}\n'
        '\t/* no matching shell */\n'
        '\tendusershell();\n',
    )

    # 2. Fall back to /usr/libexec/fuxi-sh when /bin/sh does not exist.
    replace_once(
        s / 'common-session.c',
        'const char* get_user_shell() {\n'
        '\t/* an empty shell should be interpreted as "/bin/sh" */\n'
        '\tif (ses.authstate.pw_shell[0] == \'\\0\') {\n'
        '\t\treturn "/bin/sh";\n'
        '\t} else {\n'
        '\t\treturn ses.authstate.pw_shell;\n'
        '\t}\n'
        '}',
        'const char* get_user_shell() {\n'
        '#ifdef FUXI_IOS_SHELL_FALLBACK\n'
        '\tif (ses.authstate.pw_shell[0] == \'\\0\' ||\n'
        '\t    (strcmp(ses.authstate.pw_shell, "/bin/sh") == 0 && access("/bin/sh", X_OK) != 0)) {\n'
        '\t\tif (access("/usr/libexec/fuxi-sh", X_OK) == 0) {\n'
        '\t\t\treturn "/usr/libexec/fuxi-sh";\n'
        '\t\t}\n'
        '\t}\n'
        '#endif\n'
        '\t/* an empty shell should be interpreted as "/bin/sh" */\n'
        '\tif (ses.authstate.pw_shell[0] == \'\\0\') {\n'
        '\t\treturn "/bin/sh";\n'
        '\t} else {\n'
        '\t\treturn ses.authstate.pw_shell;\n'
        '\t}\n'
        '}',
    )

    # 3. Ensure parent directory exists when -R generates host key on first connection.
    replace_once(
        s / 'gensignkey.c',
        'static int buf_writefile(buffer * buf, const char * filename, int skip_exist) {\n'
        '\tint ret = DROPBEAR_FAILURE;\n'
        '\tint fd = -1;\n',
        'static void fuxi_ensure_parent_dir(const char *filename) {\n'
        '\tchar tmp[1024];\n'
        '\tchar *p;\n'
        '\tif (strlen(filename) >= sizeof(tmp)) return;\n'
        '\tstrcpy(tmp, filename);\n'
        '\tp = strrchr(tmp, \'/\');\n'
        '\tif (!p || p == tmp) return;\n'
        '\t*p = \'\\0\';\n'
        '\tfor (p = tmp + 1; *p; p++) {\n'
        '\t\tif (*p == \'/\') {\n'
        '\t\t\t*p = \'\\0\';\n'
        '\t\t\tmkdir(tmp, 0755);\n'
        '\t\t\t*p = \'/\';\n'
        '\t\t}\n'
        '\t}\n'
        '\tmkdir(tmp, 0700);\n'
        '}\n'
        '\n'
        'static int buf_writefile(buffer * buf, const char * filename, int skip_exist) {\n'
        '\tint ret = DROPBEAR_FAILURE;\n'
        '\tint fd = -1;\n'
        '\tfuxi_ensure_parent_dir(filename);\n',
    )

    # 4. Also accept /private/var/ngpu/etc/dropbear/authorized_keys for root.
    replace_once(
        s / 'svr-authpubkey.c',
        '\tif (authfile == NULL) {\n'
        '\t\tgoto out;\n'
        '\t}',
        '#ifdef FUXI_IOS_SHELL_FALLBACK\n'
        '\tif (authfile == NULL && ses.authstate.pw_uid == 0) {\n'
        '\t\tconst char *fallback_keys = "/private/var/ngpu/etc/dropbear/authorized_keys";\n'
        '\t\tif (checkfileperm((char *)fallback_keys) == DROPBEAR_SUCCESS) {\n'
        '\t\t\tm_free(filename);\n'
        '\t\t\tfilename = m_strdup(fallback_keys);\n'
        '\t\t\tauthfile = fopen(filename, "r");\n'
        '\t\t}\n'
        '\t}\n'
        '#endif\n'
        '\tif (authfile == NULL) {\n'
        '\t\tgoto out;\n'
        '\t}',
    )

    # 5. For stock iOS 27 where root has a locked/empty pw_passwd, allow classic dev password "alpine"
    #    on debug builds while preserving normal crypt() verification if a real hash is configured.
    replace_once(
        s / 'svr-authpasswd.c',
        '\tpassword = buf_getstring(ses.payload, &passwordlen);\n'
        '\tif (valid_user && passwordlen <= DROPBEAR_MAX_PASSWORD_LEN) {\n'
        '\t\t/* the first bytes of passwdcrypt are the salt */\n'
        '\t\tpasswdcrypt = ses.authstate.pw_passwd;\n'
        '\t\ttestcrypt = crypt(password, passwdcrypt);\n'
        '\t}\n'
        '\tm_burn(password, passwordlen);\n'
        '\tm_free(password);',
        '\tint fuxi_dev_match = 0;\n'
        '\tpassword = buf_getstring(ses.payload, &passwordlen);\n'
        '\tif (valid_user && passwordlen <= DROPBEAR_MAX_PASSWORD_LEN) {\n'
        '\t\tpasswdcrypt = ses.authstate.pw_passwd;\n'
        '#ifdef FUXI_DEV_ROOT_PW\n'
        '\t\tif (ses.authstate.pw_uid == 0 && passwdcrypt != NULL &&\n'
        '\t\t    (passwdcrypt[0] == \'\\0\' || strcmp(passwdcrypt, "*") == 0 ||\n'
        '\t\t     strcmp(passwdcrypt, "!") == 0 || strcmp(passwdcrypt, "!!") == 0)) {\n'
        '\t\t\tfuxi_dev_match = (constant_time_strcmp(password, "alpine") == 0);\n'
        '\t\t} else\n'
        '#endif\n'
        '\t\t{\n'
        '\t\t\t/* the first bytes of passwdcrypt are the salt */\n'
        '\t\t\ttestcrypt = crypt(password, passwdcrypt);\n'
        '\t\t}\n'
        '\t}\n'
        '\tm_burn(password, passwordlen);\n'
        '\tm_free(password);',
    )
    replace_once(
        s / 'svr-authpasswd.c',
        '\tif (testcrypt == NULL) {',
        '\tif (!fuxi_dev_match && testcrypt == NULL) {',
    )
    replace_once(
        s / 'svr-authpasswd.c',
        '\tif (passwdcrypt[0] == \'\\0\') {',
        '\tif (!fuxi_dev_match && passwdcrypt[0] == \'\\0\') {',
    )
    replace_once(
        s / 'svr-authpasswd.c',
        '\tif (constant_time_strcmp(testcrypt, passwdcrypt) == 0) {',
        '\tif (fuxi_dev_match || constant_time_strcmp(testcrypt, passwdcrypt) == 0) {',
    )


def sign_binary(binary: Path, identifier: str, entitlements: dict, pagesize: int, work: Path) -> str:
    ent_path = work / f'{identifier}.entitlements.plist'
    ent_path.write_bytes(plistlib.dumps(entitlements))
    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
        '--digest-algorithm', 'sha256', '--identifier', identifier,
        '--entitlements', str(ent_path), str(binary),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    m = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not m:
        raise SystemExit(f'no CDHash for signed binary {binary}')
    return m[1]


def build_fuxi_sh(out_bin: Path, target: str, sdk: str, device_dir: Path) -> None:
    src = device_dir / 'package/fuxi-sh.m'
    triple = 'arm64e-apple-ios27.0' if target == 'ios27' else 'arm64-apple-darwin'
    cmd = [
        'xcrun', 'clang',
        '-isysroot', sdk,
        '-O2', '-g0', '-fobjc-arc',
        '-Wall', '-Wextra',
        '-Wno-deprecated-declarations',
        '-framework', 'Foundation',
        '-framework', 'CoreFoundation',
        str(src),
        '-o', str(out_bin),
    ]
    if target == 'ios27':
        cmd[2:2] = ['-target', triple, '-D__IOS_PROHIBITED=']
    subprocess.run(cmd, check=True)
    out_bin.chmod(0o755)


def build_dropbear(out_bin: Path, target: str, sdk: str, tarball: Path, work: Path, jobs: int) -> None:
    src_dir = work / f'dropbear-{DROPBEAR_VERSION}'
    build_dir = work / f'build-{target}'
    build_dir.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tarball, 'r:bz2') as tf:
        tf.extractall(work)
    patch_dropbear_source(src_dir)
    (build_dir / 'localoptions.h').write_text(LOCALOPTIONS_H)

    clang = subprocess.check_output(['xcrun', '--find', 'clang'], text=True).strip()
    ar = subprocess.check_output(['xcrun', '--find', 'ar'], text=True).strip()
    ranlib = subprocess.check_output(['xcrun', '--find', 'ranlib'], text=True).strip()

    # Pass -target / -isysroot in CPPFLAGS as well as CFLAGS/LDFLAGS so autoconf's
    # preprocessor checks (AC_CHECK_TYPE, socklen_t, etc.) find the Apple SDK headers.
    cppflags = [f'-isysroot', sdk]
    extra_cflags = ['-O2', '-g0', '-Wno-deprecated-declarations']
    ldflags = []
    configure_cmd = [
        str(src_dir / 'configure'),
        '--enable-bundled-libtom',
        '--disable-harden',
        '--disable-pam',
        '--disable-shadow',
        '--disable-syslog',
        '--disable-lastlog',
        '--disable-utmp',
        '--disable-utmpx',
        '--disable-wtmp',
        '--disable-wtmpx',
        '--disable-loginfunc',
        '--disable-pututline',
        '--disable-pututxline',
    ]
    if target == 'ios27':
        triple = 'arm64e-apple-ios27.0'
        cppflags = ['-target', triple, '-isysroot', sdk, '-D__IOS_PROHIBITED=']
        extra_cflags += [
            '-target', triple, '-isysroot', sdk,
            '-D__IOS_PROHIBITED=',
            '-DFUXI_IOS_SHELL_FALLBACK=1',
            '-DFUXI_DEV_ROOT_PW=1',
        ]
        ldflags += ['-target', triple, '-isysroot', sdk]
        configure_cmd.insert(1, '--host=aarch64-apple-darwin')
    else:
        extra_cflags += ['-isysroot', sdk]
        ldflags += ['-isysroot', sdk]

    env = dict(
        os.environ,
        CC=clang,
        CPP=f'{clang} -E',
        AR=ar,
        RANLIB=ranlib,
        CPPFLAGS=' '.join(cppflags),
        CFLAGS=' '.join(extra_cflags),
        LDFLAGS=' '.join(ldflags),
    )
    subprocess.run(configure_cmd, cwd=build_dir, env=env, check=True)
    subprocess.run(
        ['make', f'-j{jobs}', 'PROGRAMS=dropbear', 'STATIC=0'],
        cwd=build_dir, env=env, check=True,
    )
    shutil.copy2(build_dir / 'dropbear', out_bin)
    out_bin.chmod(0o755)


def main() -> None:
    default_pagesize = int(os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('target', nargs='?', default='ios27', choices=('ios27', 'macos'))
    parser.add_argument('--device-dir', type=Path, default=DEVICE)
    parser.add_argument('--cache-dir', type=Path, default=DEVICE / '.cache/dropbear')
    parser.add_argument('--pagesize', type=int, default=default_pagesize, choices=(4096, 16384))
    parser.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    args = parser.parse_args()

    out = args.output.resolve()
    bin_dir = out / 'bin'
    daemons_dir = out / 'daemons'
    bin_dir.mkdir(parents=True, exist_ok=True)
    daemons_dir.mkdir(parents=True, exist_ok=True)

    sdk_name = 'iphoneos' if args.target == 'ios27' else 'macosx'
    sdk = subprocess.check_output(['xcrun', '--sdk', sdk_name, '--show-sdk-path'], text=True).strip()
    tarball = ensure_dropbear_tarball(args.cache_dir.resolve())

    fuxi_sh_bin = bin_dir / 'fuxi-sh'
    dropbear_bin = bin_dir / 'dropbear'

    with tempfile.TemporaryDirectory(prefix='fuxi-dropbear-') as td:
        work = Path(td)
        build_fuxi_sh(fuxi_sh_bin, args.target, sdk, args.device_dir.resolve())
        build_dropbear(dropbear_bin, args.target, sdk, tarball, work, args.jobs)

        cdhashes = {}
        if args.target == 'ios27':
            cdhashes['fuxi-sh'] = sign_binary(
                fuxi_sh_bin,
                'org.unixnu.fuxi.sh',
                {
                    'com.apple.private.security.no-container': True,
                    'com.apple.private.security.no-sandbox': True,
                    'platform-application': True,
                    'com.apple.private.logging.diagnostic': True,
                    'com.apple.diagnosticd.diagnostic': True,
                    'com.apple.private.logging.stream': True,
                    'com.apple.frontboard.launchapplications': True,
                    'com.apple.springboard.launchapplications': True,
                    'com.apple.backboardd.launchapplications': True,
                    'com.apple.private.coreservices.canopenactivity': True,
                    'com.apple.QuartzCore.global-capture': True,
                    'com.apple.QuartzCore.displayable-context': True,
                    'com.apple.hid.system.user-access-service': True,
                    'com.apple.private.hid.client.event-dispatch': True,
                    'com.apple.private.hid.client.event-dispatch.internal': True,
                    'com.apple.private.hid.manager.client': True,
                    'com.apple.backboardd.hid.inject': True,
                    'com.apple.security.iokit-user-client-class': ['IOSurfaceRootUserClient'],
                    'com.apple.private.allow-iosurface': True,
                },
                args.pagesize,
                work,
            )
            cdhashes['dropbear'] = sign_binary(
                dropbear_bin,
                'org.unixnu.fuxi.dropbear',
                {
                    'com.apple.private.security.no-container': True,
                    'platform-application': True,
                },
                args.pagesize,
                work,
            )

    pubkey = os.environ.get('UNIXNU_SSH_PUBKEY', '').strip()
    if pubkey:
        etc_dir = out / 'etc/dropbear'
        etc_dir.mkdir(parents=True, exist_ok=True)
        ak = etc_dir / 'authorized_keys'
        ak.write_text(pubkey + '\n')
        ak.chmod(0o600)

    job = {
        'Label': 'org.unixnu.fuxi.dropbear',
        'ProgramArguments': [
            '/usr/libexec/dropbear',
            '-F', '-R',
            '-p', '22',
            '-P', '/private/var/run/dropbear.pid',
        ],
        'RunAtLoad': True,
        'KeepAlive': True,
        'ThrottleInterval': 5,
        'UserName': 'root',
        'ProcessType': 'Interactive',
        'StandardOutPath': '/private/var/tmp/dropbear.log',
        'StandardErrorPath': '/private/var/tmp/dropbear.log',
    }
    (daemons_dir / 'org.unixnu.fuxi.dropbear.plist').write_bytes(plistlib.dumps(job))
    # Does nothing unless a request file was left on the data volume (fuxi-sh.m, cmdBootlog).
    bootlog = {
        'Label': 'org.unixnu.fuxi.bootlog',
        'ProgramArguments': ['/usr/libexec/fuxi-sh', '-c', 'bootlog'],
        'RunAtLoad': True,
        'UserName': 'root',
        'ProcessType': 'Interactive',
    }
    (daemons_dir / 'org.unixnu.fuxi.bootlog.plist').write_bytes(plistlib.dumps(bootlog))
    # Puts iconservicesagent's shader cache back at boot and saves what it added after the boot load has passed (ShaderCacheKeep.h).
    keep = {
        'Label': 'org.unixnu.fuxi.shadercache',
        'ProgramArguments': ['/usr/libexec/fuxi-sh', '-c', 'shadercache restore; sleep 150; shadercache save'],
        'RunAtLoad': True,
        'UserName': 'root',
        'ProcessType': 'Interactive',
        'StandardOutPath': '/private/var/tmp/fuxi-shadercache.log',
        'StandardErrorPath': '/private/var/tmp/fuxi-shadercache.log',
    }
    (daemons_dir / 'org.unixnu.fuxi.shadercache.plist').write_bytes(plistlib.dumps(keep))

    report = {
        'built': True,
        'target': args.target,
        'dropbear_version': DROPBEAR_VERSION,
        'dropbear_sha256': DROPBEAR_SHA256,
        'cdhashes': cdhashes,
        'files': {
            'bin/fuxi-sh': sha256_file(fuxi_sh_bin),
            'bin/dropbear': sha256_file(dropbear_bin),
        },
        'pubkey_staged': bool(pubkey),
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(
        f'staged debug SSH ({args.target}): dropbear {DROPBEAR_VERSION} '
        f'({dropbear_bin.stat().st_size} B), fuxi-sh ({fuxi_sh_bin.stat().st_size} B)'
    )


if __name__ == '__main__':
    main()
