#import <AppKit/AppKit.h>
#include "panel.h"
#include <assert.h>

/* 只遍历传入的私有视图，直接调用本进程控件的辅助功能动作，不请求系统 AX 权限。 */
static void structure(id<NSAccessibility> node,int level,int native){
    if(!node||level>15)return;
    NSString *identifier=[node respondsToSelector:@selector(accessibilityIdentifier)]?[node accessibilityIdentifier]:nil;
    BOOL known=[identifier hasPrefix:@"plan."]||[identifier hasPrefix:@"deepseek."];
    printf("%s %d %s %s\n",native?"view":"local",level,NSStringFromClass([(NSObject *)node class]).UTF8String,
           known?identifier.UTF8String:"-");
    if(native){
        for(NSView *child in [(NSView *)node subviews])structure((id<NSAccessibility>)child,level+1,1);
    }else if([node respondsToSelector:@selector(accessibilityChildren)]){
        for(id child in [node accessibilityChildren])structure(child,level+1,0);
    }
}
static int find_control(id<NSAccessibility> node,NSString *identifier,int press,int depth){
    if(!node||depth>18)return 0;
    if([node respondsToSelector:@selector(accessibilityIdentifier)]&&
       [[node accessibilityIdentifier] isEqualToString:identifier]){
        if(!press)return 1;
        if(![node respondsToSelector:@selector(accessibilityPerformPress)])return -1;
        return [node accessibilityPerformPress]?1:-2;
    }
    if([node respondsToSelector:@selector(accessibilityChildren)]){
        for(id child in [node accessibilityChildren]){
            int found=find_control(child,identifier,press,depth+1);
            if(found)return found;
        }
    }
    return 0;
}
int q23_control(void *root,const char *identifier,int press){
    NSView *view=(__bridge NSView *)root;
    assert([view isKindOfClass:[NSView class]]&&[NSThread isMainThread]&&!view.window.visible);
    static int counter;
    if(++counter==40){
        structure((id<NSAccessibility>)view,0,1);
        structure((id<NSAccessibility>)view,0,0);
        structure((id<NSAccessibility>)view.window,0,0);
    }
    return find_control((id<NSAccessibility>)view,[NSString stringWithUTF8String:identifier],press,0);
}
