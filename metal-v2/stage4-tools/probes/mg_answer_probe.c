// SPDX-License-Identifier: BSD-2-Clause-Patent
// Print MobileGestalt answers: ./mg_answer_probe IOSurfaceFormatDictionary ProductType ...
// clang -arch arm64e -framework CoreFoundation mg_answer_probe.c -o mg_answer_probe
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv) {
    void *h = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW);
    CFTypeRef (*MGCopyAnswer)(CFStringRef, CFDictionaryRef) = h ? dlsym(h, "MGCopyAnswer") : NULL;
    if (!MGCopyAnswer) { printf("no MGCopyAnswer\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        CFStringRef k = CFStringCreateWithCString(NULL, argv[i], kCFStringEncodingUTF8);
        CFTypeRef v = MGCopyAnswer(k, NULL);
        printf("== %s\n", argv[i]);
        if (v) { CFShow(v); CFRelease(v); } else printf("(null)\n");
        CFRelease(k);
    }
    return 0;
}
