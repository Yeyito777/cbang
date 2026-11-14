// Posts synthetic keyboard, mouse-button and wheel events straight to one process (needs Accessibility
// permission). Keyboard events reach a hidden window; mouse events need the window under the pointer.
//   cc -O2 -o /tmp/postevents tests/mac/postevents.c -framework ApplicationServices && /tmp/postevents PID X Y
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    pid_t pid = atoi(argv[1]);
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    // 'a' (keycode 0) down, held 100 ms, up; then F5 (96) tapped; right shift (60) held
    int taps[][2] = { {0, 100}, {96, 5} };
    for (int i = 0; i < 2; i++) {
        CGEventRef d = CGEventCreateKeyboardEvent(src, (CGKeyCode)taps[i][0], true), u = CGEventCreateKeyboardEvent(src, (CGKeyCode)taps[i][0], false);
        CGEventPostToPid(pid, d); usleep(taps[i][1] * 1000); CGEventPostToPid(pid, u); usleep(60000);
        CFRelease(d); CFRelease(u);
    }
    CGPoint at = { atof(argv[2]), atof(argv[3]) };
    CGEventRef mv = CGEventCreateMouseEvent(src, kCGEventMouseMoved, at, kCGMouseButtonLeft);
    CGEventPostToPid(pid, mv); usleep(50000);
    CGEventRef rd = CGEventCreateMouseEvent(src, kCGEventRightMouseDown, at, kCGMouseButtonRight), ru = CGEventCreateMouseEvent(src, kCGEventRightMouseUp, at, kCGMouseButtonRight);
    CGEventPostToPid(pid, rd); usleep(80000); CGEventPostToPid(pid, ru); usleep(50000);
    CGEventRef od = CGEventCreateMouseEvent(src, kCGEventOtherMouseDown, at, kCGMouseButtonCenter), ou = CGEventCreateMouseEvent(src, kCGEventOtherMouseUp, at, kCGMouseButtonCenter);
    CGEventPostToPid(pid, od); usleep(80000); CGEventPostToPid(pid, ou); usleep(50000);
    CGEventRef wh = CGEventCreateScrollWheelEvent(src, kCGScrollEventUnitLine, 2, -3, 0);
    CGEventPostToPid(pid, wh); usleep(100000);
    printf("posted\n");
    return 0;
}
