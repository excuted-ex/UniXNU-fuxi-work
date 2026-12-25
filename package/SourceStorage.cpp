// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// fuxi: minimal source-storage runtime for arm64e iOS 27 (24A446).
//
// Sequence:
//   1. load original IOStorageFamily so IOBlockStorageDevice exists;
//   2. verify original IOBlockStorageDevice layout size matches compiled header;
//   3. authenticate signed root policies against compiled-in owner anchor;
//   4. load original APFS;
//   5. register deferred source-built classes (IOBlockStorageDevice subclass,
//      NativeUfs, NativeRamBlock);
//   6. create and start NativeUfs on IOPlatformExpertDevice, printing full
//      UfsRootDiagnostics on failure.

#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/OSKextLib.h>
#include <libkern/libkern.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <mach/vm_types.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>

extern kmod_info_t g_kernel_kmod_info;

// Deferred metaclass constructors (globalized from .late.o).
extern "C" void source_storage_base_init(void) __asm__("__GLOBAL__sub_I_IOBlockStorageDevice.cpp");
extern "C" void source_storage_ufs_init(void) __asm__("__GLOBAL__sub_I_NativeUfs.cpp");
extern "C" void source_storage_ram_init(void) __asm__("__GLOBAL__sub_I_NativeRamBlock.cpp");

extern "C" IOService *native_ufs_source_create(void);
extern "C" bool native_source_root_policies_load(void);

extern "C" volatile uint32_t native_ufs_root_step;
extern "C" const char *volatile native_ufs_root_failure;
extern "C" int native_ufs_root_diagnostics(char *buffer, size_t capacity, const char *reason) {
	if (!buffer || !capacity) return 0;
	return snprintf(buffer, capacity, "step=%u reason=%s",
	    (unsigned)native_ufs_root_step, reason ? reason : "unknown");
}

// Strong (non-weak) definitions: on arm64e -fixup_chains static kernel links, a
// non-hidden weak definition (N_WEAK_DEF) referenced via an authenticated pointer
// causes ld to emit a DYLD_CHAINED_IMPORT entry, which XnuPrelink rejects.
extern "C" void boot_progress_poll(void) {}

// NativeRamBlock weak-imports ml_static_mfree_prepare (a macOS-27 kernel patch).
// Returning false keeps loader-memory release disabled cleanly on iOS 27 while
// resolving the authenticated pointer as a static rebase with zero chained imports.
extern "C" bool ml_static_mfree_prepare(vm_offset_t vaddr, vm_size_t size)
{
	(void)vaddr;
	(void)size;
	return false;
}

namespace {

const OSMetaClass *storageParent;
IOService *storageDriver;
bool attempted;

bool mark_internal_storage(IOService *device)
{
	if (!device || device->getProperty("Protocol Characteristics")) {
		return false;
	}
	OSDictionary *proto = OSDictionary::withCapacity(2);
	OSString *bus = OSString::withCString("Apple Fabric");
	OSString *loc = OSString::withCString("Internal");
	bool ok = proto && bus && loc &&
	    proto->setObject("Physical Interconnect", bus) &&
	    proto->setObject("Physical Interconnect Location", loc) &&
	    device->setProperty("Protocol Characteristics", proto);
	OSSafeReleaseNULL(loc);
	OSSafeReleaseNULL(bus);
	OSSafeReleaseNULL(proto);
	return ok;
}

bool wait_for_disk_media(IOService *disk, unsigned timeout_ms)
{
	for (unsigned waited = 0; waited < timeout_ms; waited += 10) {
		OSDictionary *matching = IOService::serviceMatching("IOMedia");
		OSIterator *iter = matching ? IOService::getMatchingServices(matching) : nullptr;
		OSSafeReleaseNULL(matching);
		bool found = false;
		if (iter) {
			while (OSObject *obj = iter->getNextObject()) {
				IOService *media = OSDynamicCast(IOService, obj);
				if (!media || media->getProperty("Whole") != kOSBooleanTrue) {
					continue;
				}
				unsigned depth = 0;
				for (IOService *p = media; p && depth++ < 16; p = p->getProvider()) {
					if (p == disk) {
						found = true;
						break;
					}
				}
				if (found) {
					break;
				}
			}
			iter->release();
		}
		if (found) {
			return true;
		}
		IOSleep(10);
	}
	return false;
}

void start_data_disk(IOService *provider)
{
	IORegistryEntry *map = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane);
	const bool seed = map && (map->getProperty("PackedRAMDisk") || map->getProperty("RAMDisk"));
	OSSafeReleaseNULL(map);
	if (!seed) {
		return;
	}
	IOService *disk = OSDynamicCast(IOService, OSMetaClass::allocClassWithName("NativeRamBlock"));
	if (!disk) {
		panic("SourceStorage: cannot allocate the Data disk");
	}
	if (!disk->init()) {
		panic("SourceStorage: Data disk init failed");
	}
	mark_internal_storage(disk);
	const char *step = !disk->attach(provider) ? "attach"
	    : !disk->start(provider) ? "start" : nullptr;
	if (step) {
		panic("SourceStorage: Data disk %s failed", step);
	}
	// Let NativeRamBlock's whole-disk IOMedia register before UFS windows so the
	// persistent Data disk claims disk0 (libMobileGestalt reads TotalDiskCapacity from disk0).
	const bool ready = wait_for_disk_media(disk, 500);
	printf("SourceStorage: Data disk started (media=%d)\n", ready ? 1 : 0);
}

}  // namespace

