/* Included by gpu_vulkan.c. One writer, one staging buffer. A busy
 * encoder simply leaves gaps between video timestamps. */
#ifdef _WIN32
#include "winfs.h"
#else
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static struct {
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    Image target;
    Buffer pixels;
#ifndef _WIN32
    FILE *pipe;
#endif
    char *path;
    int start_fd, stop_fd;
    ShotReply start_reply, stop_reply;
    uint64_t end;
} movie;
static pthread_mutex_t movie_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t movie_done = PTHREAD_COND_INITIALIZER;
static int movie_busy;

static int movie_target(void) {
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1 };
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { movie_w, movie_h, 1 }, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (vkCreateCommandPool(dev, &pi, NULL, &movie.pool)) { movie.pool = VK_NULL_HANDLE; return 0; }
    ai.commandPool = movie.pool;
    if (vkCreateFence(dev, &fi, NULL, &movie.fence)) { movie.fence = VK_NULL_HANDLE; return 0; }
    return !vkAllocateCommandBuffers(dev, &ai, &movie.cmd) && alloc_image(&movie.target, &ci) &&
        make_buffer(&movie.pixels, movie_w * movie_h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
}

/* Same lock order and image lifetime as the presenter. Only the worker
 * waits for the copy, after releasing both locks. */
static int movie_capture(void) {
    VkCommandBuffer cmd = movie.cmd;
    VkImage dst = movie.target.image;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (lost || vkResetCommandPool(dev, movie.pool, 0) || vkResetFences(dev, 1, &movie.fence) || vkBeginCommandBuffer(cmd, &bi)) return -1;
    pthread_mutex_lock(&canvas_mu);
    if (!picture_ready) { pthread_mutex_unlock(&canvas_mu); return 0; } /* resizing */
    wsi_fit(cmd, front.image ? front.image : canvas.image, dst, canvas_w, canvas_h, movie_w, movie_h, 1, 0);
    wsi_barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { movie_w, movie_h, 1 } };
    vkCmdCopyImageToBuffer(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, movie.pixels.buffer, 1, &copy);
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    int ok = !vkEndCommandBuffer(cmd);
    if (ok) {
        pthread_mutex_lock(&queue_mu);
        ok = !vkQueueSubmit(queue, 1, &submit, movie.fence);
        pthread_mutex_unlock(&queue_mu);
    }
    pthread_mutex_unlock(&canvas_mu);
    return ok && !vkWaitForFences(dev, 1, &movie.fence, VK_TRUE, UINT64_MAX) ? 1 : -1;
}

#ifdef _WIN32
#include "movie_win.h"
#else
/* A single streaming Matroska pipe carries timestamped RGBA and stereo
 * float PCM. No temporary files or second pipe to block behind the first.
 * EBML elements here have a four-byte size and integers are big endian. */
static void movie_u32(uint32_t v) {
    uint32_t be = htobe32(v);
    fwrite(&be, 4, 1, movie.pipe);
}

static void movie_tag(uint32_t id, unsigned bytes) {
    if (id > 0xffffff) fputc(id >> 24, movie.pipe);
    if (id > 0xffff) fputc(id >> 16, movie.pipe);
    if (id > 0xff) fputc(id >> 8, movie.pipe);
    fputc(id, movie.pipe);
    movie_u32(0x10000000 | bytes);
}

static void movie_number(uint32_t id, uint32_t v) {
    movie_tag(id, 4);
    movie_u32(v);
}

static void movie_header(void) {
    movie_tag(0x1a45dfa3, 14);
    movie_tag(0x4282, 8); fputs("matroska", movie.pipe);
    movie_u32(0x18538067); fputc(0xff, movie.pipe); /* segment, size unknown */
    movie_tag(0x1549a966, 33);
    movie_number(0x2ad7b1, 1000000); /* millisecond timebase */
    movie_tag(0x4d80, 5); fputs("cbang", movie.pipe);
    movie_tag(0x5741, 5); fputs("cbang", movie.pipe);
    movie_tag(0x1654ae6b, 5 + 92 + 5 + 82); /* tracks */
    movie_tag(0xae, 92);
    movie_number(0xd7, 1); movie_number(0x73c5, 1); movie_number(0x83, 1);
    movie_tag(0x86, 14); fputs("V_UNCOMPRESSED", movie.pipe);
    movie_number(0x23e383, 16666667);
    movie_tag(0xe0, 29);
    movie_number(0xb0, movie_w); movie_number(0xba, movie_h);
    movie_tag(0x2eb524, 4); fputs("RGBA", movie.pipe);
    movie_tag(0xae, 82);
    movie_number(0xd7, 2); movie_number(0x73c5, 2); movie_number(0x83, 2);
    movie_tag(0x86, 16); fputs("A_PCM/FLOAT/IEEE", movie.pipe);
    movie_tag(0xe1, 28);
    movie_number(0xb5, 0x473b8000); /* 48000.0f */
    movie_number(0x9f, 2); movie_number(0x6264, 32);
}

