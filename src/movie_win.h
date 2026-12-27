/* Media Foundation on the Vulkan recorder thread. No codec is required to
 * launch a game. Even the sink writer is loaded only for a recording. */
#define COBJMACROS
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#define MOVIE_MF_FUNCTIONS(X) X(MFStartup) X(MFShutdown) X(MFCreateFile) X(MFCreateAttributes) \
    X(MFCreateMediaType) X(MFCreateSample) X(MFCreateMemoryBuffer)
static struct {
#define DECLARE(f) __typeof__(&f) f;
    MOVIE_MF_FUNCTIONS(DECLARE)
    DECLARE(MFCreateSinkWriterFromURL)
#undef DECLARE
    IMFSinkWriter *writer;
    DWORD video, audio;
    int failed;
} mf;

static int movie_load(HMODULE plat, HMODULE rw) {
    if (!plat || !rw) return 0;
#define GET(f) if (!(mf.f = (__typeof__(mf.f))(void *)GetProcAddress(plat, #f))) return 0;
    MOVIE_MF_FUNCTIONS(GET)
#undef GET
    mf.MFCreateSinkWriterFromURL = (__typeof__(mf.MFCreateSinkWriterFromURL))(void *)GetProcAddress(rw, "MFCreateSinkWriterFromURL");
    return mf.MFCreateSinkWriterFromURL != NULL;
}
#undef MOVIE_MF_FUNCTIONS

#define MF_TRY(call) do { HRESULT result = (call); if (FAILED(result)) { \
    fprintf(stderr, "cbang: recording: %.*s failed (0x%08lx)\n", (int)strcspn(#call, "("), #call, (unsigned long)result); goto done; } } while (0)

/* Both the software encoder and hardware transforms can take NV12. Give
 * the writer its exact format so it need not negotiate a colour converter. */
static int movie_type(int video, int output) {
    IMFMediaType *type = NULL;
    int ok = 0;
    DWORD *index = video ? &mf.video : &mf.audio;
    MF_TRY(mf.MFCreateMediaType(&type));
    if (video) {
        MF_TRY(IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video));
        MF_TRY(IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, output ? &MFVideoFormat_H264 : &MFVideoFormat_NV12));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
        MF_TRY(IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, ((UINT64)movie_w << 32) | movie_h));
        MF_TRY(IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, ((UINT64)movie_rate << 32) | 1));
        MF_TRY(IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
        if (output) {
            MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AVG_BITRATE, MAX(1000000, movie_w * movie_h * 6)));
        } else {
            MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_DEFAULT_STRIDE, movie_w));
        }
    } else {
        MF_TRY(IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio));
        MF_TRY(IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, output ? &MFAudioFormat_AAC : &MFAudioFormat_PCM));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, 2));
        MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, output ? 20000 : 48000 * 4));
        if (!output) MF_TRY(IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
    }
    if (output) MF_TRY(IMFSinkWriter_AddStream(mf.writer, type, index));
    else MF_TRY(IMFSinkWriter_SetInputMediaType(mf.writer, *index, type, NULL));
    ok = 1;
done:
    if (type) IMFMediaType_Release(type);
    return ok;
}

/* Top-down RGBA to studio-range BT.709. Average chroma across each 2x2
 * block. movie_size always gives both dimensions an even number of pixels. */
static BYTE movie_luma(const BYTE *p) {
    return 16 + ((47*p[0] + 157*p[1] + 16*p[2] + 128) >> 8);
}

static void movie_nv12(BYTE *dst, const BYTE *src) {
    const int bias = 128 * 1024 + 512;  /* neutral chroma, rounded to nearest */
    BYTE *uv = dst + movie_w * movie_h;
    for (int y = 0; y < movie_h; y += 2) {
        const BYTE *a = src + y * movie_w * 4, *b = a + movie_w * 4;
        BYTE *luma = dst + y * movie_w;
        for (int x = 0; x < movie_w; x += 2, a += 8, b += 8) {
            luma[x] = movie_luma(a);
            luma[x+1] = movie_luma(a+4);
            luma[x+movie_w] = movie_luma(b);
            luma[x+movie_w+1] = movie_luma(b+4);
            int r = a[0] + a[4] + b[0] + b[4], g = a[1] + a[5] + b[1] + b[5], blue = a[2] + a[6] + b[2] + b[6];
            *uv++ = (bias - 26*r - 86*g + 112*blue) >> 10;
            *uv++ = (bias + 112*r - 102*g - 10*blue) >> 10;
        }
    }
}

/* The writer can retain the sample. Never hand it the mapped GPU buffer or
 * the sound ring. Timestamps and durations are in units of 100 ns. */
