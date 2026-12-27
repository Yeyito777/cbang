/* desk.c: what a program shares with the rest of the desktop: the clipboard,
 * its window's properties, and the arguments it was started with.
 *
 * Other programs answer clipboard requests when they please, so everything
 * that talks to them happens on a thread of its own: an X11 connection of our
 * own on Linux, a serial queue on macOS, a worker on Windows. A program asks, goes on ticking, and
 * finds the answer in a later tick. Without a window (tests, servers) the
 * clipboard is the program's own and never touches the user's. */
#include "cbang.h"
#include "rt.h"
#include "floor.h"
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef CB_X11
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include "paste_mac.h"
#endif

#define CLIPS 2                 /* the clipboard, and the selection the middle button pastes */
#define MAX_TYPES 8
#define MAX_CLIP (64u << 20)
#define TYPE_LEN 128
#define ANSWER_MS 5000

typedef struct { char type[TYPE_LEN]; uint8_t *p; size_t n; } Item;
typedef struct { Item item[MAX_TYPES]; int n; } Offer;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int allowed, backend;                            /* backend: 0 our own memory, 1 X11, 2 macOS, 3 Windows */
static Offer staged[CLIPS];                             /* written this tick (game thread only) */
static Offer own[CLIPS];                                /* what we offer other programs; guarded by mu */
static int state;                                       /* of the last request: 0 none, 1 waiting, 2 here, 3 not there */
static uint32_t request_no;                             /* an answer to an earlier request is dropped */
static uint8_t *got;
static size_t got_n;

void desk_allow(int on) { allowed = on; }

static void offer_clear(Offer *o) {
    for (int i = 0; i < o->n; i++) free(o->item[i].p);
    memset(o, 0, sizeof *o);
}

static int clips;                                       /* how often the clipboard has changed; 0 where nobody says */

static int is_text(const char *type) { return !strcmp(type, "text/plain") || !strcmp(type, "text/plain;charset=utf-8"); }

/* callers hold mu */
static const Item *offer_find(const Offer *o, const char *type) {
    for (int i = 0; i < o->n; i++)
        if (!strcmp(o->item[i].type, type) || (is_text(type) && is_text(o->item[i].type))) return &o->item[i];
    return NULL;
}

/* the answer to request `no`; takes over p. NULL: there is no such thing on the clipboard */
static void answer(uint32_t no, uint8_t *p, size_t n) {
    pthread_mutex_lock(&mu);
    if (no == request_no && state == 1) {
        free(got);
        got = p;
        got_n = p ? n : 0;
        state = p ? 2 : 3;
        p = NULL;
    }
    pthread_mutex_unlock(&mu);
    free(p);
    cb_notify();
}

static uint8_t *copy_bytes(const void *p, size_t n) {
    uint8_t *d = malloc(n ? n : 1);
    if (d && n) memcpy(d, p, n);
    return d;
}

/* answers from what this program itself put there; 0 if it has nothing there */
static int answer_own(int which, const char *type, uint32_t no) {
    pthread_mutex_lock(&mu);
    const Offer *o = &own[which];
    if (!o->n) { pthread_mutex_unlock(&mu); return 0; }
    uint8_t *p = NULL;
    size_t n = 0;
    if (!*type) {
        Buf b = { 0 };
        for (int i = 0; i < o->n; i++) buf_printf(&b, "%s%s", i ? "\n" : "", o->item[i].type);
        p = (uint8_t *)b.p;
        n = b.n;
    } else {
        const Item *it = offer_find(o, type);
        if (it) { p = copy_bytes(it->p, it->n); n = it->n; }
    }
    pthread_mutex_unlock(&mu);
    answer(no, p, n);
    return 1;
}

/* ---- window properties ----
 * Named texts kept with the window. The program and other programs both read
 * and set them: with `cbang prop`, and on X11 as properties of the window
 * itself, which window managers and scripts already use. */
#define MAX_PROPS 64
#define PROP_TEXT 65536
typedef struct { char name[64]; char *text; int version; int dirty; } Prop;
static Prop props[MAX_PROPS];
static int nprops;                                      /* both guarded by mu */