static int movie_block(int track, uint64_t ms, const void *data, size_t bytes) {
    movie_tag(0x1f43b675, 18 + bytes); /* one SimpleBlock per cluster */
    movie_number(0xe7, ms);
    movie_tag(0xa3, 4 + bytes);
    movie_u32((0x80u | track) << 24 | 0x80);
    return fwrite(data, 1, bytes, movie.pipe) == bytes;
}

static int movie_audio_ready(void) { return !ferror(movie.pipe); }

static int movie_pcm(const float *samples, uint32_t frames) {
    if (!movie_block(2, (audio_cursor + 24) / 48, samples, frames * 2 * sizeof(float))) return 0;
    audio_cursor += frames;
    return 1;
}

static pid_t movie_encoder(int output) {
    int p[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, p)) return -1;
    struct timeval timeout = { .tv_sec = 5 };
    setsockopt(p[1], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    movie.pipe = fdopen(p[1], "wb");
    if (!movie.pipe) { close(p[0]); close(p[1]); return -1; }
    char *args[] = { "ffmpeg", "-nostdin", "-loglevel", "error", "-probesize", "32", "-analyzeduration", "1",
        "-f", "matroska", "-i", "pipe:0", "-filter_threads", "2", "-c:v", "libx264", "-threads:v", "4",
        "-preset", "ultrafast", "-crf", "18", "-tune", "zerolatency", "-pix_fmt", "yuv420p", "-fps_mode", "passthrough",
        "-c:a", "aac", "-b:a", "160k", "-flush_packets", "1", "-f", "mp4", "-y", "/proc/self/fd/1", NULL };
    pid_t pid = -1;
    posix_spawn_file_actions_t actions;
    if (!posix_spawn_file_actions_init(&actions)) {
        if (!posix_spawn_file_actions_adddup2(&actions, p[0], 0) &&
            !posix_spawn_file_actions_adddup2(&actions, output, 1) &&
#if defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 34)
            !posix_spawn_file_actions_addclosefrom_np(&actions, 3) &&
#endif
            posix_spawnp(&pid, args[0], &actions, NULL, args, environ)) pid = -1;
        posix_spawn_file_actions_destroy(&actions);
    }
    close(p[0]);
    return pid;
}

static int movie_write(int output) {
    movie_header();
    sound_out = sound_in;
    audio_cursor = 0;
    movie_start_ns = movie_now();
    uint64_t next = 0, last = 0;
    while (movie_active) {
        uint64_t now = movie_now(), slot = (now - movie_start_ns) * movie_rate / NSEC_PER_SEC;
        if (slot < next) {
            uint64_t due = movie_start_ns + next * NSEC_PER_SEC / movie_rate + 1;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &(struct timespec){ due / NSEC_PER_SEC, due % NSEC_PER_SEC }, NULL);
            continue;
        }
        int captured = movie_capture();
        if (captured < 0) return 0;
        movie_sound(now, 0);
        if (captured) {
            last = slot;
            if (!movie_block(1, (slot * 1000 + 30) / movie_rate, movie.pixels.map, movie_w * movie_h * 4)) return 0;
        }
        if (fflush(movie.pipe) || ferror(movie.pipe)) return 0;
        if (movie_badge_ns && slot / movie_rate != (next - 1) / movie_rate) floor_movie_redraw();
        next = slot + 1;
        if (movie.start_reply) {
            /* With packet flushing and no lookahead, the MP4 header
             * appears once the encoder has accepted the first picture. */
            struct stat st;
            if (!fstat(output, &st) && st.st_size > 0) {
                movie_badge_ns = movie_start_ns;
                floor_movie_redraw();
                movie.start_reply(movie.start_fd, movie.path, 0);
                movie.start_reply = NULL;
            } else if (slot > 3 * movie_rate) return 0;
        }
    }
    if (movie.start_reply) return 0;
    movie_sound(movie.end, 1);
    /* Extend the last picture through a resize or a slow final copy. */
    uint64_t slots = ((movie.end - movie_start_ns) * movie_rate + NSEC_PER_SEC / 2) / NSEC_PER_SEC;
    if (slots > last + 1 && !movie_block(1, ((slots - 1) * 1000 + 30) / movie_rate,
                                         movie.pixels.map, movie_w * movie_h * 4)) return 0;
    return !ferror(movie.pipe);
}

