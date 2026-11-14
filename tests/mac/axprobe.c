// Times N sequential accessibility requests against a process, the way a
// window manager makes them when it focuses or moves a window. A game that
// keeps its main thread out of the OS event loop answers one per frame.
//
//   cc -O2 -o /tmp/axprobe tests/mac/axprobe.c -framework ApplicationServices
//   /tmp/axprobe PID [COUNT]
//
// An ordinary app answers in well under a millisecond each.
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int argc, char **argv) {
    pid_t pid = atoi(argv[1]);
    int n = argc > 2 ? atoi(argv[2]) : 50;
    if (!AXIsProcessTrusted()) { printf("not trusted for accessibility\n"); return 2; }
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    AXUIElementSetMessagingTimeout(app, 5.0);
    CFArrayRef wins = NULL;
    double t0 = now();
    AXError e = AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, (CFTypeRef *)&wins);
    if (e || !wins || CFArrayGetCount(wins) == 0) { printf("no windows (error %d)\n", (int)e); return 1; }
    AXUIElementRef w = CFArrayGetValueAtIndex(wins, 0);
    double worst = 0;
    for (int i = 0; i < n; i++) {
        CFTypeRef v = NULL;
        double a = now();
        AXUIElementCopyAttributeValue(w, (i & 1) ? kAXPositionAttribute : kAXSizeAttribute, &v);
        double d = now() - a;
        if (d > worst) worst = d;
        if (v) CFRelease(v);
    }
    double total = now() - t0;
    printf("%d requests: %.1f ms total, %.2f ms each on average, worst %.1f ms\n", n + 1, total, total / (n + 1), worst);
    return 0;
}