/* Names the window system gives a meaning of its own are not the program's to change. */
static int prop_name(CbSlice s, char out[64]) {
    static const char *const theirs[] = { "_NET_WM_ICON_NAME" };        /* but these are meant to be set */
    static const char *const kept[] = { "WM_", "_NET_", "_MOTIF_", "_XEMBED", "_GTK_", "_KDE_", "XKLAVIER", "SDL_" };
    int n = cb_textlen(s);
    if (n < 1 || n > 63) return 0;
    memcpy(out, s.p, (size_t)n);
    out[n] = 0;
    if (strspn(out, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.") != (size_t)n) return 0;
    for (size_t i = 0; i < sizeof theirs / sizeof *theirs; i++)
        if (!strcmp(out, theirs[i])) return 1;
    for (size_t i = 0; i < sizeof kept / sizeof *kept; i++)
        if (!strncmp(out, kept[i], strlen(kept[i]))) return 0;
    return 1;
}

/* callers hold mu; NULL when the table is full */
static Prop *prop_find(const char *name, int make) {
    for (int i = 0; i < nprops; i++)
        if (!strcmp(props[i].name, name)) return &props[i];
    if (!make || nprops == MAX_PROPS) return NULL;
    Prop *p = &props[nprops++];
    memset(p, 0, sizeof *p);
    snprintf(p->name, sizeof p->name, "%s", name);
    p->text = xstrdup("");
    return p;
}

/* somebody else set it; callers hold mu. Returns whether that changed anything */
static int prop_outside(Prop *p, const char *text, size_t n) {
    if (n > PROP_TEXT) n = PROP_TEXT;
    if (strlen(p->text) == n && !memcmp(p->text, text, n)) return 0;
    char *t = malloc(n + 1);
    if (!t) return 0;
    memcpy(t, text, n);
    t[n] = 0;
    free(p->text);
    p->text = t;
    p->version++;
    return 1;
}

/* ---- X11 ---- */
#ifdef CB_X11
static Display *dpy;
static Window target, mine;     /* the program's window; ours, which owns the clipboard */
static int cmd[2] = { -1, -1 };
static pthread_t x_thread;
static int x_running, x_stop;
static XErrorHandler other_errors;
static Atom a_clipboard, a_targets, a_utf8, a_text, a_incr, a_answer;
static int claim[CLIPS];                                /* to be taken over; guarded by mu */
static struct { int asked, which; char type[TYPE_LEN]; uint32_t no; } want;     /* guarded by mu */
static struct { int active, incr, second; Atom type, sel; uint32_t no; double due; uint8_t *p; size_t n; } take;   /* the x thread's */
typedef struct { Window to; Atom prop, type; uint8_t *p; size_t n, at; double due; } Send;
static Send sends[16];                                  /* large answers go in pieces; the x thread's */

/* A window that went away between two calls is an ordinary event here, not a reason to end the process. */
static int on_x_error(Display *d, XErrorEvent *e) { return d == dpy ? 0 : other_errors ? other_errors(d, e) : 0; }

static double clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static void x_nudge(void) {
    char b = 0;
    while (write(cmd[1], &b, 1) < 0 && errno == EINTR) { }
}

static Atom sel_atom(int which) { return which ? XA_PRIMARY : a_clipboard; }
static Atom type_atom(const char *type) { return !*type ? a_targets : is_text(type) ? a_utf8 : XInternAtom(dpy, type, False); }

static size_t piece(void) {
    long most = XExtendedMaxRequestSize(dpy);
    if (!most) most = XMaxRequestSize(dpy);
    size_t n = (size_t)most * 4 - 1024;
    return n > 262144 ? 262144 : n;
}

/* the whole of a window's property, or NULL */
static uint8_t *x_prop(Window w, Atom prop, int drop, Atom *type, size_t *n) {
    int format;
    unsigned long count, left;
    unsigned char *v = NULL;
    *n = 0;
    if (XGetWindowProperty(dpy, w, prop, 0, MAX_CLIP / 4, drop ? True : False, AnyPropertyType, type, &format, &count, &left, &v) != Success) return NULL;
    if (*type == None || !v) { if (v) XFree(v); return NULL; }
    size_t unit = format == 32 ? sizeof(long) : (size_t)format / 8;     /* Xlib hands 32-bit items out as longs */
    uint8_t *p = copy_bytes(v, count * unit);
    *n = count * unit;
    XFree(v);
    return p;
}

static void x_ask(Atom type) {
    take.type = type;
    take.due = clock_ms() + ANSWER_MS;
    XDeleteProperty(dpy, mine, a_answer);
    XConvertSelection(dpy, take.sel, type, a_answer, mine, CurrentTime);
}

static void take_done(uint8_t *p, size_t n) {
    take.active = 0;
    if (p && take.type == a_targets) {                  /* atoms, as names one to a line; text first, under its usual name */
        Atom *a = (Atom *)(void *)p;
        Buf b = { 0 };
        buf_puts(&b, "");
        int text = 0;
        for (size_t i = 0; i < n / sizeof *a; i++) text |= a[i] == a_utf8 || a[i] == XA_STRING || a[i] == a_text;
        if (text) buf_puts(&b, "text/plain");
        for (size_t i = 0; i < n / sizeof *a; i++) {
            char *name = a[i] ? XGetAtomName(dpy, a[i]) : NULL;
            if (name && strchr(name, '/') && !is_text(name)) buf_printf(&b, "%s%s", b.n ? "\n" : "", name);
            if (name) XFree(name);
        }
        free(p);
        p = (uint8_t *)b.p;
        n = b.n;
    }
    answer(take.no, p, n);
}

static void on_selection(XSelectionEvent *e) {
    if (!take.active || take.incr || e->requestor != mine || e->target != take.type) return;
    if (e->property == None) {
        if (take.type == a_utf8 && !take.second) { take.second = 1; x_ask(XA_STRING); return; }      /* an old program: plain letters */
        take_done(NULL, 0);
        return;
    }
    Atom type;
    size_t n;
    uint8_t *p = x_prop(mine, a_answer, 1, &type, &n);
    if (p && type == a_incr) {                          /* it comes in pieces, each after we took the last away */
        free(p);
        take.incr = 1;
        take.p = NULL;
        take.n = 0;
        take.due = clock_ms() + ANSWER_MS;
        return;
    }
    if (p && take.type == XA_STRING && take.second) {   /* Latin-1 */
        uint8_t *u = malloc(n * 2 + 1);
        size_t k = 0;
        for (size_t i = 0; u && i < n; i++) {
            if (p[i] < 0x80) u[k++] = p[i];
            else { u[k++] = (uint8_t)(0xC0 | p[i] >> 6); u[k++] = (uint8_t)(0x80 | (p[i] & 0x3F)); }
        }
        free(p);
        p = u;
        n = k;
    }
    take_done(p, n);
}

static void on_piece(void) {
    Atom type;
    size_t n;
    uint8_t *p = x_prop(mine, a_answer, 1, &type, &n);
    take.due = clock_ms() + ANSWER_MS;
    if (p && n && take.n + n <= MAX_CLIP) {
        uint8_t *all = realloc(take.p, take.n + n);
        if (all) { memcpy(all + take.n, p, n); take.p = all; take.n += n; free(p); return; }
    }
    int whole = p && !n;
    free(p);
    take.incr = 0;
    if (whole) take_done(take.p ? take.p : copy_bytes("", 0), take.n);
    else { free(take.p); take_done(NULL, 0); }
    take.p = NULL;
}

/* another program wants what we offered */
static void on_request(XSelectionRequestEvent *e) {
    XSelectionEvent r = { .type = SelectionNotify, .requestor = e->requestor, .selection = e->selection, .target = e->target, .property = None, .time = e->time };
    Atom prop = e->property ? e->property : e->target;
    int which = e->selection == XA_PRIMARY;
    pthread_mutex_lock(&mu);
    const Offer *o = &own[which];
    if (o->n && e->target == a_targets) {
        Atom list[MAX_TYPES + 5];
        int k = 0;
        list[k++] = a_targets;
        for (int i = 0; i < o->n; i++) {
            if (is_text(o->item[i].type)) { list[k++] = a_utf8; list[k++] = XInternAtom(dpy, "text/plain;charset=utf-8", False); list[k++] = XA_STRING; }
            else list[k++] = XInternAtom(dpy, o->item[i].type, False);
        }
        XChangeProperty(dpy, e->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)list, k);
        r.property = prop;
    } else if (o->n) {
        const Item *it = NULL;
        if (e->target == a_utf8 || e->target == XA_STRING || e->target == a_text) it = offer_find(o, "text/plain");
        else {
            char *name = XGetAtomName(dpy, e->target);
            if (name) { it = offer_find(o, name); XFree(name); }
        }
        if (it && it->n <= piece()) {
            XChangeProperty(dpy, e->requestor, prop, e->target, 8, PropModeReplace, it->p, (int)it->n);
            r.property = prop;
        } else if (it) {
            Send *s = NULL;
            for (size_t i = 0; i < sizeof sends / sizeof *sends && !s; i++) if (!sends[i].p) s = &sends[i];
            if (s && (s->p = copy_bytes(it->p, it->n))) {
                long size = (long)it->n;
                s->to = e->requestor;
                s->prop = prop;
                s->type = e->target;
                s->n = it->n;
                s->at = 0;
                s->due = clock_ms() + ANSWER_MS;
                if (s->to != target) XSelectInput(dpy, s->to, PropertyChangeMask);
                XChangeProperty(dpy, s->to, prop, a_incr, 32, PropModeReplace, (unsigned char *)&size, 1);
                r.property = prop;
            }
        }
    }
    pthread_mutex_unlock(&mu);
    XSendEvent(dpy, e->requestor, False, 0, (XEvent *)&r);
}

static void send_on(Send *s) {
    size_t n = s->n - s->at, most = piece();
    if (n > most) n = most;
    XChangeProperty(dpy, s->to, s->prop, s->type, 8, PropModeReplace, s->p + s->at, (int)n);     /* the last one is empty: that is the end */
    s->at += n;
    s->due = clock_ms() + ANSWER_MS;
    if (n) return;
    if (s->to != target) XSelectInput(dpy, s->to, 0);
    free(s->p);
    memset(s, 0, sizeof *s);
}

static void x_prop_in(Prop *p) {                        /* callers hold mu */
    Atom type;
    size_t n;
    uint8_t *v = x_prop(target, XInternAtom(dpy, p->name, False), 0, &type, &n);
    if (v && prop_outside(p, (char *)v, strnlen((char *)v, n))) cb_notify();
    free(v);
}

static void on_property(XPropertyEvent *e) {
    if (e->window == mine) {
        if (e->atom == a_answer && e->state == PropertyNewValue && take.active && take.incr) on_piece();
        return;
    }
    if (e->state == PropertyDelete) {
        for (size_t i = 0; i < sizeof sends / sizeof *sends; i++)
            if (sends[i].p && sends[i].to == e->window && sends[i].prop == e->atom) { send_on(&sends[i]); return; }
        return;
    }
    if (e->window != target) return;
    char *name = XGetAtomName(dpy, e->atom);
    pthread_mutex_lock(&mu);
    Prop *p = name ? prop_find(name, 0) : NULL;
    if (p && !p->dirty) x_prop_in(p);
    pthread_mutex_unlock(&mu);
    if (name) XFree(name);
}

/* does what the game thread asked for */
static void x_commands(void) {
    pthread_mutex_lock(&mu);
    for (int w = 0; w < CLIPS; w++)
        if (claim[w]) { claim[w] = 0; XSetSelectionOwner(dpy, sel_atom(w), own[w].n ? mine : None, CurrentTime); }
    for (int i = 0; i < nprops; i++) {
        Prop *p = &props[i];
        Atom a;
        if (!p->dirty) continue;
        a = XInternAtom(dpy, p->name, False);
        if (p->dirty == 2) x_prop_in(p);                /* first named: it may have been set before */
        else if (*p->text) XChangeProperty(dpy, target, a, a_utf8, 8, PropModeReplace, (unsigned char *)p->text, (int)strlen(p->text));
        else XDeleteProperty(dpy, target, a);
        p->dirty = 0;
    }
    int asked = want.asked, which = want.which;
    char type[TYPE_LEN];
    memcpy(type, want.type, sizeof type);
    uint32_t no = want.no;
    want.asked = 0;
    pthread_mutex_unlock(&mu);
    if (!asked) return;
    if (XGetSelectionOwner(dpy, sel_atom(which)) == mine && answer_own(which, type, no)) return;
    free(take.p);
    memset(&take, 0, sizeof take);
    take.active = 1;
    take.no = no;
    take.sel = sel_atom(which);
    x_ask(type_atom(type));
}

/* The clipboard changing hands is told by an extension of X, asked for at run time where it is there. */
static int clip_event = -1;
static void x_watch_clipboard(void) {
    void *lib = dlopen("libXfixes.so.3", RTLD_NOW | RTLD_LOCAL);
    int first, error;
    Bool (*query)(Display *, int *, int *) = lib ? (Bool (*)(Display *, int *, int *))dlsym(lib, "XFixesQueryExtension") : NULL;
    void (*select)(Display *, Window, Atom, unsigned long) = lib ? (void (*)(Display *, Window, Atom, unsigned long))dlsym(lib, "XFixesSelectSelectionInput") : NULL;
    if (!query || !select || !query(dpy, &first, &error)) return;
    select(dpy, mine, a_clipboard, 7);          /* a new owner, or none */
    clip_event = first;                         /* XFixesSelectionNotify */
    __atomic_store_n(&clips, 1, __ATOMIC_RELAXED);
}

/* Whether others can see the window: on the screen, and not wholly behind other windows. */
static int obscured;
static void x_look(void) {
    XWindowAttributes a;
    int x = 0, y = 0;
    Window child;
    if (!XGetWindowAttributes(dpy, target, &a)) return;
    XTranslateCoordinates(dpy, target, a.root, 0, 0, &x, &y, &child);
    floor_uncovered(!obscured && a.map_state == IsViewable && x < WidthOfScreen(a.screen) && y < HeightOfScreen(a.screen) && x + a.width > 0 && y + a.height > 0);
}

static void *x_main(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&x_stop, __ATOMIC_ACQUIRE)) {
        int look = 0;
        x_commands();
        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            if (e.type == clip_event) { __atomic_add_fetch(&clips, 1, __ATOMIC_RELAXED); continue; }
            if (e.xany.window == target) {
                if (e.type == VisibilityNotify) { obscured = e.xvisibility.state == VisibilityFullyObscured; look = 1; }
                look |= e.type == MapNotify || e.type == UnmapNotify || e.type == ConfigureNotify || e.type == ReparentNotify;
            }
            if (e.type == SelectionNotify) on_selection(&e.xselection);
            else if (e.type == SelectionRequest) on_request(&e.xselectionrequest);
            else if (e.type == PropertyNotify) on_property(&e.xproperty);
            else if (e.type == SelectionClear) {
                int which = e.xselectionclear.selection == XA_PRIMARY;
                pthread_mutex_lock(&mu);
                /* taken by another program, unless we took it again since */
                if (!claim[which] && XGetSelectionOwner(dpy, sel_atom(which)) != mine) offer_clear(&own[which]);
                pthread_mutex_unlock(&mu);
            }
        }
        if (look) x_look();
        double now = clock_ms();
        int waiting = 0;
        if (take.active && now > take.due) { take.incr = 0; free(take.p); take.p = NULL; take_done(NULL, 0); }
        waiting |= take.active;
        for (size_t i = 0; i < sizeof sends / sizeof *sends; i++) {
            if (sends[i].p && now > sends[i].due) { free(sends[i].p); memset(&sends[i], 0, sizeof sends[i]); }
            waiting |= sends[i].p != NULL;
        }
        XFlush(dpy);
        if (XPending(dpy)) continue;
        struct pollfd f[2] = { { ConnectionNumber(dpy), POLLIN, 0 }, { cmd[0], POLLIN, 0 } };
        poll(f, 2, waiting ? 250 : -1);
        char b[64];
        if (f[1].revents) while (read(cmd[0], b, sizeof b) == sizeof b) { }
    }
    return NULL;
}