#endif

static void *movie_worker(void *unused) {
    (void)unused;
#ifdef _WIN32
    wchar_t *wide = cb_wpath(movie.path);
    int ok = wide && movie_target() && movie_windows(wide);
    free(wide);
#else
    int output = open(movie.path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    pid_t pid = output >= 0 && movie_target() ? movie_encoder(output) : -1;
    int ok = pid > 0 && movie_write(output);
    if (atomic_exchange(&movie_badge_ns, 0)) floor_movie_redraw();
    if (movie.pipe && fclose(movie.pipe)) ok = 0;
    if (pid > 0) {
        int status;
        pid_t r;
        /* A wedged encoder must not hold up a normal exit indefinitely. */
        uint64_t deadline = movie_now() + 10 * NSEC_PER_SEC;
        while ((r = waitpid(pid, &status, WNOHANG)) == 0 || (r < 0 && errno == EINTR)) {
            if (movie_now() >= deadline) {
                kill(pid, SIGKILL);
                do r = waitpid(pid, &status, 0); while (r < 0 && errno == EINTR);
                break;
            }
            nanosleep(&(struct timespec){ .tv_nsec = 10000000 }, NULL);
        }
        ok = ok && r == pid && WIFEXITED(status) && !WEXITSTATUS(status);
    }
    if (output >= 0) {
        close(output);
        if (!ok && movie.start_reply) unlink(movie.path);
    }
#endif
    free_image(&movie.target);
    free_buffer(&movie.pixels);
    vkDestroyCommandPool(dev, movie.pool, NULL);
    vkDestroyFence(dev, movie.fence, NULL);
    pthread_mutex_lock(&movie_mu);
    movie_active = 0;
    ShotReply start = movie.start_reply, stop = movie.stop_reply;
    int a = movie.start_fd, b = movie.stop_fd;
    char *path = movie.path;
    movie_busy = 0;
    pthread_cond_signal(&movie_done);
    pthread_mutex_unlock(&movie_mu);
    if (start) start(a, path, 1);
    if (stop) stop(b, path, !ok);
    free(path);
    return NULL;
}

void movie_start(const char *path, int fd, ShotReply reply) {
    pthread_mutex_lock(&movie_mu);
    if (!movie_busy && !floor_headless() && picture_ready && *path &&
        wsi_blit_format(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_BLIT_DST_BIT |
                        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
        movie_size(canvas_w, canvas_h);
        memset(&movie, 0, sizeof movie);
        movie.path = xstrdup(path);
        movie.start_fd = fd;
        movie.start_reply = reply;
        movie_busy = movie_active = 1;
        pthread_t worker;
        if (!pthread_create(&worker, NULL, movie_worker, NULL)) {
            pthread_detach(worker);
            pthread_mutex_unlock(&movie_mu);
            return;
        }
        free(movie.path);
        movie_busy = movie_active = 0;
    }
    pthread_mutex_unlock(&movie_mu);
    reply(fd, path, 1);
}

int movie_recording(void) { return movie_active; }

void movie_stop(int fd, ShotReply reply) {
    pthread_mutex_lock(&movie_mu);
    if (movie_active) {
        movie.stop_fd = fd;
        movie.stop_reply = reply;
        movie.end = movie_now();
        movie_active = 0;
        reply = NULL;
    }
    pthread_mutex_unlock(&movie_mu);
    if (reply) reply(fd, "recording (none active)", 1);
}

void movie_shutdown(void) {
    movie_stop(-1, NULL);
    pthread_mutex_lock(&movie_mu);
    while (movie_busy) pthread_cond_wait(&movie_done, &movie_mu);
    pthread_mutex_unlock(&movie_mu);
}
