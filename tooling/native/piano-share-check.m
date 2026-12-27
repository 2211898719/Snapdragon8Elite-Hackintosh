// SPDX-License-Identifier: BSD-2-Clause-Patent
// One synthetic file, the system AirDrop picker, no changes to discovery,
// pairing or incoming requests. Only the system service handles selection.
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

@interface Transfer : NSObject <NSSharingServiceDelegate>
@property BOOL finished;
@property BOOL success;
@property(strong) NSWindow *window;
@end
@implementation Transfer
- (void)cancel:(id)sender
{
    (void)sender;
    self.finished = YES;
    puts("service=cancelled");
}
- (NSWindow *)sharingService:(NSSharingService *)service sourceWindowForShareItems:(NSArray *)items
         sharingContentScope:(NSSharingContentScope *)scope
{
    (void)service;
    (void)items;
    if (scope) *scope = NSSharingContentScopeItem;
    return self.window;
}
- (void)sharingService:(NSSharingService *)service willShareItems:(NSArray *)items
{
    (void)service;
    printf("service=will-share count=%lu\n", (unsigned long)items.count);
}
- (void)sharingService:(NSSharingService *)service didShareItems:(NSArray *)items
{
    (void)service;
    self.success = items.count == 1;
    self.finished = YES;
    printf("service=sent count=%lu\n", (unsigned long)items.count);
}
- (void)sharingService:(NSSharingService *)service didFailToShareItems:(NSArray *)items error:(NSError *)error
{
    (void)service;
    (void)items;
    self.finished = YES;
    printf("service=failed code=%ld\n", (long)error.code);
}
@end

int main(int argc, const char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IONBF, 0);
        if (argc < 2 || argc > 3) {
            fputs("usage: piano-share-check /path/Piano-Check-*.bin [recipient-hint]\n", stderr);
            return 2;
        }
        struct stat st;
        NSString *path = [NSString stringWithUTF8String:argv[1]];
        if (!path.isAbsolutePath || ![path.lastPathComponent hasPrefix:@"Piano-Check-"] ||
            ![path.pathExtension isEqualToString:@"bin"] || lstat(argv[1], &st) ||
            !S_ISREG(st.st_mode) || st.st_uid != getuid() || st.st_nlink != 1 ||
            st.st_size < 1024 || st.st_size > (512LL << 20)) return 2;
        NSURL *url = [NSURL fileURLWithPath:path isDirectory:NO];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        NSSharingService *s = [NSSharingService sharingServiceNamed:NSSharingServiceNameSendViaAirDrop];
        if (!s || ![s canPerformWithItems:@[url]]) { puts("service=unavailable"); return 3; }
        Transfer *t = [Transfer new];
        s.delegate = t;
        t.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 420, 114)
                                              styleMask:NSWindowStyleMaskTitled
                                                backing:NSBackingStoreBuffered defer:NO];
        t.window.title = @"Piano · 隔空投送测试";
        NSTextField *label = [NSTextField labelWithString:
            [NSString stringWithFormat:@"正在通过系统隔空投送发送 %lld MiB 测试文件", st.st_size >> 20]];
        label.frame = NSMakeRect(20, 66, 385, 26);
        [t.window.contentView addSubview:label];
        NSButton *cancel = [NSButton buttonWithTitle:@"取消测试" target:t action:@selector(cancel:)];
        cancel.frame = NSMakeRect(283, 12, 120, 34);
        [t.window.contentView addSubview:cancel];
        [t.window center];
        [t.window makeKeyAndOrderFront:nil];
        [NSApp activate];
        if (argc == 3) {
            NSString *recipient = [NSString stringWithUTF8String:argv[2]];
            if (!recipient.length || [recipient rangeOfCharacterFromSet:
                NSCharacterSet.controlCharacterSet].location != NSNotFound) return 2;
            s.recipients = @[recipient];
        }
        double start = NSProcessInfo.processInfo.systemUptime;
        NSTimer *timer = [NSTimer timerWithTimeInterval:0.35 repeats:YES block:^(NSTimer *tick) {
            @autoreleasepool {
                const double elapsed = NSProcessInfo.processInfo.systemUptime - start;
                if (elapsed > 180.0 || t.finished) {
                    [tick invalidate];
                    [NSApp stop:nil];
                    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                           location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                           context:nil subtype:0 data1:0 data2:0] atStart:NO];
                    return;
                }
            }
        }];
        [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
        dispatch_async(dispatch_get_main_queue(), ^{ [s performWithItems:@[url]]; });
        [NSApp run];
        [timer invalidate];
        s.delegate = nil;
        printf("finished=%d success=%d wall_s=%.3f\n", t.finished, t.success,
               NSProcessInfo.processInfo.systemUptime - start);
        return t.finished && t.success ? 0 : 1;
    }
}
