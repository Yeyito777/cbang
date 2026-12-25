/* Included by gpu_metal.m. Only the game thread submits frames. The writer
 * supplies one empty texture at a time and owns all file and codec work.
 * A late encoder costs a video frame, never a tick or a sound callback. */
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CVMetalTextureCache.h>
#include <stdatomic.h>

static dispatch_queue_t movie_queue;
static dispatch_group_t movie_pending, movie_lifetime;
static atomic_bool movie_busy, movie_ready;
static uint64_t movie_next;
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
static int movie_frames;
static uint64_t movie_now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

#include "movie_common.h"

static int movie_audio_ready(void) { return audio_input.readyForMoreMediaData; }

static void movie_started(int failed) {
    if (!start_reply) return;
    start_reply(start_fd, start_file, failed);
    start_reply = NULL;
    free(start_file);
    start_file = NULL;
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
    movie_size(w, h);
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
