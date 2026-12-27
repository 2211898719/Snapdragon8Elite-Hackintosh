// SPDX-License-Identifier: BSD-2-Clause-Patent
// Normal tests always use the system device. A separately built comparison
// tool can instantiate one of two pinned, signed plugins in its own process.
// Never alter the global driver selection or fall back to the system plugin.
#pragma once
#import <Metal/Metal.h>

#if defined(PIANO_TEST_PLUGIN_A) && defined(PIANO_TEST_PLUGIN_B)
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <Security/Security.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

@protocol PianoPluginEntry
- (instancetype)initWithAcceleratorPort:(io_service_t)port options:(unsigned long long)options;
@end

static NSString *pianoTestExecutable;
static NSString *pianoTestHash;

static BOOL pianoCheckPluginSignature(NSURL *url)
{
    SecStaticCodeRef code = NULL;
    if (SecStaticCodeCreateWithPath((__bridge CFURLRef)url, kSecCSDefaultFlags, &code))
        return NO;
    CFDictionaryRef raw = NULL;
    OSStatus result = SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckAllArchitectures, NULL);
    if (result == errSecSuccess)
        result = SecCodeCopySigningInformation(code, kSecCSSigningInformation, &raw);
    CFRelease(code);
    NSDictionary *info = CFBridgingRelease(raw);
    NSData *hash = info[(__bridge NSString *)kSecCodeInfoUnique];
    if (result != errSecSuccess || hash.length != 20)
        return NO;
    const unsigned char *bytes = hash.bytes;
    NSMutableString *actual = [NSMutableString stringWithCapacity:40];
    for (NSUInteger i = 0; i < hash.length; i++)
        [actual appendFormat:@"%02x", bytes[i]];
    if (![actual isEqualToString:@PIANO_TEST_PLUGIN_A] && ![actual isEqualToString:@PIANO_TEST_PLUGIN_B])
        return NO;
    pianoTestHash = [actual copy];
    return YES;
}

static BOOL pianoSameExecutable(const char *path)
{
    if (!path || !pianoTestExecutable) return NO;
    NSString *image = [NSString stringWithUTF8String:path];
    return [image.stringByResolvingSymlinksInPath isEqualToString:pianoTestExecutable];
}

static BOOL pianoTestDeviceVerified(id<MTLDevice> device)
{
    unsigned images = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char *name = _dyld_get_image_name(i);
        if (!name || !strstr(name, "/NativeAdrenoMetal")) continue;
        if (!pianoSameExecutable(name)) {
            fputs("plugin_error additional_image\n", stderr);
            return NO;
        }
        ++images;
    }
    Dl_info origin = {0};
    Method method = class_getInstanceMethod(object_getClass(device), @selector(newCommandQueue));
    if (images != 1 || !method || !dladdr((const void *)method_getImplementation(method), &origin) ||
        !pianoSameExecutable(origin.dli_fname)) {
        fputs("plugin_error method_origin\n", stderr);
        return NO;
    }
    fprintf(stderr, "plugin_verified cdhash=%s images=%u\n", pianoTestHash.UTF8String, images);
    return YES;
}

static id<MTLDevice> pianoTestDevice(void)
{
    const char *arg = getenv("PIANO_QA_BUNDLE");
    if (!arg || geteuid() == 0 || objc_lookUpClass("NativeAdrenoMetalV2Device"))
        return nil;
    NSString *path = [[NSString stringWithUTF8String:arg] stringByResolvingSymlinksInPath];
    if (!path.isAbsolutePath || ![path.pathExtension isEqualToString:@"bundle"])
        return nil;
    NSURL *url = [NSURL fileURLWithPath:path isDirectory:YES];
    if (!pianoCheckPluginSignature(url)) return nil;
    NSBundle *bundle = [NSBundle bundleWithURL:url];
    pianoTestExecutable = bundle.executablePath.stringByResolvingSymlinksInPath;
    if (!pianoTestExecutable || ![bundle loadAndReturnError:NULL]) return nil;
    Class entry = bundle.principalClass;
    if (!entry || strcmp(class_getName(entry), "NativeAdrenoMetalV2Device") ||
        !pianoSameExecutable(class_getImageName(entry)) ||
        ![entry instancesRespondToSelector:@selector(initWithAcceleratorPort:options:)])
        return nil;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
    if (!service) return nil;
    id<PianoPluginEntry> shell = [entry alloc];
    id<MTLDevice> device = (id<MTLDevice>)[shell initWithAcceleratorPort:service options:0];
    IOObjectRelease(service);
    return device && pianoTestDeviceVerified(device) ? device : nil;
}
#elif defined(PIANO_TEST_PLUGIN_A) || defined(PIANO_TEST_PLUGIN_B)
#error Both signed plugin pins are required
#else
static inline id<MTLDevice> pianoTestDevice(void) { return MTLCreateSystemDefaultDevice(); }
static inline BOOL pianoTestDeviceVerified(id<MTLDevice> device) { return device != nil; }
#endif