static int movie_sample(const float *pcm, uint32_t frames, int64_t at) {
    DWORD bytes = pcm ? frames * 4 : (DWORD)movie_w * movie_h * 3 / 2;
    int rate = pcm ? 48000 : movie_rate;
    LONGLONG time = at * 10000000 / rate, end = (at + frames) * 10000000 / rate;
    IMFSample *sample = NULL;
    IMFMediaBuffer *buf = NULL;
    BYTE *data;
    int ok = 0;
    MF_TRY(mf.MFCreateMemoryBuffer(bytes, &buf));
    MF_TRY(IMFMediaBuffer_Lock(buf, &data, NULL, NULL));
    if (!pcm) movie_nv12(data, movie.pixels.map);
    else for (uint32_t i = 0; i < frames * 2; i++) {
        float s = pcm[i];
        ((int16_t *)data)[i] = s > 1 ? 32767 : s < -1 ? -32768 : s == s ? (int16_t)(32767 * s) : 0;
    }
    MF_TRY(IMFMediaBuffer_Unlock(buf));
    MF_TRY(IMFMediaBuffer_SetCurrentLength(buf, bytes));
    MF_TRY(mf.MFCreateSample(&sample));
    MF_TRY(IMFSample_AddBuffer(sample, buf));
    MF_TRY(IMFSample_SetSampleTime(sample, time));
    MF_TRY(IMFSample_SetSampleDuration(sample, end - time));
    MF_TRY(IMFSinkWriter_WriteSample(mf.writer, pcm ? mf.audio : mf.video, sample));
    ok = 1;
done:
    if (sample) IMFSample_Release(sample);
    if (buf) IMFMediaBuffer_Release(buf);
    return ok;
}

static int movie_audio_ready(void) { return !mf.failed; }

static int movie_pcm(const float *samples, uint32_t frames) {
    if (!movie_sample(samples, frames, audio_cursor)) { mf.failed = 1; return 0; }
    audio_cursor += frames;
    return 1;
}

/* Leave the sink's throttling enabled. If it lags, the single recording
 * thread skips frame slots. Nothing on the game or audio thread waits. */
static int movie_write(HANDLE timer) {
    sound_out = sound_in;
    audio_cursor = 0;
    movie_start_ns = movie_now();
    uint64_t next = 0, last = 0;
    while (movie_active) {
        uint64_t now = movie_now(), slot = (now - movie_start_ns) * movie_rate / NSEC_PER_SEC;
        if (slot < next) {
            uint64_t due = movie_start_ns + next * NSEC_PER_SEC / movie_rate + 1;
            LARGE_INTEGER wait = { .QuadPart = -(LONGLONG)((due - now + 99) / 100) };
            if (timer && SetWaitableTimer(timer, &wait, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 20);
            else Sleep(1);
            continue;
        }
        next = slot + 1;
        int captured = movie_capture();
        if (captured < 0 || (movie.start_reply && slot > 3 * movie_rate)) return 0;
        if (!captured) continue;
        if (!movie_sample(NULL, 1, slot)) return 0;
        if (movie.start_reply) {
            movie_badge_ns = movie_start_ns;
            floor_movie_redraw();
            movie.start_reply(movie.start_fd, movie.path, 0);
            movie.start_reply = NULL;
        } else if (slot / movie_rate != last / movie_rate) floor_movie_redraw();
        last = slot;
        movie_sound(now, 0);
        if (mf.failed) return 0;
    }
    if (movie.start_reply) return 0;
    uint64_t slots = ((movie.end - movie_start_ns) * movie_rate + NSEC_PER_SEC / 2) / NSEC_PER_SEC;
    if (slots > last + 1 && !movie_sample(NULL, 1, slots - 1)) return 0;
    movie_sound(movie.end, 1);
    return !mf.failed;
}

static int movie_windows(const wchar_t *path) {
    int com = 0, started = 0, created = 0, ok = 0;
    IMFByteStream *file = NULL;
    IMFAttributes *attr = NULL;
    HANDLE timer = NULL;
    HMODULE plat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!movie_load(plat, rw)) {
        fputs("cbang: recording needs Windows Media Foundation\n", stderr);
        goto done;
    }
    MF_TRY(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    com = 1;
    MF_TRY(mf.MFStartup(MF_VERSION, MFSTARTUP_FULL));
    started = 1;
    MF_TRY(mf.MFCreateAttributes(&attr, 3));
    MF_TRY(IMFAttributes_SetGUID(attr, &MF_TRANSCODE_CONTAINERTYPE, &MFTranscodeContainerType_MPEG4));
    MF_TRY(IMFAttributes_SetUINT32(attr, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
    MF_TRY(IMFAttributes_SetUINT32(attr, &MF_LOW_LATENCY, TRUE));
    /* Opening the stream ourselves preserves record's no-overwrite rule. */
    MF_TRY(mf.MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_FAIL_IF_EXIST, MF_FILEFLAGS_NONE, path, &file));
    created = 1;
    MF_TRY(mf.MFCreateSinkWriterFromURL(NULL, file, attr, &mf.writer));
    if (!movie_type(1, 1) || !movie_type(0, 1) || !movie_type(1, 0) || !movie_type(0, 0)) goto done;
    MF_TRY(IMFSinkWriter_BeginWriting(mf.writer));
    timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    int written = movie_write(timer);
    if (atomic_exchange(&movie_badge_ns, 0)) floor_movie_redraw();
    MF_TRY(IMFSinkWriter_Finalize(mf.writer));
    ok = written;
done:
    if (timer) CloseHandle(timer);
    if (mf.writer) IMFSinkWriter_Release(mf.writer);
    if (attr) IMFAttributes_Release(attr);
    if (file) IMFByteStream_Release(file);
    if (started) mf.MFShutdown();
    if (com) CoUninitialize();
    if (rw) FreeLibrary(rw);
    if (plat) FreeLibrary(plat);
    memset(&mf, 0, sizeof mf);
    if (!ok && created && movie.start_reply) DeleteFileW(path);
    return ok;
}
#undef MF_TRY