extern "C" void native_source_storage_mark_internal(void)
{
	OSDictionary *matching = IOService::serviceMatching("IOBlockStorageDevice");
	OSIterator *iter = matching ? IOService::getMatchingServices(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	if (!iter) {
		return;
	}
	unsigned marked = 0, had = 0;
	while (OSObject *obj = iter->getNextObject()) {
		IOService *dev = OSDynamicCast(IOService, obj);
		if (!dev) {
			continue;
		}
		if (dev->getProperty("Protocol Characteristics")) {
			had++;
		} else if (mark_internal_storage(dev)) {
			marked++;
		}
	}
	iter->release();
	if (marked) {
		printf("SourceStorage: marked %u internal block devices (%u already set)\n", marked, had);
	}
}

extern "C" const OSMetaClass *native_source_storage_parent(void)
{
	if (!storageParent) {
		panic("SourceStorage: metaclass initialized before original family");
	}
	return storageParent;
}

extern "C" void native_source_storage_start(void)
{
	unsigned enabled = 0;
	if (!PE_parse_boot_argn("native-source-storage", &enabled, sizeof(enabled)) ||
	    enabled != 1 || attempted) {
		return;
	}
	attempted = true;

	OSReturn status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOStorageFamily");
	if (status != kOSReturnSuccess) {
		panic("SourceStorage: IOStorageFamily load failed %x", status);
	}

	const OSSymbol *name = OSSymbol::withCString("IOBlockStorageDevice");
	storageParent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
	if (name) {
		name->release();
	}
	if (!storageParent || storageParent->getClassSize() != sizeof(IOBlockStorageDevice)) {
		panic("SourceStorage: original base layout %u differs from source %lu",
		    storageParent ? storageParent->getClassSize() : 0,
		    (unsigned long)sizeof(IOBlockStorageDevice));
	}

	if (!native_source_root_policies_load()) {
		panic("SourceStorage: root policy handoff or authentication failed");
	}

	status = OSKextLoadKextWithIdentifier("com.apple.filesystems.apfs");
	if (status != kOSReturnSuccess) {
		panic("SourceStorage: APFS load failed %x", status);
	}

	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		panic("SourceStorage: cannot begin class registration");
	}
	source_storage_base_init();
	source_storage_ufs_init();
	source_storage_ram_init();
	status = OSMetaClass::postModLoad(handle);
	if (status != kOSReturnSuccess) {
		panic("SourceStorage: class registration failed %x", status);
	}

	OSDictionary *matching = IOService::serviceMatching("IOPlatformExpertDevice");
	IOService *provider = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
	if (!provider) {
		panic("SourceStorage: platform root unavailable");
	}

	// Start NativeRamBlock first so the 120 GiB Data volume claims disk0 before UFS windows
	// (NativeRamBlock::start reads only the RAM seed; attachStore runs later after UFS is up).
	start_data_disk(provider);

	storageDriver = native_ufs_source_create();
	if (!storageDriver) {
		panic("SourceStorage: cannot allocate UFS service");
	}
	const char *step = !storageDriver->init() ? "init" : !storageDriver->attach(provider) ? "attach"
	    : !storageDriver->start(provider) ? "start" : nullptr;
	if (step) {
		char detail[2048];
		native_ufs_root_diagnostics(detail, sizeof(detail),
		    native_ufs_root_failure ? native_ufs_root_failure : "no reason recorded");
		panic("SourceStorage: UFS %s failed (root step %u)\n%s", step, native_ufs_root_step, detail);
	}

	printf("SourceStorage: UFS started through public IOStorageFamily interface\n");
	native_source_storage_mark_internal();
}