/* What started this window's program is another process, which took a copy that waited. Window managers put a
 * window where whoever started it wants it, and find out by the process. There before the window is shown. */
void desk_started_by(int pid) {
    Display *d = target ? XOpenDisplay(NULL) : NULL;
    if (!d) return;
    long v = pid;
    XChangeProperty(d, target, XInternAtom(d, "_CBANG_STARTED_BY", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&v, 1);
    XCloseDisplay(d);
}

static int x_start(unsigned long window) {
    if (pipe(cmd)) return 0;
    for (int i = 0; i < 2; i++) {
        fcntl(cmd[i], F_SETFD, FD_CLOEXEC);
        fcntl(cmd[i], F_SETFL, fcntl(cmd[i], F_GETFL) | O_NONBLOCK);
    }
    dpy = XOpenDisplay(NULL);
    if (!dpy) return 0;
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
    other_errors = XSetErrorHandler(on_x_error);
    target = window;
    mine = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(dpy, mine, PropertyChangeMask);
    XSelectInput(dpy, target, PropertyChangeMask | VisibilityChangeMask | StructureNotifyMask);        /* each connection has its own say in what it hears */
    a_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    a_targets = XInternAtom(dpy, "TARGETS", False);
    a_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    a_text = XInternAtom(dpy, "TEXT", False);
    a_incr = XInternAtom(dpy, "INCR", False);
    a_answer = XInternAtom(dpy, "CBANG_ANSWER", False);
    x_watch_clipboard();
    x_running = pthread_create(&x_thread, NULL, x_main, NULL) == 0;
    return x_running;
}
#else
void desk_started_by(int pid) { (void)pid; }
#endif

/* ---- macOS ---- */
#ifdef __APPLE__
#define MSG(ret, ...) ((ret (*)(__VA_ARGS__))objc_msgSend)
static dispatch_queue_t queue;

static id pasteboard(void) {
    Class cls = objc_getClass("NSPasteboard");
    const char *test = getenv("CBANG_TEST_PASTEBOARD");         /* test hook: one of this name, and the user's own left alone */
    if (!test) return MSG(id, Class, SEL)(cls, sel_registerName("generalPasteboard"));
    CFStringRef name = CFStringCreateWithCString(NULL, test, kCFStringEncodingUTF8);
    id pb = MSG(id, Class, SEL, CFStringRef)(cls, sel_registerName("pasteboardWithName:"), name);
    CFRelease(name);
    return pb;
}

static uint8_t *mac_read(const char *type, size_t *n) {
    CFDataRef d = mac_paste(pasteboard(), type);
    if (!d) return NULL;
    *n = (size_t)CFDataGetLength(d);
    return *n <= MAX_CLIP ? copy_bytes(CFDataGetBytePtr(d), *n) : NULL;
}

static void mac_write(void) {
    id pb = pasteboard();
    MSG(long, id, SEL)(pb, sel_registerName("clearContents"));
    pthread_mutex_lock(&mu);
    for (int i = 0; i < own[0].n; i++) {
        const Item *it = &own[0].item[i];
        CFStringRef t = mac_uti(it->type);
        CFDataRef d = CFDataCreate(NULL, it->p, (CFIndex)it->n);
        if (t && d) MSG(BOOL, id, SEL, CFDataRef, CFStringRef)(pb, sel_registerName("setData:forType:"), d, t);
        if (d) CFRelease(d);
    }
    offer_clear(&own[0]);       /* the system keeps it now */
    pthread_mutex_unlock(&mu);
}

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
#endif

#ifdef _WIN32
/* ---- Windows ----
 * An owner can take a long time to render what it put on the clipboard.
 * The window and the game must not wait for it. The worker takes ownership
 * of an offer under mu, and holds no locks while talking to Windows. */
static HWND clip_window;
static pthread_t clip_thread;
static pthread_cond_t clip_cv = PTHREAD_COND_INITIALIZER;
static int clip_stop, clip_asked;
static char clip_type[TYPE_LEN];
static ULONGLONG clip_due;
static UINT win_html, win_png;

static int win_open(void) {
    ULONGLONG end = GetTickCount64() + 250;
    while (!OpenClipboard(clip_window)) {
        if (GetTickCount64() >= end) return 0;
        Sleep(5);
    }
    return 1;
}

/* UTF-8 in programs, UTF-16 with CRLF and a terminator for CF_UNICODETEXT. */
static HGLOBAL win_text(const Item *it) {
    const char *s = (const char *)it->p;
    int n = (int)it->n;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, NULL, 0);
    if (n && !count) return NULL;
    int lines = 0;
    for (int i = 0; i < n; i++) if (s[i] == '\n' && (!i || s[i-1] != '\r')) lines++;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (count + lines + 1) * sizeof(wchar_t));
    wchar_t *w = h ? GlobalLock(h) : NULL;
    if (!w) { GlobalFree(h); return NULL; }
    if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, w, count);
    int at = count + lines;
    w[at] = 0;
    for (int i = count; i-- > 0 && at > i + 1; ) {
        w[--at] = w[i];
        if (w[i] == '\n' && (!i || w[i-1] != '\r')) w[--at] = '\r';
    }
    GlobalUnlock(h);
    return h;
}

