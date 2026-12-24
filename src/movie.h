/* Included by gpu_metal.m. Only the game thread submits frames. The writer
 * supplies one empty texture at a time and owns all file and codec work.
 * A late encoder costs a video frame, never a tick or a sound callback. */
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CVMetalTextureCache.h>
#include <stdatomic.h>

static dispatch_queue_t movie_queue;
static dispatch_group_t movie_pending, movie_lifetime;
static atomic_bool movie_busy, movie_active, movie_ready;
static uint64_t movie_start_ns, movie_next;
static _Atomic uint64_t movie_badge_ns;
static ShotReply start_reply;
static int start_fd;
static char *start_file;
static AVAssetWriter *writer;
static AVAssetWriterInput *video_input, *audio_input;
static AVAssetWriterInputPixelBufferAdaptor *adaptor;
static CVMetalTextureCacheRef movie_cache;
static CVMetalTextureRef movie_texture;
static CVPixelBufferRef movie_pixels;
static CMAudioFormatDescriptionRef audio_format;
static int64_t audio_cursor;
static int movie_w, movie_h, movie_frames;
static const int movie_rate = 60;

static uint64_t movie_now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

/* The display and the movie share a full-screen pass. Only the display
 * gets this 62 x 15 pixel badge. Both insets are relative to the game viewport.
 * Pack a 5 x 7 font into rows so the fragment shader just tests a bit. */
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

static void movie_started(int failed) {
    if (!start_reply) return;
    start_reply(start_fd, start_file, failed);
    start_reply = NULL;
    free(start_file);
    start_file = NULL;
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

static int movie_pcm(const float *samples, uint32_t frames) {
    size_t bytes = frames * 2 * sizeof(float);
    CMBlockBufferRef data = NULL;
    CMSampleBufferRef audio = NULL;
    if (CMBlockBufferCreateWithMemoryBlock(NULL, NULL, bytes, NULL, NULL, 0, bytes, 0, &data)) return 0;
    int ok = 0;
    if (!CMBlockBufferReplaceDataBytes(samples, data, 0, bytes) &&
        !CMAudioSampleBufferCreateReadyWithPacketDescriptions(NULL, data, audio_format,
            frames, CMTimeMake(audio_cursor, 48000), NULL, &audio)) {
        ok = [audio_input appendSampleBuffer:audio];
        CFRelease(audio);
    }
    CFRelease(data);
    if (ok) audio_cursor += frames;
    return ok;
}

/* AAC joins consecutive PCM buffers even across timestamp jumps. Supply
 * real silence for gaps (menus before the sound device opens, late device
 * callbacks, a full ring) so sound after a gap stays with its picture. */
static int movie_silence(int64_t until) {
    static const float zero[4096 * 2];
    while (audio_cursor < until) {
        if (!audio_input.readyForMoreMediaData ||
            !movie_pcm(zero, MIN(4096, until - audio_cursor))) return 0;
    }
    return 1;
}

static void movie_sound(uint64_t now, int final) {
    unsigned end = sound_in;
    const int slack = 960; /* absorb 20 ms of callback jitter */
    while (sound_out != end && audio_input.readyForMoreMediaData) {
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

static void movie_drop_target(void) {
    if (movie_texture) CFRelease(movie_texture);
    if (movie_pixels) CFRelease(movie_pixels);
    movie_texture = NULL; movie_pixels = NULL;
}

static int movie_target(void) {
    return adaptor.pixelBufferPool &&
        !CVPixelBufferPoolCreatePixelBuffer(NULL, adaptor.pixelBufferPool, &movie_pixels) &&
        !CVMetalTextureCacheCreateTextureFromImage(NULL, movie_cache, movie_pixels, NULL,
            MTLPixelFormatBGRA8Unorm, movie_w, movie_h, 0, &movie_texture) &&
        CVMetalTextureGetTexture(movie_texture) != nil;
}

static void movie_close(void) {
    movie_drop_target();
    if (movie_cache) CFRelease(movie_cache);
    if (audio_format) CFRelease(audio_format);
    movie_cache = NULL; audio_format = NULL;
    [adaptor release]; adaptor = nil;
    [writer release]; writer = nil;
    video_input = nil; audio_input = nil;
    movie_busy = 0;
    dispatch_group_leave(movie_lifetime);
}

static int movie_open(NSString *path, int w, int h) {
    /* Keep the original aspect ratio, within 1920x1200 (or portrait).
     * The encoder wants even dimensions. Keep these fixed across resizes. */
    double scale = fmin(1, fmin(1920.0 / MAX(w,h), 1200.0 / MIN(w,h)));
    movie_w = MAX(16, (int)round(w * scale * .5) * 2);
    movie_h = MAX(16, (int)round(h * scale * .5) * 2);
    NSError *error = nil;
    writer = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:path] fileType:AVFileTypeMPEG4 error:&error];
    if (!writer) { NSLog(@"cbang: %@",error); return 0; }
    NSDictionary *video = @{AVVideoCodecKey:AVVideoCodecTypeH264, AVVideoWidthKey:@(movie_w),
        AVVideoHeightKey:@(movie_h), AVVideoCompressionPropertiesKey:@{
            AVVideoAverageBitRateKey:@(MAX(1000000, movie_w * movie_h * 6)),
            AVVideoExpectedSourceFrameRateKey:@(movie_rate), AVVideoMaxKeyFrameIntervalKey:@(movie_rate * 2),
            AVVideoAllowFrameReorderingKey:@NO }};
    video_input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:video];
    video_input.expectsMediaDataInRealTime = YES;
    adaptor = [[AVAssetWriterInputPixelBufferAdaptor alloc] initWithAssetWriterInput:video_input
        sourcePixelBufferAttributes:@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),
        (id)kCVPixelBufferWidthKey:@(movie_w), (id)kCVPixelBufferHeightKey:@(movie_h),
        (id)kCVPixelBufferMetalCompatibilityKey:@YES, (id)kCVPixelBufferIOSurfacePropertiesKey:@{}}];
    AudioStreamBasicDescription pcm = {48000, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked,
        8, 1, 8, 2, 32, 0};
    if (CMAudioFormatDescriptionCreate(NULL, &pcm, 0, NULL, 0, NULL, NULL, &audio_format)) return 0;
    audio_input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:@{
        AVFormatIDKey:@(kAudioFormatMPEG4AAC), AVSampleRateKey:@48000, AVNumberOfChannelsKey:@2,
        AVEncoderBitRateKey:@160000 } sourceFormatHint:audio_format];
    audio_input.expectsMediaDataInRealTime = YES;
    if (![writer canAddInput:video_input] || ![writer canAddInput:audio_input]) return 0;
    [writer addInput:video_input]; [writer addInput:audio_input];
    if (CVMetalTextureCacheCreate(NULL, NULL, dev, NULL, &movie_cache) || ![writer startWriting]) return 0;
    [writer startSessionAtSourceTime:kCMTimeZero];
    return movie_target();
}

