/* Exits 0 if the display is on and the screen is unlocked, so windows can be
 * seen; 1 if not. tests/mac/window.sh asks before it starts.
 * cc -o display tests/mac/display.c -framework CoreGraphics -framework CoreFoundation */
#include <CoreGraphics/CoreGraphics.h>
#include <stdio.h>

extern CFDictionaryRef CGSessionCopyCurrentDictionary(void);

int main(void) {
    if (CGDisplayIsAsleep(CGMainDisplayID())) { puts("the display is asleep"); return 1; }
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (session) {
        CFTypeRef locked = CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked"));
        int is_locked = locked && CFGetTypeID(locked) == CFBooleanGetTypeID() && CFBooleanGetValue(locked);
        CFRelease(session);
        if (is_locked) { puts("the screen is locked"); return 1; }
    }
    puts("the display is on");
    return 0;
}