static uint8_t *win_utf8(const wchar_t *w, size_t size, size_t *len) {
    size_t n = 0;
    while (n < size / sizeof *w && n <= MAX_CLIP && w[n]) n++;
    if (n > MAX_CLIP || n == size / sizeof *w) return NULL;
    int count = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, NULL, 0, NULL, NULL);
    if ((n && !count) || count > (int)MAX_CLIP) return NULL;
    uint8_t *p = malloc(count ? (size_t)count : 1);
    if (!p) return NULL;
    if (count) WideCharToMultiByte(CP_UTF8, 0, w, (int)n, (char *)p, count, NULL, NULL);
    size_t at = 0;
    for (int i = 0; i < count; i++) if (p[i] != '\r' || i+1 == count || p[i+1] != '\n') p[at++] = p[i];
    *len = at;
    return p;
}

/* Native HTML carries byte offsets to the UTF-8 fragment. Other byte
 * strings have a length word since GlobalSize may include padding. */
static HGLOBAL win_pack(const Item *it, UINT *format) {
    if (is_text(it->type)) { *format = CF_UNICODETEXT; return win_text(it); }
    char header[192];
    const char *tail = "";
    int head = 0;
    if (!strcmp(it->type, "text/html")) {
        *format = win_html;
        const char *spec = "Version:1.0\r\nStartHTML:%010d\r\nEndHTML:%010d\r\nStartFragment:%010d\r\nEndFragment:%010d\r\n";
        const char *start = "<html><body><!--StartFragment-->";
        tail = "<!--EndFragment--></body></html>";
        int first = snprintf(header, sizeof header, spec, 0, 0, 0, 0);
        head = first + (int)strlen(start);
        int end = head + (int)it->n;
        snprintf(header, sizeof header, spec, first, end + (int)strlen(tail), head, end);
        strcpy(header + first, start);
    } else if (!strcmp(it->type, "image/png")) *format = win_png;
    else {
        char name[TYPE_LEN + 3];
        snprintf(name, sizeof name, "C! %s", it->type);
        *format = RegisterClipboardFormatA(name);
        uint32_t n = (uint32_t)it->n;
        memcpy(header, &n, sizeof n);
        head = sizeof n;
    }
    if (!*format) return NULL;
    size_t extra = *tail ? strlen(tail) + 1 : 0;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, head + it->n + extra);
    uint8_t *p = h ? GlobalLock(h) : NULL;
    if (!p) { GlobalFree(h); return NULL; }
    memcpy(p, header, head);
    memcpy(p + head, it->p, it->n);
    if (extra) memcpy(p + head + it->n, tail, extra);
    GlobalUnlock(h);
    return h;
}