void movie_start(const char *path, int fd, ShotReply reply) {
    if (!surface_ok || !front_ready || !*path || atomic_exchange(&movie_busy, 1)) {
        reply(fd, path, 1); return;
    }
    if (!movie_queue) {
        movie_queue = dispatch_queue_create("cbang.record", DISPATCH_QUEUE_SERIAL);
        movie_pending = dispatch_group_create();
        movie_lifetime = dispatch_group_create();
    }
    dispatch_group_enter(movie_lifetime);
    int w = canvas_w, h = canvas_h;
    char *file = xstrdup(path);
    dispatch_async(movie_queue, ^{
        @autoreleasepool {
            NSString *name = [NSString stringWithUTF8String:file];
            int ok = name && !file_exists(file) && movie_open(name, w, h);
            if (ok) {
                /* Hold the start acknowledgement until a complete frame is
                 * in the file, even when stop follows the first press at once. */
                start_reply = reply; start_fd = fd; start_file = file;
                movie_frames = 0; audio_cursor = 0; sound_out = sound_in;
                movie_start_ns = movie_now(); movie_next = 0;
                movie_ready = 1;
                movie_active = 1;
            } else {
                if (writer.error) NSLog(@"cbang: %@", writer.error);
                if (writer.status == AVAssetWriterStatusWriting) [writer cancelWriting];
                movie_close();
                reply(fd, file, 1);
                free(file);
            }
        }
    });
}

