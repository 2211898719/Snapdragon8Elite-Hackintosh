// SPDX-License-Identifier: BSD-2-Clause-Patent
// Observe Foundation progress for a selected file or direct children
// of a selected folder. Never enumerate the directory or print names.
// Never open the payload, publish a progress object, pause or cancel an operation.
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <sys/stat.h>

// A Foundation proxy may expose the published file URL only in userInfo.
// Keep the subscriber read-only and never log either representation.
static NSURL *publishedFile(NSProgress *p)
{
    NSURL *url = p.fileURL;
    if (!url.isFileURL) {
        id key = p.userInfo[NSProgressFileURLKey];
        if (![key isKindOfClass:NSURL.class]) return nil;
        url = key;
    }
    return url.isFileURL ? url.filePathURL : nil;
}

// The system can publish an AirDrop placeholder with neither kind set.
// Directory mode therefore cannot identify AirDrop uniquely. Accept
// receiving operations and otherwise untyped, initially empty files.
// A publisher can precede creation of the placeholder by a few ticks.
static BOOL directChild(NSProgress *p, const struct stat *folder)
{
    NSURL *url = publishedFile(p);
    if (!url.isFileURL || !url.fileSystemRepresentation || !url.lastPathComponent.length) return NO;
    if (p.kind && ![p.kind isEqualToString:NSProgressKindFile]) return NO;
    if (p.fileOperationKind && ![p.fileOperationKind isEqualToString:NSProgressFileOperationKindReceiving]) return NO;
    NSURL *parent = url.URLByDeletingLastPathComponent;
    struct stat st;
    if (!parent.fileSystemRepresentation || lstat(parent.fileSystemRepresentation, &st) ||
        !S_ISDIR(st.st_mode) || st.st_dev != folder->st_dev || st.st_ino != folder->st_ino) return NO;
    return !lstat(url.fileSystemRepresentation, &st) && S_ISREG(st.st_mode) &&
           (p.fileOperationKind || st.st_size == 0);
}

static NSArray<NSProgress *> *visibleItems(NSArray<NSProgress *> *list, const struct stat *st)
{
    if (!S_ISDIR(st->st_mode)) return list;
    NSMutableArray<NSProgress *> *items = [NSMutableArray array];
    for (NSProgress *p in list) if (directChild(p, st)) [items addObject:p];
    return items;
}

@interface AirDropMeter : NSObject
@property(readonly) NSStatusItem *item;
@property(readonly) NSMenuItem *amount;
@property(readonly) NSMenuItem *rate;
@property(readonly) NSMenuItem *status;
@property(readonly) NSURL *url;
@property(readonly) NSProgress *previous;
- (instancetype)initWithURL:(NSURL *)url folder:(BOOL)folder;
- (void)show:(NSArray<NSProgress *> *)snapshot;
@end

@implementation AirDropMeter {
    int64_t _lastBytes, _total;
    double _lastTime, _lastChange, _speed;
    BOOL _hasRate, _done, _cancelled, _folder;
    NSURL *_target;
}
- (instancetype)initWithURL:(NSURL *)url folder:(BOOL)folder
{
    if ((self = [super init])) {
        _url = url;
        _folder = folder;
        _item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
        NSMenu *menu = [[NSMenu alloc] initWithTitle:@"隔空投送"];
        [menu addItemWithTitle:folder ? @"文件夹接收进度" : @"隔空投送" action:nil keyEquivalent:@""];
        [menu addItem:NSMenuItem.separatorItem];
        _status = [menu addItemWithTitle:@"等待系统进度" action:nil keyEquivalent:@""];
        _amount = [menu addItemWithTitle:@"已接收  —" action:nil keyEquivalent:@""];
        _rate = [menu addItemWithTitle:@"速度  —" action:nil keyEquivalent:@""];
        [menu addItemWithTitle:@"访达显示 0 字节时，以系统进度为准" action:nil keyEquivalent:@""];
        if (folder) [menu addItemWithTitle:@"系统可能未标明文件来源，速度按字节估算" action:nil keyEquivalent:@""];
        [menu addItem:NSMenuItem.separatorItem];
        NSMenuItem *quit = [menu addItemWithTitle:@"关闭进度显示" action:@selector(terminate:) keyEquivalent:@"q"];
        quit.target = NSApp;
        _item.menu = menu;
        _item.button.title = @"投送  —";
    }
    return self;
}