static void win_write(const Offer *o) {
    HGLOBAL data[MAX_TYPES];
    UINT formats[MAX_TYPES];
    int any = 0;
    for (int i = 0; i < o->n; i++) {
        data[i] = win_pack(&o->item[i], &formats[i]);
        if (data[i]) any = 1;
    }
    if (any && win_open()) {
        if (EmptyClipboard()) for (int i = 0; i < o->n; i++)
            if (data[i] && SetClipboardData(formats[i], data[i])) data[i] = NULL;
        CloseClipboard();
    }
    for (int i = 0; i < o->n; i++) if (data[i]) GlobalFree(data[i]);
}

static uint8_t *win_unpack(UINT format, const uint8_t *p, size_t size, size_t *len) {
    if (format == CF_UNICODETEXT) return win_utf8((const wchar_t *)p, size, len);
    size_t at = 0, n = size;
    if (format == win_html) {
        char header[512];
        size_t bytes = size < sizeof header ? size : sizeof header - 1;
        memcpy(header, p, bytes);
        header[bytes] = 0;
        char *a = strstr(header, "StartFragment:"), *b = strstr(header, "EndFragment:");
        if (!a || !b) return NULL;
        at = strtoul(a + 14, NULL, 10);
        size_t end = strtoul(b + 12, NULL, 10);
        if (end < at || end > size) return NULL;
        n = end - at;
    } else if (format != win_png) {
        uint32_t word;
        if (size < sizeof word) return NULL;
        memcpy(&word, p, sizeof word);
        at = sizeof word;
        n = word;
    }
    if (n > MAX_CLIP || n > size - at) return NULL;
    *len = n;
    return copy_bytes(p + at, n);
}

