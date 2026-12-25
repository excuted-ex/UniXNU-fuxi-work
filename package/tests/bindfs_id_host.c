/*
 * Host ASan/UBSan unit test for deterministic fuxi bindfs f_fsid + ATTR_VOL_UUID
 * derivation (mirrors bsd/miscfs/bindfs/bind_vfsops.c in fuxi-bindfs-vol-uuid.patch).
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned char uuid_t[16];

static uint32_t
bindfs_fnv1a32_update(uint32_t h, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	for (size_t i = 0; i < len; ++i) {
		h ^= p[i];
		h *= 16777619U;
	}
	return h;
}

static uint64_t
bindfs_fnv1a64_update(uint64_t h, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	for (size_t i = 0; i < len; ++i) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static uint32_t
bindfs_stable_minor_seed(const char *mnton, const char *mntfrom)
{
	uint32_t h = 2166136261U;
	const uint8_t sep = 0;
	h = bindfs_fnv1a32_update(h, mnton, strlen(mnton));
	h = bindfs_fnv1a32_update(h, &sep, 1);
	h = bindfs_fnv1a32_update(h, mntfrom, strlen(mntfrom));
	return 0x100000U | (h & 0x0fffffU);
}

static void
bindfs_derive_vol_uuid(const uuid_t lower_uuid, const char *mnton, const char *mntfrom, uint32_t fsid0, uuid_t out)
{
	static const char preboot_domain[] = "fuxi.bindfs.preboot.v1";
	static const char mount_domain[] = "fuxi.bindfs.mount.v1";
	const uint8_t sep = 0;
	const uint8_t fsid_le[4] = {
		(uint8_t)(fsid0 & 0xffU),
		(uint8_t)((fsid0 >> 8) & 0xffU),
		(uint8_t)((fsid0 >> 16) & 0xffU),
		(uint8_t)((fsid0 >> 24) & 0xffU),
	};
	uint64_t lo = 14695981039346656037ULL;
	uint64_t hi = 0x9e3779b97f4a7c15ULL ^ 14695981039346656037ULL;

	if (strcmp(mnton, "/private/preboot") == 0 || strncmp(mnton, "/private/preboot/Cryptexes/", 27) == 0) {
		lo = bindfs_fnv1a64_update(lo, preboot_domain, sizeof(preboot_domain));
		lo = bindfs_fnv1a64_update(lo, "/private/preboot", 16);
		hi = bindfs_fnv1a64_update(hi, "/private/preboot", 16);
		hi = bindfs_fnv1a64_update(hi, preboot_domain, sizeof(preboot_domain));
	} else {
		lo = bindfs_fnv1a64_update(lo, mount_domain, sizeof(mount_domain));
		lo = bindfs_fnv1a64_update(lo, lower_uuid, sizeof(uuid_t));
		lo = bindfs_fnv1a64_update(lo, mnton, strlen(mnton));
		lo = bindfs_fnv1a64_update(lo, &sep, 1);
		lo = bindfs_fnv1a64_update(lo, mntfrom, strlen(mntfrom));
		lo = bindfs_fnv1a64_update(lo, fsid_le, sizeof(fsid_le));

		hi = bindfs_fnv1a64_update(hi, lower_uuid, sizeof(uuid_t));
		hi = bindfs_fnv1a64_update(hi, mntfrom, strlen(mntfrom));
		hi = bindfs_fnv1a64_update(hi, &sep, 1);
		hi = bindfs_fnv1a64_update(hi, mnton, strlen(mnton));
		hi = bindfs_fnv1a64_update(hi, fsid_le, sizeof(fsid_le));
		hi = bindfs_fnv1a64_update(hi, mount_domain, sizeof(mount_domain));
	}

	lo ^= lo >> 30; lo *= 0xbf58476d1ce4e5b9ULL;
	lo ^= lo >> 27; lo *= 0x94d049bb133111ebULL;
	lo ^= lo >> 31;
	hi ^= hi >> 30; hi *= 0xbf58476d1ce4e5b9ULL;
	hi ^= hi >> 27; hi *= 0x94d049bb133111ebULL;
	hi ^= hi >> 31;

	for (int i = 0; i < 8; ++i) {
		out[i] = (uint8_t)(lo >> (56 - i * 8));
		out[8 + i] = (uint8_t)(hi >> (56 - i * 8));
	}
	out[6] = (uint8_t)((out[6] & 0x0fU) | 0x50U);
	out[8] = (uint8_t)((out[8] & 0x3fU) | 0x80U);
}

struct MountSpec {
	const char *mnton;
	const char *mntfrom;
	int is_os_lower;
	int is_preboot_group;
};

int
main(void)
{
	const uuid_t data_uuid = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x47, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01};
	const uuid_t os_uuid   = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x41, 0x12, 0x83, 0x45, 0x67, 0x89, 0x0a, 0xbc, 0xde, 0xf0};
	const uuid_t alt_data  = {0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x43, 0x22, 0x91, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

	static const struct MountSpec mounts[] = {
		{"/Applications", "/private/var/staged_system_apps", 1, 0},
		{"/System/Library", "/private/var/ngpu/camera", 0, 0},
		{"/System/Library/MediaCapture", "/private/var/ngpu/camera/MediaCapture", 0, 0},
		{"/System/Library/PrivateFrameworks/CMCapture.framework/V57", "/private/var/ngpu/camera-v57", 0, 0},
		{"/System/Library/Extensions", "/private/var/ngpu/addons", 0, 0},
		{"/System/Library/LaunchDaemons", "/private/var/ngpu/daemons", 0, 0},
		{"/System/Library/xpc", "/private/var/ngpu/wifi-xpc", 0, 0},
		{"/usr/libexec", "/private/var/ngpu/wifi-bin", 0, 0},
		{"/System/Library/Audio/Plug-Ins/HAL", "/private/var/ngpu/audio", 0, 0},
		{"/usr/lib", "/private/var/ngpu/bluetooth-lib", 0, 0},
		{"/usr/sbin", "/private/var/ngpu/bluetooth-bin", 0, 0},
		{"/usr/lib", "/private/var/ngpu/appsync/lib", 0, 0},
		{"/usr/libexec", "/private/var/ngpu/appsync/libexec", 0, 0},
		{"/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc",
		 "/private/var/ngpu/appsync/helper", 0, 0},
		{"/System/Library/CoreServices", "/private/var/ngpu/appsync/coreservices", 0, 0},
		{"/private/preboot", "/private/var/ngpu/preboot", 0, 1},
		{"/private/preboot/Cryptexes/OS/System", "/System", 1, 1},
		{"/private/preboot/Cryptexes/OS/usr", "/usr", 1, 1},
	};
	const size_t n = sizeof(mounts) / sizeof(mounts[0]);
	uint32_t fsids[32];
	uuid_t uuids[32];
	int checks = 0;

	for (size_t i = 0; i < n; ++i) {
		uint32_t minor = bindfs_stable_minor_seed(mounts[i].mnton, mounts[i].mntfrom);
		assert(minor >= 0x100000U && minor <= 0x1fffffU);
		fsids[i] = (0x33U << 24) | minor;
		/* Every mount has a unique raw fsid (coreservicesd FileIDTree requires unique real fsids). */
		for (size_t j = 0; j < i; ++j) {
			assert(fsids[i] != fsids[j]);
		}
		bindfs_derive_vol_uuid(mounts[i].is_os_lower ? os_uuid : data_uuid,
		    mounts[i].mnton, mounts[i].mntfrom, fsids[i], uuids[i]);
		/* Valid RFC 4122 version 5 + variant 1 bits. */
		assert((uuids[i][6] & 0xf0U) == 0x50U);
		assert((uuids[i][8] & 0xc0U) == 0x80U);
		/* Never collides with underlying APFS Data or OS volume UUIDs. */
		assert(memcmp(uuids[i], data_uuid, sizeof(uuid_t)) != 0);
		assert(memcmp(uuids[i], os_uuid, sizeof(uuid_t)) != 0);
		/* Deterministic across repeated invocations. */
		uuid_t again;
		bindfs_derive_vol_uuid(mounts[i].is_os_lower ? os_uuid : data_uuid,
		    mounts[i].mnton, mounts[i].mntfrom, fsids[i], again);
		assert(memcmp(uuids[i], again, sizeof(uuid_t)) == 0);
		checks += 5;
	}

	/* Cross-mount UUID uniqueness: Preboot + Cryptexes share one UUID; every other mount is unique. */
	for (size_t i = 0; i < n; ++i) {
		for (size_t j = 0; j < i; ++j) {
			if (mounts[i].is_preboot_group && mounts[j].is_preboot_group) {
				assert(memcmp(uuids[i], uuids[j], sizeof(uuid_t)) == 0);
			} else {
				assert(memcmp(uuids[i], uuids[j], sizeof(uuid_t)) != 0);
			}
			checks++;
		}
	}

	/* Changing underlying APFS Data UUID changes non-preboot mount UUIDs (clean wipe detection). */
	uuid_t cs_alt;
	bindfs_derive_vol_uuid(alt_data, "/System/Library/CoreServices",
	    "/private/var/ngpu/appsync/coreservices", fsids[14], cs_alt);
	assert(memcmp(cs_alt, uuids[14], sizeof(uuid_t)) != 0);
	checks++;

	/* Preboot UUID is identical regardless of which lower volume UUID is passed (Data vs OS). */
	uuid_t pb_from_alt;
	bindfs_derive_vol_uuid(alt_data, "/private/preboot/Cryptexes/OS/System", "/System", fsids[16], pb_from_alt);
	assert(memcmp(pb_from_alt, uuids[15], sizeof(uuid_t)) == 0);
	checks++;

	printf("PASS: bindfs_id_host (%d checks across %zu mounts)\n", checks, n);
	return 0;
}
