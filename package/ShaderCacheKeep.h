// SPDX-License-Identifier: BSD-2-Clause-Patent
// iconservicesagent may write only below /var/tmp, which iOS empties at boot, so it compiled the same ~340 GPU shaders on every
// boot. The boot job keeps a copy of its two cache directories on the data volume. Host test: scripts/test-shader-cache-keep.py.
#pragma once
#include <errno.h>
#include <fts.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FUXI_CACHE_MAX_FILES 20000 // entries of older drivers are never read again; start over when they pile up

typedef int (*FuxiCloneTree)(const char *from, const char *to); // 0 = ok; must not follow a symbolic link at `from`

// Regular files in the tree, or -1 when it is not a real directory of `owner`.
static int fuxi_cache_files(const char *path, uid_t owner)
{
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != owner) return -1;
    char *const roots[] = {(char *)path, NULL};
    FTS *tree = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!tree) return -1;
    int files = 0;
    for (FTSENT *e; (e = fts_read(tree));) files += e->fts_info == FTS_F;
    fts_close(tree);
    return files;
}

static int fuxi_cache_remove(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT ? 0 : -1;
    char *const roots[] = {(char *)path, NULL};
    FTS *tree = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!tree) return -1;
    int failed = 0;
    for (FTSENT *e; (e = fts_read(tree));) {
        if (e->fts_info == FTS_D) continue;
        if ((e->fts_info == FTS_DP ? rmdir(e->fts_accpath) : unlink(e->fts_accpath)) != 0) failed = -1;
    }
    fts_close(tree);
    return failed;
}

// 1 = put back, 0 = nothing saved or the directory is already there, -1 = failed.
static int fuxi_cache_restore(const char *saved, const char *live, uid_t owner, FuxiCloneTree clone)
{
    struct stat st;
    if (lstat(live, &st) == 0 || fuxi_cache_files(saved, owner) <= 0) return 0;
    return clone(saved, live) == 0 ? 1 : -1;
}

// 1 = saved, 0 = nothing new, -1 = failed. The previous copy stays until the new one is complete.
static int fuxi_cache_save(const char *live, const char *saved, uid_t owner, FuxiCloneTree clone)
{
    const int now = fuxi_cache_files(live, owner), before = fuxi_cache_files(saved, owner);
    if (now > FUXI_CACHE_MAX_FILES) return fuxi_cache_remove(saved);
    if (now <= 0 || now <= before) return 0;
    char fresh[1024];
    if (snprintf(fresh, sizeof(fresh), "%s.new", saved) >= (int)sizeof(fresh) || fuxi_cache_remove(fresh) != 0) return -1;
    if (clone(live, fresh) != 0 || fuxi_cache_files(fresh, owner) <= 0) {
        (void)fuxi_cache_remove(fresh);
        return -1;
    }
    if (fuxi_cache_remove(saved) != 0) return -1;
    return rename(fresh, saved) == 0 ? 1 : -1;
}
