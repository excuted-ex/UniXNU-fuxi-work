#!/usr/bin/env python3
"""Host test of package/ShaderCacheKeep.h: restore, save, symbolic links, foreign owner, failed copy."""
import os, pathlib, shutil, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
TEST = r'''
#undef NDEBUG
#include "ShaderCacheKeep.h"
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/wait.h>
static int broken;
static int copy(const char *a, const char *b) {
    if (broken) return -1;
    pid_t p = fork();
    if (!p) { execlp("cp", "cp", "-R", a, b, (char *)0); _exit(127); }
    int s = 0; waitpid(p, &s, 0); return s;
}
static void put(const char *p) { int f = open(p, O_CREAT | O_WRONLY, 0644); assert(f >= 0); close(f); }
int main(void) {
    const uid_t me = getuid();
    assert(fuxi_cache_restore("saved", "live", me, copy) == 0);           /* nothing saved yet */
    assert(fuxi_cache_save("live", "saved", me, copy) == 0);              /* no live directory */
    mkdir("live", 0755); assert(fuxi_cache_save("live", "saved", me, copy) == 0); /* empty */
    mkdir("live/01", 0755); put("live/01/a"); put("live/01/b");
    assert(fuxi_cache_save("live", "saved", me + 1, copy) == 0);          /* someone else's directory */
    assert(fuxi_cache_save("live", "saved", me, copy) == 1 && fuxi_cache_files("saved", me) == 2);
    assert(fuxi_cache_save("live", "saved", me, copy) == 0);              /* no new files */
    assert(fuxi_cache_restore("saved", "live", me, copy) == 0);           /* already there */
    assert(fuxi_cache_remove("live") == 0 && fuxi_cache_files("live", me) == -1);
    assert(fuxi_cache_restore("saved", "live", me, copy) == 1 && fuxi_cache_files("live", me) == 2);
    put("live/c"); broken = 1;
    assert(fuxi_cache_save("live", "saved", me, copy) == -1 && fuxi_cache_files("saved", me) == 2); /* old copy kept */
    broken = 0; mkdir("saved.new", 0755); put("saved.new/junk");
    assert(fuxi_cache_save("live", "saved", me, copy) == 1 && fuxi_cache_files("saved", me) == 3);
    assert(access("saved.new", F_OK) != 0 && access("saved/junk", F_OK) != 0);
    mkdir("other", 0755); put("other/keep"); assert(symlink("other", "link") == 0);
    assert(fuxi_cache_files("link", me) == -1 && fuxi_cache_save("link", "saved2", me, copy) == 0);
    assert(fuxi_cache_remove("link") == 0 && access("other/keep", F_OK) == 0); /* the link goes, not its target */
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src = pathlib.Path(d, 't.c'); src.write_text(TEST)
    subprocess.run([os.environ.get('CC') or shutil.which('clang') or 'cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
                    '-fsanitize=address,undefined', '-I', ROOT / 'package', src, '-o', pathlib.Path(d, 't')], check=True)
    work = pathlib.Path(d, 'w'); work.mkdir()
    sys.exit(subprocess.run([pathlib.Path(d, 't')], cwd=work).returncode)