/* Called between ticks, including while paused. A static canvas must
 * record too, and the CLI must never need a manual step to get its reply. */
void movie_poll(void) {
    if (!movie_active) return;
    if (!movie_badge_ns && movie_now() - movie_start_ns > 3 * NSEC_PER_SEC) {
        movie_stop(-1, NULL);
        return;
    }
    if (!movie_ready || !front_ready || !front) return;
    /* Choose the first complete picture in each 60 Hz slot. If frames
     * are missed the preceding picture holds for their full duration. */
    uint64_t slot = (movie_now() - movie_start_ns) * movie_rate / NSEC_PER_SEC;
    if (slot < movie_next) return;
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = CVMetalTextureGetTexture(movie_texture);
        d.colorAttachments[0].loadAction = MTLLoadActionClear;
        d.colorAttachments[0].clearColor = MTLClearColorMake(0,0,0,1);
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> rp = [cb renderCommandEncoderWithDescriptor:d];
        if (!rp) return;
        double scale = fmin((double)movie_w/canvas_w, (double)movie_h/canvas_h);
        double w = canvas_w * scale, h = canvas_h * scale;
        [rp setViewport:(MTLViewport){(movie_w-w)*.5,(movie_h-h)*.5,w,h,0,1}];
        [rp setRenderPipelineState:presenter_pipe];
        MovieBadge hidden = {0};
        [rp setFragmentBytes:&hidden length:sizeof hidden atIndex:0];
        [rp setFragmentTexture:front atIndex:0];
        [rp setFragmentSamplerState:linear atIndex:0];
        [rp drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [rp endEncoding];
        movie_ready = 0;
        movie_next = slot + 1;
        dispatch_group_enter(movie_pending);
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
            dispatch_async(movie_queue, ^{
                @autoreleasepool {
                    movie_sound(movie_now(), 0);
                    if (done.status == MTLCommandBufferStatusCompleted && video_input.readyForMoreMediaData) {
                        CMTime pts = CMTimeMake(movie_frames ? slot : 0, movie_rate);
                        if ([adaptor appendPixelBuffer:movie_pixels withPresentationTime:pts] && ++movie_frames == 1) {
                            movie_badge_ns = movie_start_ns;
                            movie_started(0);
                        }
                        movie_drop_target();
                        if (!movie_target()) NSLog(@"cbang: no video buffer, %@", writer.error);
                    }
                    movie_ready = movie_texture && CVMetalTextureGetTexture(movie_texture) &&
                                  writer.status == AVAssetWriterStatusWriting;
                    dispatch_group_leave(movie_pending);
                }
            });
        }];
        [cb commit];
    }
}

int movie_recording(void) { return movie_active; }

void movie_stop(int fd, ShotReply reply) {
    if (!atomic_exchange(&movie_active, 0)) {
        if (reply) reply(fd, "recording (none active)", 1);
        return;
    }
    uint64_t end = movie_now();
    dispatch_group_notify(movie_pending, movie_queue, ^{
        @autoreleasepool {
            movie_badge_ns = 0;
            movie_sound(end, 1);
            if (movie_frames && writer.status == AVAssetWriterStatusWriting) {
                [writer endSessionAtSourceTime:CMTimeMake(end - movie_start_ns, NSEC_PER_SEC)];
                [video_input markAsFinished]; [audio_input markAsFinished];
                dispatch_semaphore_t finished = dispatch_semaphore_create(0);
                [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(finished); }];
                dispatch_semaphore_wait(finished, DISPATCH_TIME_FOREVER);
                dispatch_release(finished);
            } else if (writer.status == AVAssetWriterStatusWriting) [writer cancelWriting];
            int failed = writer.status != AVAssetWriterStatusCompleted;
            if (failed) NSLog(@"cbang: recording failed: %@", writer.error);
            NSString *name = [[writer.outputURL.path copy] autorelease];
            movie_started(1);
            movie_close();
            if (reply) reply(fd, name.fileSystemRepresentation, failed);
        }
    });
}

void movie_shutdown(void) {
    if (!movie_queue) return;
    dispatch_sync(movie_queue, ^{});
    movie_stop(-1, NULL);
    dispatch_group_wait(movie_lifetime, DISPATCH_TIME_FOREVER);
}