static uint8_t *win_read(const char *type, size_t *len) {
    if (!win_open()) return NULL;
    Buf list = { 0 };
    uint8_t *p = NULL;
    for (UINT id = 0; (id = EnumClipboardFormats(id)); ) {
        char name[TYPE_LEN + 3];
        const char *t;
        if (id == CF_UNICODETEXT) t = "text/plain";
        else if (id == win_html) t = "text/html";
        else if (id == win_png) t = "image/png";
        else if (GetClipboardFormatNameA(id, name, sizeof name) > 3 && !strncmp(name, "C! ", 3)) t = name + 3;
        else continue;
        if (!*type) { buf_printf(&list, "%s%s", list.n ? "\n" : "", t); continue; }
        if (strcmp(type, t) && !(is_text(type) && is_text(t))) continue;
        HGLOBAL h = GetClipboardData(id);
        size_t size = h ? GlobalSize(h) : 0;
        const uint8_t *src = size && size <= MAX_CLIP * 4 + 1024 ? GlobalLock(h) : NULL;
        if (src) { p = win_unpack(id, src, size, len); GlobalUnlock(h); }
        break;
    }
    CloseClipboard();
    if (!*type) { *len = list.n; return (uint8_t *)list.p; }
    return p;
}

static void *win_clipboard(void *arg) {
    (void)arg;
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!clip_stop && !own[0].n && !clip_asked) pthread_cond_wait(&clip_cv, &mu);
        if (clip_stop && !own[0].n) break;
        Offer out = own[0];
        memset(&own[0], 0, sizeof own[0]);
        char type[TYPE_LEN];
        memcpy(type, clip_type, sizeof type);
        int read = clip_asked && !clip_stop;
        uint32_t no = request_no;
        clip_asked = 0;
        pthread_mutex_unlock(&mu);
        if (out.n) { win_write(&out); offer_clear(&out); }
        if (read) {
            size_t n = 0;
            uint8_t *p = win_read(type, &n);
            if (__atomic_load_n(&clip_stop, __ATOMIC_RELAXED)) free(p);
            else answer(no, p, n);
        }
        pthread_mutex_lock(&mu);
    }
    pthread_mutex_unlock(&mu);
    return NULL;
}

/* Another application's delayed rendering of a clipboard format can
 * outlast our deadline, even while the game is asleep in tick_wait(). */
void desk_poll(void) {
    if (backend != 3) return;
    pthread_mutex_lock(&mu);
    int expired = state == 1 && clip_due && GetTickCount64() >= clip_due;
    if (expired) { state = 3; clip_asked = 0; }
    pthread_mutex_unlock(&mu);
    if (expired) cb_notify();
}
#endif

/* called once the window is open; without one the clipboard stays the program's own */
void desk_start(int kind, unsigned long window) {
    (void)window;
#ifdef _WIN32
    if (kind == 3) {
        clip_window = ULongToHandle(window);
        win_html = RegisterClipboardFormatW(L"HTML Format");
        win_png = RegisterClipboardFormatW(L"PNG");
        if (!pthread_create(&clip_thread, NULL, win_clipboard, NULL)) backend = 3;
    }
#endif
#ifdef CB_X11
    if (kind == 1 && x_start(window)) backend = 1;
#endif
#ifdef __APPLE__
    if (kind == 2) {
        queue = dispatch_queue_create("cbang clipboard", DISPATCH_QUEUE_SERIAL);
        backend = 2;
    }
#endif
    (void)kind;
    /* what the program named before the window was up */
    pthread_mutex_lock(&mu);
#ifdef CB_X11
    for (int w = 0; w < CLIPS && backend == 1; w++) claim[w] = own[w].n > 0;
#endif
    pthread_mutex_unlock(&mu);
#ifdef CB_X11
    if (backend == 1) x_nudge();
#endif
}

/* ---- the clipboard as programs see it ---- */
static int take_type(CbSlice s, char out[TYPE_LEN], int empty_ok) {
    int n = cb_textlen(s);
    if (n >= TYPE_LEN || (!n && !empty_ok)) return 0;
    memcpy(out, s.p, (size_t)n);
    out[n] = 0;
    for (int i = 0; i < n; i++) if (out[i] <= ' ' || out[i] > '~') return 0;
    return 1;
}

