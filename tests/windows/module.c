#include "rt.h"
#include <windows.h>
#include <assert.h>

typedef struct { uint8_t mark; int64_t at; double value; int32_t index; float y, x, angle, slope, wave; } Sample;

static int64_t frame(CbCtx *c) { (void)c; return 0x123456789abcdef0LL; }

static int read_at(CbCtx *c, CbSlice path, int64_t at, CbSlice data, int32_t *out) {
    assert(path.n == 4 && !memcmp(path.p, "test", 4));
    assert(at == frame(c) && data.n == 12);
    memcpy(data.p, "ab\0ababab\0ab", 12);
    *out = 12;
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    HMODULE dll = LoadLibraryA(argv[1]);
    assert(dll && !GetProcAddress(dll, "fn_tick"));
    const CbModule *(*module)(void) = (void *)GetProcAddress(dll, "cbang_module");
    int (*warm)(CbCtx *) = (void *)GetProcAddress(dll, "cbang_prewarm_v1");
    int (*restore)(CbCtx *, uint8_t *) = (void *)GetProcAddress(dll, "cbang_restore_v1");
    assert(module && warm && restore);
    const CbModule *m = module();
    const CbType *state = &m->types[m->state_type];
    assert(state->nfields == 1 && state->size == sizeof(Sample));
    const CbType *sample = &m->types[state->fields[0].ref];
    assert(sample->nfields == 9 && sample->fields[1].offset == offsetof(Sample, at));
    CbHost host = { .frame_us = frame, .disk_read = read_at };
    Sample s = { 0 };
    CbCtx ctx = { .budget = 10000, .host = &host, .state = &s };
    assert(!warm(&ctx) && !m->init(&ctx) && !m->tick(&ctx));
    assert(s.mark == 42 && s.at == frame(&ctx) && s.value == 1.25 && s.index == 7);
    /* x86-64 glibc 2.39 results. Pass the arguments through the live
     * state so the compiler cannot substitute its own constant folds. */
    s.y = cb_bits_float(0x3fb7921b);
    s.x = cb_bits_float(0x3fad7c72);
    assert(!m->tick(&ctx) && cb_float_bits(s.angle) == 0x3f504a57);
    s.x = 1;
    s.y = -0.47f;
    assert(!m->tick(&ctx) && (uint32_t)cb_float_bits(s.slope) == 0xbf020a0e);
    s.y = 0.6875f;
    assert(!m->tick(&ctx) && cb_float_bits(s.angle) == 0x3f1a2f81 && cb_float_bits(s.slope) == 0x3f52365a);
    s.x = -1;
    s.y = 0x1p25f;
    assert(!m->tick(&ctx) && cb_float_bits(s.angle) == 0x3fc90fda);
    s.y = cb_bits_float(1118071159);
    assert(!m->tick(&ctx) && cb_float_bits(s.wave) == 1056978817);
    s.y = cb_bits_float(1197742249);
    assert(!m->tick(&ctx) && cb_float_bits(s.wave) == 1039810228);
    s.x = s.y = -0.0f;
    assert(!m->tick(&ctx) && (uint32_t)cb_float_bits(s.angle) == 0xc0490fdb && signbit(s.slope) && signbit(s.wave));
    uint8_t done = 0;
    assert(!restore(&ctx, &done) && done == 1);
    FreeLibrary(dll);
    return 0;
}
