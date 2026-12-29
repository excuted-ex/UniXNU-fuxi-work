// SPDX-License-Identifier: BSD-2-Clause-Patent
// Camera capabilities of the mounted CMCapture overlay for the processes that show the camera interface.
//
// CAMCaptureCapabilities (CameraUI) reads the AVGestalt table inside AVFCapture. Its 198 keys, offsets and values are
// those of the CMCapture table, with the prefix AVGQ in place of CMGQ, but only CMCapture applies
// BringupDefaultOverrides.plist. This library writes the entries of that plist into the four dictionaries (Boolean,
// integer, float, string) every AVGestaltGet* function reads, before the application asks for the first value.
//
// The calls from CameraUI to AVFCapture are direct branches in the shared cache, so __interpose does not reach them.
// The dictionaries have no accessor either: the subscript method of NSMutableDictionary reports its receiver while
// one AVGestalt function is called with a marker key.
//
// The kernel loads it into the processes of fuxi-camera-caps-inject.patch (boot argument camera-caps=1).
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <os/log.h>

#ifndef FUXI_CAMERA_OVERRIDES
#define FUXI_CAMERA_OVERRIDES "/System/Library/PrivateFrameworks/CMCapture.framework/V57/BringupDefaultOverrides.plist"
#endif

typedef id (*Subscript)(id, SEL, id);
static Subscript originalSubscript;
static NSString *marker;
static NSMutableDictionary *receiver;

static id markedSubscript(id self, SEL command, id key)
{
	if (key == marker) {
		receiver = self;
	}
	return originalSubscript(self, command, key);
}

__attribute__((constructor)) static void applyOverrides(void)
{
	@autoreleasepool {
		NSError *error = nil;
		NSDictionary *plist = [NSDictionary dictionaryWithContentsOfURL:
		    [NSURL fileURLWithPath:@FUXI_CAMERA_OVERRIDES] error:&error];
		NSDictionary *overrides = plist[@"AVFCaptureBringupDefaultOverrides"];
		NSArray *kept = plist[@"CameraInterfaceKeepsDefault"];
		if (![overrides isKindOfClass:NSDictionary.class]) {
			os_log(OS_LOG_DEFAULT, "fuxi-camera-caps: no camera overlay (%{public}@)", error.localizedFailureReason);
			return;
		}
		void *capture = dlopen("/System/Library/PrivateFrameworks/AVFCapture.framework/AVFCapture", RTLD_LAZY);
		bool (*getBool)(NSString *) = capture ? dlsym(capture, "AVGestaltGetBoolAnswer") : NULL;
		long (*getInteger)(NSString *) = capture ? dlsym(capture, "AVGestaltGetIntegerAnswer") : NULL;
		float (*getFloat)(NSString *) = capture ? dlsym(capture, "AVGestaltGetFloatAnswer") : NULL;
		if (!getBool || !getInteger || !getFloat) {
			return;
		}

		marker = [NSMutableString stringWithString:@"fuxi-camera-caps"];
		getBool(marker);  // fills the dictionaries
		Method subscript = class_getInstanceMethod([NSMutableDictionary dictionary].class,
		    @selector(objectForKeyedSubscript:));
		originalSubscript = (Subscript)method_getImplementation(subscript);
		method_setImplementation(subscript, (IMP)markedSubscript);
		getBool(marker);
		NSMutableDictionary *booleans = receiver;
		receiver = nil;
		getInteger(marker);
		NSMutableDictionary *integers = receiver;
		receiver = nil;
		getFloat(marker);
		NSMutableDictionary *floats = receiver;
		receiver = nil;
		method_setImplementation(subscript, (IMP)originalSubscript);
		if (!booleans[@"AVGQCaptureAppsMayUseHEVC"] || !integers || !floats) {
			os_log_error(OS_LOG_DEFAULT, "fuxi-camera-caps: AVGestalt dictionaries not found");
			return;
		}

		__block unsigned applied = 0;
		[overrides enumerateKeysAndObjectsUsingBlock:^(NSString *name, NSNumber *value, __unused BOOL *stop) {
			if (name.length <= 4 || ![value isKindOfClass:NSNumber.class] || [kept containsObject:name]) {
				return;
			}
			NSString *key = [@"AVGQ" stringByAppendingString:[name substringFromIndex:4]];
			// A number without a value on this model is in no dictionary; its type then selects one.
			NSMutableDictionary *answers = booleans[key] ? booleans : integers[key] ? integers :
			    floats[key] || CFNumberIsFloatType((__bridge CFNumberRef)value) ? floats : integers;
			answers[key] = value;
			applied++;
		}];
		os_log(OS_LOG_DEFAULT, "fuxi-camera-caps: %u values from the camera overlay", applied);
	}
}
