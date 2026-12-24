// The menu bar of a program with an ordinary window (--bare): as little as such
// a program is expected to have. SDL's own has shortcuts that a program with
// keys of its own would lose, such as the one that closes the window.
#import <AppKit/AppKit.h>
#include "menu_mac.h"

static void (*picked)(int letter);

@interface CbangMenu : NSObject
@end
@implementation CbangMenu
// Typed, the program has the keys already: SDL sees them before the menu does.
- (void)pick:(NSMenuItem *)item {
    if (NSApp.currentEvent.type != NSEventTypeKeyDown) picked((int)item.tag);
}
@end

static NSMenu *submenu(NSMenu *bar, NSString *title) {
    NSMenuItem *root = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
    root.submenu = menu;
    [bar addItem:root];
    return menu;
}

void menu_mac(void (*pick)(int letter)) {
    static CbangMenu *target;
    picked = pick;
    target = [CbangMenu new];
    NSMenu *bar = [NSMenu new];
    NSString *name = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleName"] ?: NSProcessInfo.processInfo.processName;

    NSMenu *app = submenu(bar, name);
    [app addItemWithTitle:[@"About " stringByAppendingString:name] action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:[@"Quit " stringByAppendingString:name] action:@selector(terminate:) keyEquivalent:@"q"];

    NSMenu *edit = submenu(bar, @"Edit");
    NSString *titles[] = { @"Copy", @"Paste", @"Select All" }, *letters[] = { @"c", @"v", @"a" };
    for (int i = 0; i < 3; i++) {
        NSMenuItem *item = [edit addItemWithTitle:titles[i] action:@selector(pick:) keyEquivalent:letters[i]];
        item.target = target;
        item.tag = [letters[i] characterAtIndex:0];
    }

    NSMenu *window = submenu(bar, @"Window");
    [window addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [window addItemWithTitle:@"Toggle Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"].keyEquivalentModifierMask =
        NSEventModifierFlagControl | NSEventModifierFlagCommand;
    NSApp.windowsMenu = window;
    NSApp.mainMenu = bar;
}