static int k_write(CbCtx *c, int32_t which, CbSlice type, CbSlice data, int32_t n) {
    char t[TYPE_LEN];
    if (which < 0 || which >= CLIPS) return CB_E_BOUNDS;
    if (!take_type(type, t, 0)) return CB_E_BADNAME;
    if (n < 0 || (uint32_t)n > data.n) return CB_E_BOUNDS;
    if ((uint32_t)n > MAX_CLIP) return CB_E_TOOBIG;
    Offer *o = &staged[which];
    Item *it = (Item *)offer_find(o, t);
    if (!it && o->n == MAX_TYPES) return CB_E_TOOMANY;
    uint8_t *p = copy_bytes(data.p, (size_t)n);
    if (!p) return CB_E_NOMEM;
    if (it) free(it->p);
    else { it = &o->item[o->n++]; memcpy(it->type, t, sizeof t); }
    it->p = p;
    it->n = (size_t)n;
    c->budget -= n / 64 + 100;
    return 0;
}

/* after each tick: what it wrote becomes one offer, in as many forms as it wrote */
void desk_after_tick(void) {
    for (int w = 0; w < CLIPS; w++) {
        if (!staged[w].n) continue;
        pthread_mutex_lock(&mu);
        offer_clear(&own[w]);
        own[w] = staged[w];
#ifdef _WIN32
        if (backend == 3 && !w) pthread_cond_signal(&clip_cv);
#endif
#ifdef CB_X11
        claim[w] = 1;
#endif
        pthread_mutex_unlock(&mu);
        memset(&staged[w], 0, sizeof staged[w]);
        if (!backend && w == 0) __atomic_add_fetch(&clips, 1, __ATOMIC_RELAXED);
#ifdef CB_X11
        if (backend == 1) x_nudge();
#endif
#ifdef __APPLE__
        if (backend == 2 && w == 0)
            dispatch_async(queue, ^{ void *pool = objc_autoreleasePoolPush(); mac_write(); objc_autoreleasePoolPop(pool); });
#endif
    }
}

static int k_request(CbCtx *c, int32_t which, CbSlice type) {
    if (!allowed) return CB_E_NOTALLOWED;
    char t[TYPE_LEN];
    if (which < 0 || which >= CLIPS) return CB_E_BOUNDS;
    if (!take_type(type, t, 1)) return CB_E_BADNAME;
    c->budget -= 1000;
    pthread_mutex_lock(&mu);
    if (state == 1) { pthread_mutex_unlock(&mu); return CB_E_BUSY; }
    state = 1;
    uint32_t no = ++request_no;
    free(got);
    got = NULL;
    got_n = 0;
#ifdef _WIN32
    clip_due = 0;
    if (backend == 3 && which == 0) {
        memcpy(clip_type, t, sizeof t);
        clip_due = GetTickCount64() + ANSWER_MS;
        clip_asked = 1;
        pthread_cond_signal(&clip_cv);
        pthread_mutex_unlock(&mu);
        return 0;
    }
#endif
#ifdef CB_X11
    if (backend == 1) {
        want.asked = 1;
        want.which = which;
        want.no = no;
        memcpy(want.type, t, sizeof t);
    }
#endif
    pthread_mutex_unlock(&mu);
#ifdef CB_X11
    if (backend == 1) { x_nudge(); return 0; }
#endif
#ifdef __APPLE__
    if (backend == 2 && which == 0) {
        char *name = xstrdup(t);
        dispatch_async(queue, ^{
            void *pool = objc_autoreleasePoolPush();
            size_t n = 0;
            uint8_t *p = mac_read(name, &n);
            objc_autoreleasePoolPop(pool);
            free(name);
            answer(no, p, n);
        });
        return 0;
    }
#endif
    if (!answer_own(which, t, no)) answer(no, NULL, 0);
    return 0;
}

static int32_t k_state(CbCtx *c) {
    (void)c;
#ifdef _WIN32
    desk_poll();
#endif
    pthread_mutex_lock(&mu);
    int s = state;
    pthread_mutex_unlock(&mu);
    return s;
}

/* A number that is another one whenever the clipboard was changed, by anybody. */
static int32_t k_version(CbCtx *c) {
    c->budget -= 100;
#ifdef _WIN32
    if (backend == 3) return (int32_t)GetClipboardSequenceNumber();
#endif
#ifdef __APPLE__
    if (backend == 2) {
        void *pool = objc_autoreleasePoolPush();
        long n = MSG(long, id, SEL)(pasteboard(), sel_registerName("changeCount"));
        objc_autoreleasePoolPop(pool);
        return (int32_t)n;
    }
#endif
    return __atomic_load_n(&clips, __ATOMIC_RELAXED);
}

static int32_t k_size(CbCtx *c) {
    (void)c;
    pthread_mutex_lock(&mu);
    size_t n = state == 2 ? got_n : 0;
    pthread_mutex_unlock(&mu);
    return (int32_t)n;
}

static int32_t k_read(CbCtx *c, int32_t at, CbSlice dst) {
    size_t n = 0;
    pthread_mutex_lock(&mu);
    if (state == 2 && at >= 0 && (size_t)at < got_n) {
        n = got_n - (size_t)at;
        if (n > dst.n) n = dst.n;
        memcpy(dst.p, got + at, n);
    }
    pthread_mutex_unlock(&mu);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    c->budget -= (int64_t)dst.n / 64 + 1;
    return (int32_t)n;
}

/* ---- properties as programs see them ---- */
static void prop_changed(void) {
#ifdef CB_X11
    if (backend == 1) x_nudge();
#endif
}

/* callers hold mu */
static Prop *prop_named(const char *name) {
    int before = nprops;
    Prop *p = prop_find(name, 1);
    if (p && nprops > before) p->dirty = 2;
    return p;
}

