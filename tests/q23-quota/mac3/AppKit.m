#import <AppKit/AppKit.h>
// 生产定时器需要 NSApp。禁止测试宿主前台激活，不创建窗口。
__attribute__((constructor)) static void quotaHostStart(void) {
    @autoreleasepool {
        [[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyProhibited];
    }
}
