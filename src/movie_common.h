/* Shared by the Metal and Vulkan recorders. Only the writer thread
 * consumes sound. The presenter reads the badge timestamp independently. */
static atomic_bool movie_active;
static uint64_t movie_start_ns;
static int movie_w, movie_h;
static _Atomic uint64_t movie_badge_ns;
static int64_t audio_cursor;
static const int movie_rate = 60;

static void movie_size(int w, int h) {
    /* Keep the original aspect ratio, within 1920x1200 (or portrait).
     * The encoder wants even dimensions. Keep these fixed across resizes. */
    double scale = fmin(1, fmin(1920.0 / MAX(w,h), 1200.0 / MIN(w,h)));
    movie_w = MAX(16, (int)round(w * scale * .5) * 2);
    movie_h = MAX(16, (int)round(h * scale * .5) * 2);
}

/* Only the display gets this 62 x 15 pixel badge. Both insets are relative to the game viewport.
 * Pack a 5 x 7 font into rows for the Metal fragment shader and Vulkan overlay. */
typedef struct {
    float left, top, scale, light;
    uint32_t rows[7][2];
} MovieBadge;

static MovieBadge movie_badge(int ww, int wh, double vw, double vh) {
    MovieBadge b = {0};
    uint64_t start = movie_badge_ns;
    if (!start) return b;
    uint64_t ms = (movie_now() - start) / 1000000;
    unsigned sec = ms / 1000;
    int scale = MAX(1, MIN((int)vw / 128, (int)vh / 400 + 1));
    int inset = MIN((int)vh / 8, 10 * scale);
    b.left = floor((ww + vw) * .5) - 62 * scale - inset;
    b.top = floor((wh - vh) * .5) + inset;
    b.scale = scale;
    b.light = .84 + .16*cos(ms * .0062831853);
    static const uint8_t glyph[][7] = {
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14}, {30,17,17,30,20,18,17}, {31,16,16,30,16,16,31},
        {15,16,16,16,16,16,15}, {0,0,4,0,4,0,0}
    };
    unsigned text[] = {10,11,12,sec / 600 % 10,sec / 60 % 10,13,sec / 10 % 6,sec % 10};
    for (int i = 0; i < 8; i++) {
        int x = 12 + i*6 + (i >= 3 ? 2 : 0) - (i >= 5 ? 1 : 0) - (i >= 6 ? 1 : 0);
        for (int y = 0; y < 7; y++)
            for (int j = 0; j < 5; j++)
                if (glyph[text[i]][y] & (16 >> j)) b.rows[y][(x+j)/32] |= 1u << ((x+j)%32);
    }
    return b;
}

/* The device takes some hundred stereo frames at a time, including silence. Copy only
 * into free slots. The audio thread never allocates or waits for a lock. */
enum { AUDIO_SLOTS = 128, AUDIO_FRAMES = 512 };
typedef struct { uint64_t time; uint32_t frames; float samples[AUDIO_FRAMES*2]; } MovieSound;
static MovieSound sounds[AUDIO_SLOTS];
static atomic_uint sound_in, sound_out;

void movie_audio(const float *samples, uint32_t frames) {
    if (!movie_active) return;
    uint64_t time = movie_now();
    while (frames) {
        unsigned i = sound_in;
        if (i - sound_out >= AUDIO_SLOTS) return;
        MovieSound *s = &sounds[i % AUDIO_SLOTS];
        s->time = time;
        s->frames = MIN(frames, AUDIO_FRAMES);
        memcpy(s->samples, samples, s->frames * 2 * sizeof(float));
        samples += s->frames * 2;
        frames -= s->frames;
        time += s->frames * NSEC_PER_SEC / 48000;
        sound_in = i + 1;
    }
}

static int movie_pcm(const float *samples, uint32_t frames);
static int movie_audio_ready(void);

/* AAC joins consecutive PCM buffers even across timestamp jumps. Supply
 * real silence for gaps (menus before the sound device opens, late device
 * callbacks, a full ring) so sound after a gap stays with its picture. */
static int movie_silence(int64_t until) {
    static const float zero[4096 * 2];
    while (audio_cursor < until) {
        if (!movie_audio_ready() ||
            !movie_pcm(zero, MIN(4096, until - audio_cursor))) return 0;
    }
    return 1;
}

static void movie_sound(uint64_t now, int final) {
    unsigned end = sound_in;
    const int slack = 960; /* absorb 20 ms of callback jitter */
    while (sound_out != end && movie_audio_ready()) {
        MovieSound *s = &sounds[sound_out % AUDIO_SLOTS];
        if (s->time < movie_start_ns) { sound_out++; continue; }
        int64_t pos = (s->time - movie_start_ns) * 48000 / NSEC_PER_SEC;
        if (pos > audio_cursor + slack && !movie_silence(pos)) return;
        if (pos + slack >= audio_cursor && !movie_pcm(s->samples, s->frames)) return;
        sound_out++;
    }
    if (sound_out == end) {
        int64_t target = (now - movie_start_ns) * 48000 / NSEC_PER_SEC;
        movie_silence(final ? target : target - slack);
    }
}