- (void)show:(NSArray<NSProgress *> *)snapshot
{
    if (!snapshot.count) {
        if (!_previous || _cancelled) return;
        // Unpublishing can also mean a cancellation. Never infer success
        // from a disappearing publisher or from a placeholder alone.
        struct stat st;
        BOOL match = _total > 0 && _target.fileSystemRepresentation && !lstat(_target.fileSystemRepresentation, &st) &&
                     S_ISREG(st.st_mode) && st.st_size == _total;
        _status.title = match ? @"已落盘，文件大小相符" : @"系统进度已结束，尚未确认落盘";
        _item.button.title = match ? @"投送  大小相符" : @"投送  未确认";
        if (match) {
            _amount.title = [NSString stringWithFormat:@"已接收  %.2f MB  ·  100%%", _total / 1e6];
            _previous = nil;
        }
        _rate.title = @"速度  —";
        _done = YES;
        return;
    }
    if (snapshot.count != 1) {
        _status.title = _folder ? @"正在接收多个文件，暂不合并" : @"此文件有多个进度，暂不合并";
        _item.button.title = @"投送  —";
        _amount.title = @"已接收  —";
        _rate.title = @"速度  —";
        _previous = nil;
        return;
    }
    NSProgress *p = snapshot.firstObject;
    const int64_t bytes = p.completedUnitCount, total = p.totalUnitCount;
    if (p.cancelled) {
        _item.button.title = @"投送  已取消";
        _status.title = @"传输已取消";
        _amount.title = @"已接收  —";
        _rate.title = @"速度  —";
        _cancelled = YES;
        _done = YES;
        return;
    }
    if (p.indeterminate || total <= 0 || bytes < 0 || bytes > total) {
        _status.title = @"等待有效的系统进度";
        _item.button.title = @"投送  —";
        _amount.title = @"已接收  —";
        _rate.title = @"速度  —";
        _previous = nil;
        return;
    }
    const double now = NSProcessInfo.processInfo.systemUptime;
    if (_previous != p || total != _total || bytes < _lastBytes || _done || p.paused) {
        _cancelled = NO;
        _hasRate = NO;
        _lastChange = _lastTime = now;
        _lastBytes = bytes;
        _total = total;
        _target = _folder ? publishedFile(p) : _url;
        _previous = p;
    } else if (now - _lastTime >= 0.9) {
        double sample = (double)(bytes - _lastBytes) / (now - _lastTime);
        _speed = _hasRate ? 0.6 * _speed + 0.4 * sample : sample;
        if (bytes != _lastBytes) _lastChange = now;
        if (now - _lastChange > 3.0) _speed = 0;
        _hasRate = YES;
        _lastTime = now;
        _lastBytes = bytes;
    }
    _done = p.finished && bytes == total;
    const BOOL receiving = !_done && !p.paused;
    // Truncate so the last 0.05 percent cannot round up to completion.
    double percent = floor(1000.0 * (double)bytes / total) / 10.0;
    _amount.title = [NSString stringWithFormat:@"已接收  %.2f / %.2f MB  ·  %.1f%%", bytes / 1e6, total / 1e6, percent];
    _status.title = _done ? @"系统报告传输完成，等待确认落盘" : p.paused ? @"已暂停" :
                    now - _lastChange > 3.0 ? @"等待新数据" : @"正在接收";
    _rate.title = receiving && _hasRate ?
        [NSString stringWithFormat:@"速度  %.2f MB/s  ·  %.2f Mb/s", _speed / 1e6, _speed * 8e-6] : @"速度  —";
    _item.button.title = receiving && _hasRate ?
        [NSString stringWithFormat:@"↓ %.1f%%  %.2f MB/s", percent, _speed / 1e6] :
        [NSString stringWithFormat:@"投送  %.1f%%%@", percent, p.paused ? @"  暂停" : @""];
}
@end