static int r_set(CbCtx *c, CbSlice name, CbSlice text) {
    char key[64];
    if (!prop_name(name, key)) return CB_E_BADNAME;
    int n = cb_textlen(text);
    if (n > PROP_TEXT) return CB_E_TOOBIG;
    char *t = malloc((size_t)n + 1);
    if (!t) return CB_E_NOMEM;
    memcpy(t, text.p, (size_t)n);
    t[n] = 0;
    c->budget -= n / 64 + 100;
    pthread_mutex_lock(&mu);
    Prop *p = prop_find(key, 1);
    if (p) {
        if (strcmp(p->text, t) || p->dirty == 2) p->dirty = 1;
        char *old = p->text;
        p->text = t;
        t = old;
    }
    pthread_mutex_unlock(&mu);
    free(t);
    if (!p) return CB_E_TOOMANY;
    prop_changed();
    return 0;
}

static int32_t r_read(CbCtx *c, CbSlice name, CbSlice dst) {
    char key[64];
    size_t n = 0;
    if (prop_name(name, key)) {
        pthread_mutex_lock(&mu);
        Prop *p = prop_named(key);
        if (p) {
            n = strlen(p->text);
            if (n > dst.n) n = dst.n;
            memcpy(dst.p, p->text, n);
        }
        int fresh = p && p->dirty == 2;
        pthread_mutex_unlock(&mu);
        if (fresh) prop_changed();
    }
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    c->budget -= (int64_t)n / 64 + 1;
    return (int32_t)n;
}

static int32_t r_version(CbCtx *c, CbSlice name) {
    (void)c;
    char key[64];
    if (!prop_name(name, key)) return 0;
    pthread_mutex_lock(&mu);
    Prop *p = prop_named(key);
    int v = p ? p->version : 0, fresh = p && p->dirty == 2;
    pthread_mutex_unlock(&mu);
    if (fresh) prop_changed();
    return v;
}

/* `cbang prop DIR NAME [TEXT]`: from outside, as another program would */
void desk_prop(char *arg, Buf *reply) {
    char *text = arg ? strchr(arg, ' ') : NULL, key[64];
    if (text) *text++ = 0;
    CbSlice name = { arg, arg ? (uint32_t)strlen(arg) : 0 };
    if (!arg || !prop_name(name, key)) { buf_puts(reply, "failed: not a property a program can have\n"); return; }
    pthread_mutex_lock(&mu);
    Prop *p = prop_find(key, text != NULL);
    if (!text) buf_printf(reply, "%s\n", p ? p->text : "");
    else if (!p) buf_puts(reply, "failed: too many properties\n");
    else {
        if (prop_outside(p, text, strlen(text))) p->dirty = 1;
        buf_puts(reply, "ok\n");
    }
    pthread_mutex_unlock(&mu);
    if (text) { prop_changed(); cb_notify(); }
}

/* for a handover to another holder (upgrade.h): the i-th property's version, or -1 past the last */
int desk_prop_at(int i, const char **name, const char **text) {
    if (i >= nprops) return -1;
    *name = props[i].name;
    *text = props[i].text;
    return props[i].version;
}

void desk_prop_put(const char *name, const char *text, int version) {
    pthread_mutex_lock(&mu);
    Prop *p = prop_find(name, 1);
    if (p) {
        free(p->text);
        p->text = xstrdup(text);
        p->version = version;
        p->dirty = 1;
    }
    pthread_mutex_unlock(&mu);
    prop_changed();
}

/* ---- arguments ---- */
static char **args;
static int nargs;

void desk_args(int n, char **v) { nargs = n; args = v; }
int desk_arg_count(void) { return nargs; }
const char *desk_arg(int i) { return args[i]; }

static int32_t a_count(CbCtx *c) { (void)c; return nargs; }

static int a_read(CbCtx *c, int32_t i, CbSlice dst, int32_t *out) {
    if (i < 0 || i >= nargs) return CB_E_BOUNDS;
    size_t n = strlen(args[i]);
    if (n > dst.n) return CB_E_TOOBIG;
    memcpy(dst.p, args[i], n);
    if (n < dst.n) memset((uint8_t *)dst.p + n, 0, dst.n - n);
    c->budget -= (int64_t)n / 64 + 1;
    *out = (int32_t)n;
    return 0;
}

/* the program starts again: its requests and properties go, and what it copied stays for others to paste */
void desk_restart(void) {
    pthread_mutex_lock(&mu);
#ifdef _WIN32
    clip_asked = 0;
#endif
    request_no++;
    state = 0;
    free(got);
    got = NULL;
    got_n = 0;
    for (int i = 0; i < nprops; i++) {
        if (*props[i].text) props[i].dirty = 1;
        props[i].text[0] = 0;
        props[i].version = 0;
    }
    pthread_mutex_unlock(&mu);
    for (int w = 0; w < CLIPS; w++) offer_clear(&staged[w]);
    prop_changed();
}

void desk_shutdown(void) {
#ifdef _WIN32
    if (backend == 3) {
        pthread_mutex_lock(&mu);
        __atomic_store_n(&clip_stop, 1, __ATOMIC_RELAXED);
        pthread_cond_signal(&clip_cv);
        pthread_mutex_unlock(&mu);
        floor_win_join(clip_thread, 1000);
    }
#endif
#ifdef CB_X11
    if (x_running) {
        __atomic_store_n(&x_stop, 1, __ATOMIC_RELEASE);
        x_nudge();
        pthread_join(x_thread, NULL);
        x_running = 0;
        XDestroyWindow(dpy, mine);
        XCloseDisplay(dpy);
    }
#endif
#ifdef __APPLE__
    if (backend == 2) dispatch_sync(queue, ^{ });       /* a copy made in the last tick still counts */
#endif
    backend = 0;
}

void desk_fill_host(CbHost *h) {
    h->clip_write = k_write;
    h->clip_request = k_request;
    h->clip_version = k_version;
    h->clip_state = k_state;
    h->clip_size = k_size;
    h->clip_read = k_read;
    h->prop_set = r_set;
    h->prop_read = r_read;
    h->prop_version = r_version;
    h->arg_count = a_count;
    h->arg_read = a_read;
}