int main(int argc, const char *argv[])
{
    @autoreleasepool {
        BOOL inBundle = [NSBundle.mainBundle.bundleIdentifier isEqualToString:@"org.piano.check.progress"];
        BOOL menu = (argc >= 2 && !strcmp(argv[1], "--menu")) || (inBundle && argc == 1);
        BOOL directoryProbe = argc == 3 && !strcmp(argv[1], "--folder");
        if (menu ? argc > 3 : (!directoryProbe && argc != 2)) {
            fprintf(stderr, "usage: piano-progress-check FILE | --folder DIR | --menu [FILE_OR_DIR]\n");
            return 2;
        }
        if (menu) {
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }
        NSURL *url;
        if (menu && argc <= 2) {
            NSOpenPanel *panel = [NSOpenPanel openPanel];
            panel.directoryURL = [NSFileManager.defaultManager URLsForDirectory:NSDownloadsDirectory
                                                                     inDomains:NSUserDomainMask].firstObject;
            panel.canChooseDirectories = YES;
            panel.canChooseFiles = YES;
            panel.allowsMultipleSelection = NO;
            panel.message = @"投送前可选择下载文件夹，或选中正在接收的 0 字节文件。关闭菜单栏工具即可停止观察。";
            panel.prompt = @"显示进度";
            panel.resolvesAliases = NO;
            [NSApp activate];
            if ([panel runModal] != NSModalResponseOK) return 0;
            url = panel.URL;
        } else {
            const char *file = argv[argc - 1];
            NSString *path = [NSFileManager.defaultManager stringWithFileSystemRepresentation:file length:strlen(file)];
            if (!path) return 2;
            url = [NSURL fileURLWithPath:path];
        }
        struct stat st;
        if (!url.fileSystemRepresentation || lstat(url.fileSystemRepresentation, &st)) return 2;
        BOOL folder = S_ISDIR(st.st_mode);
        if (folder ? (!menu && !directoryProbe) : (!S_ISREG(st.st_mode) || directoryProbe)) return 2;
        if (folder) url = [NSURL fileURLWithPath:url.path isDirectory:YES];
        NSObject *lock = [NSObject new];
        NSMutableSet<NSProgress *> *active = [NSMutableSet set];
        __block NSUInteger count = 0;
        id subscriber = [NSProgress addSubscriberForFileURL:url
            withPublishingHandler:^NSProgressUnpublishingHandler(NSProgress *p) {
                @synchronized (lock) {
                    [active addObject:p];
                    count++;
                }
                return ^{
                    @synchronized (lock) {
                        [active removeObject:p];
                    }
                };
            }];
        if (!subscriber) return 3;
        if (menu) {
            AirDropMeter *meter = [[AirDropMeter alloc] initWithURL:url folder:folder];
            NSTimer *timer = [NSTimer timerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *unused) {
                (void)unused;
                NSArray<NSProgress *> *snapshot;
                @synchronized (lock) { snapshot = active.allObjects; }
                [meter show:visibleItems(snapshot, &st)];
            }];
            [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
            [NSApp run];
            [timer invalidate];
            [NSProgress removeSubscriber:subscriber];
            return 0;
        }
        setvbuf(stdout, NULL, _IOLBF, 0);
        for (int i = 0; i < 10; i++) {
            @autoreleasepool {
                [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
                NSArray<NSProgress *> *snapshot;
                @synchronized (lock) { snapshot = active.allObjects; }
                for (NSProgress *p in visibleItems(snapshot, &st)) {
                    printf("sample=%d completed=%lld total=%lld fraction=%.7f indeterminate=%d finished=%d "
                           "cancelled=%d paused=%d file=%d receiving=%d\n",
                           i, (long long)p.completedUnitCount, (long long)p.totalUnitCount,
                           p.fractionCompleted, p.indeterminate, p.finished, p.cancelled, p.paused,
                           [p.kind isEqualToString:NSProgressKindFile],
                           [p.fileOperationKind isEqualToString:NSProgressFileOperationKindReceiving]);
                }
            }
        }
        [NSProgress removeSubscriber:subscriber];
        @synchronized (lock) {
            if (folder) printf("folder=1 publishers=%lu\n", (unsigned long)count);
            else printf("publishers=%lu initial_file_bytes=%lld\n", (unsigned long)count, (long long)st.st_size);
        }
    }
    return 0;
}
