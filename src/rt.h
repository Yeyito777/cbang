/* rt.h: the ABI between the cbang holder and compiled C! code.
 * Included by the holder and by every generated C file. */
#ifndef CBANG_RT_H
#define CBANG_RT_H
/* Where C! works with C buffers, even a byte scan such as counting UTF-8
 * characters usually needs a scalar tail. At -O2 gcc's very-cheap model
 * rules those loops out. Set this before the inline helpers as well. */
#if defined(CB_EXPORTS) && defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12 && !defined(__OPTIMIZE_SIZE__)
#pragma GCC optimize ("vect-cost-model=cheap")
#endif
/* gcc 15 looks for loops that compute a CRC and puts a table in their place. Of a loop left from its middle, as
 * C!'s are, it makes one that never ends or falls through into what follows (tests/crc.sh; cfiles.c says it for C files).
 * clang has the same since 22, gets the count of the rounds wrong, and is told by an option (cb_cc_no_crc in cccache.c).
 * gcc 15 and 16 also hand a function max(x, 0) and min(x, -5) as if x had the other sign, where they know x from the
 * calls (gcc.gnu.org/PR128092, tests/minmax.sh). */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 15
#pragma GCC optimize ("no-optimize-crc", "no-ipa-bit-cp")
#endif
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <float.h>

#define CB_ABI 5
/* Same field stride and module prefix as before. Older holders must reject
 * modules using the new field kinds even if loaded outside ordinary apply. */
#define CB_ABI_WIDE (CB_ABI | 0x10000)
#define CB_WIDE_LEVEL 19
/* Code that can do anything the process can: loaded only by a holder started with --allow unsafe. */
#define CB_ABI_UNSAFE 0x20000
/* Its memory has numbers of the kinds after CB_K_DOUBLE. */
#define CB_ABI_KINDS 0x40000
/* Its memory holds pointers: what they may point to stays where it is (layout.c). */
#define CB_ABI_POINTERS 0x80000

/* Built-in Error codes. User errors are >= CB_E_USER (stable hash of the name). */
enum {
    CB_E_OK = 0,
    CB_E_BOUNDS = 1,
    CB_E_DIVZERO = 2,
    CB_E_STALE = 3,
    CB_E_NOMEM = 4,
    CB_E_DEPTH = 5,
    CB_E_BUDGET = 6,
    CB_E_NOTFOUND = 7,
    CB_E_TOOBIG = 8,
    CB_E_BADNAME = 9,
    CB_E_IO = 10,
    CB_E_NOGPU = 11,
    CB_E_GPU = 12,
    CB_E_BADHANDLE = 13,
    CB_E_BUSY = 14,
    CB_E_TOOMANY = 15,
    CB_E_USER = 16,
    /* user codes end 2,000,000,000 above that; built-in ones added since are higher still */
    CB_E_NOTALLOWED = 2100000001
};

/* A checked reference to a pooled object. {0,0} is null. */
typedef struct { uint32_t idx, gen; } CbHandle;

/* A view of n elements of an array, passed to a function. It exists only for
 * the duration of a call and is never stored in memory. */
typedef struct { void *p; uint32_t n; } CbSlice;

/* One pool per struct type. Slots live in fixed chunks that never move
 * (1 << shift slots each). gens[i] is odd while slot i is alive; a handle is
 * valid iff its gen matches. */
typedef struct CbPool {
    uint32_t slot_size;
    uint32_t shift;
    uint32_t cap;       /* slots backed by chunks */
    uint32_t hi;        /* slots ever handed out */
    uint32_t live;
    uint32_t *gens;
    uint8_t **chunks;
    uint32_t *free_list;
    uint32_t nfree, free_cap;
} CbPool;

typedef struct CbCtx CbCtx;

/* Everything compiled code may ask of the fixed layer. Every call validates
 * its arguments; none can crash. */
typedef struct CbHost {
    int (*alloc)(CbCtx *, int pool, CbHandle *out);
    int (*free_)(CbCtx *, int pool, CbHandle h);
    void (*print)(CbCtx *, const char *fmt, ...);
    const char *(*errname)(CbCtx *, int32_t code);
    /* floor: pixel buffer, input, time */
    int32_t (*width)(CbCtx *);
    int32_t (*height)(CbCtx *);
    void (*clear)(CbCtx *, int32_t color);
    void (*pixel)(CbCtx *, int32_t x, int32_t y, int32_t color);
    void (*rect)(CbCtx *, int32_t x, int32_t y, int32_t w, int32_t h, int32_t color);
    int32_t (*key)(CbCtx *, int32_t code);
    int32_t (*mouse_x)(CbCtx *);
    int32_t (*mouse_y)(CbCtx *);
    int32_t (*mouse_down)(CbCtx *);
    int32_t (*time_ms)(CbCtx *);
    int32_t (*rand)(CbCtx *);
    /* the fallible ones return an Error code and write their result through the last argument */
    int (*blit)(CbCtx *, CbSlice pixels, int32_t w, int32_t h, int32_t x, int32_t y);
    int (*file_read)(CbCtx *, CbSlice name, CbSlice dst, int32_t *out);
    int (*file_write)(CbCtx *, CbSlice name, CbSlice src, int32_t n);
    int (*file_size)(CbCtx *, CbSlice name, int32_t *out);
    int (*asset_read)(CbCtx *, CbSlice name, CbSlice dst, int32_t *out);
    int (*asset_size)(CbCtx *, CbSlice name, int32_t *out);
    int32_t (*asset_version)(CbCtx *, CbSlice name);
    int32_t (*assets_version)(CbCtx *);
    int32_t (*audio_rate)(CbCtx *);
    int32_t (*audio_queued)(CbCtx *);
    int32_t (*audio_push)(CbCtx *, CbSlice samples);
    /* GPU: objects are integer handles, checked on every use */
    int32_t (*gpu_ok)(CbCtx *);
    int32_t (*gpu_width)(CbCtx *);
    int32_t (*gpu_height)(CbCtx *);
    int32_t (*gpu_message)(CbCtx *, CbSlice dst);
    int (*gpu_resize)(CbCtx *, int32_t w, int32_t h);
    int (*gpu_shader)(CbCtx *, CbSlice wgsl, int32_t *out);
    int (*gpu_buffer)(CbCtx *, int32_t bytes, int32_t kind, int32_t *out);
    int (*gpu_write_floats)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*gpu_write_ints)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*gpu_texture)(CbCtx *, int32_t w, int32_t h, int32_t filter, int32_t *out);
    int (*gpu_texture_write)(CbCtx *, int32_t texture, CbSlice pixels);
    int (*gpu_pipeline)(CbCtx *, int32_t shader, CbSlice attrs, int32_t flags, int32_t *out);
    int (*gpu_bind)(CbCtx *, int32_t pipeline, CbSlice resources, int32_t *out);
    int (*gpu_begin)(CbCtx *, int32_t target, int32_t color);
    int (*gpu_resume)(CbCtx *, int32_t target);
    int (*gpu_draw)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t first, int32_t count);
    int (*gpu_draw_indexed)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t indices, int32_t first, int32_t count);
    int (*gpu_end)(CbCtx *);
    int (*gpu_free)(CbCtx *, int32_t handle);
    /* the whole keyboard and mouse; `pos` variants name a key by where it sits on a US keyboard */
    int32_t (*key_pressed)(CbCtx *, int32_t code);
    int32_t (*key_released)(CbCtx *, int32_t code);
    int32_t (*key_typed)(CbCtx *, int32_t code);
    int32_t (*key_pos)(CbCtx *, int32_t code);
    int32_t (*key_pos_pressed)(CbCtx *, int32_t code);
    int32_t (*key_pos_released)(CbCtx *, int32_t code);
    int32_t (*text_input)(CbCtx *, CbSlice dst);
    int32_t (*mouse_button)(CbCtx *, int32_t button);
    int32_t (*mouse_pressed)(CbCtx *, int32_t button);
    int32_t (*mouse_released)(CbCtx *, int32_t button);
    float (*mouse_u)(CbCtx *);
    float (*mouse_v)(CbCtx *);
    int32_t (*mouse_inside)(CbCtx *);
    float (*mouse_dx)(CbCtx *);
    float (*mouse_dy)(CbCtx *);
    float (*wheel_x)(CbCtx *);
    float (*wheel_y)(CbCtx *);
    void (*mouse_capture)(CbCtx *, int32_t on);
    void (*mouse_show)(CbCtx *, int32_t on);
    int32_t (*window_focused)(CbCtx *);
    /* runs body over [begin, end) in chunks, on every core; the compiler has
     * already proved the chunks cannot interfere */
    int (*par_run)(CbCtx *, int64_t begin, int64_t end, int64_t grain, int (*body)(CbCtx *, void *env, int64_t begin, int64_t end), void *env);
    /* Everything below was added after the first games were running. New
     * members go at the end, always: a library built against this file may be
     * loaded by an older cbang, whose table simply stops earlier. The compiler
     * refuses a program that calls something the running cbang does not have. */
    /* floor level 6 */
    int (*gpu_pipeline_with)(CbCtx *, int32_t shader, CbSlice options, int32_t *out);
    int (*gpu_texture_with)(CbCtx *, int32_t w, int32_t h, int32_t format, int32_t flags, int32_t *out);
    int (*gpu_texture_write_rect)(CbCtx *, int32_t texture, int32_t x, int32_t y, int32_t w, int32_t h, CbSlice pixels);
    int (*gpu_texture_write_bytes)(CbCtx *, int32_t texture, CbSlice data);
    int (*gpu_texture_write_floats)(CbCtx *, int32_t texture, CbSlice data);
    int (*gpu_begin_depth)(CbCtx *, int32_t target, int32_t depth, int32_t color);
    int (*gpu_resume_depth)(CbCtx *, int32_t target, int32_t depth);
    int (*gpu_begin_targets)(CbCtx *, CbSlice targets, int32_t depth, int32_t color);
    int (*gpu_draw_instanced)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t first, int32_t count, int32_t n);
    int (*gpu_draw_indexed_instanced)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, int32_t first, int32_t count, int32_t n);
    int (*gpu_scissor)(CbCtx *, int32_t x, int32_t y, int32_t w, int32_t h);
    int (*gpu_compute)(CbCtx *, int32_t shader, int32_t *out);
    int (*gpu_run)(CbCtx *, int32_t compute, int32_t bindings, int32_t x, int32_t y, int32_t z);
    int (*gpu_read_request)(CbCtx *, int32_t buffer);
    int32_t (*gpu_read_floats)(CbCtx *, int32_t buffer, int32_t offset, CbSlice dst);
    int32_t (*gpu_read_ints)(CbCtx *, int32_t buffer, int32_t offset, CbSlice dst);
    int32_t (*window_width)(CbCtx *);
    int32_t (*window_height)(CbCtx *);
    int (*gpu_viewport)(CbCtx *, int32_t x, int32_t y, int32_t w, int32_t h);
    /* floor level 7 */
    int (*net_resolve)(CbCtx *, CbSlice name, int32_t port, int32_t *out);
    int32_t (*net_address)(CbCtx *, int32_t addr, CbSlice dst);
    int32_t (*net_port)(CbCtx *, int32_t sock);
    int (*net_close)(CbCtx *, int32_t sock);
    int (*udp_open)(CbCtx *, int32_t port, int32_t *out);
    int (*udp_send)(CbCtx *, int32_t sock, int32_t addr, CbSlice data, int32_t n);
    int (*udp_recv)(CbCtx *, int32_t sock, CbSlice dst, int32_t *out);
    int32_t (*udp_from)(CbCtx *, int32_t sock);
    int (*tcp_listen)(CbCtx *, int32_t port, int32_t *out);
    int (*tcp_accept)(CbCtx *, int32_t listener, int32_t *out);
    int (*tcp_connect)(CbCtx *, int32_t addr, int32_t *out);
    int32_t (*tcp_state)(CbCtx *, int32_t conn);
    int (*tcp_send)(CbCtx *, int32_t conn, CbSlice data, int32_t n, int32_t *out);
    int (*tcp_recv)(CbCtx *, int32_t conn, CbSlice dst, int32_t *out);
    int32_t (*tcp_peer)(CbCtx *, int32_t conn);
    int (*source_write)(CbCtx *, CbSlice name, CbSlice src, int32_t n);
    int (*source_read)(CbCtx *, CbSlice name, CbSlice dst, int32_t *out);
    int (*source_size)(CbCtx *, CbSlice name, int32_t *out);
    int (*source_remove)(CbCtx *, CbSlice name);
    int (*source_apply)(CbCtx *);
    int32_t (*source_state)(CbCtx *);
    int32_t (*source_message)(CbCtx *, CbSlice dst);
    int (*gpu_antialias)(CbCtx *, int32_t on);
    int (*gpu_texture_write_layer)(CbCtx *, int32_t texture, int32_t layer, CbSlice pixels);
    /* floor level 8 */
    int (*gpu_draw_from)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t first, int32_t count, int32_t first_instance, int32_t n);
    int (*gpu_draw_indexed_from)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, int32_t first, int32_t count,
                                 int32_t base_vertex, int32_t first_instance, int32_t n);
    int (*gpu_draw_list)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, CbSlice list, int32_t n);
    int (*gpu_draw_indexed_list)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances, int32_t indices, CbSlice list, int32_t n);
    int (*gpu_texture_array)(CbCtx *, int32_t w, int32_t h, int32_t layers, int32_t flags, int32_t *out);
    int (*file_remove)(CbCtx *, CbSlice name);
    int32_t (*tick_rate)(CbCtx *);
    /* floor level 9 */
    int (*local_connect)(CbCtx *, CbSlice path, int32_t *out);
    int (*local_listen)(CbCtx *, CbSlice path, int32_t *out);
    int32_t (*env_read)(CbCtx *, CbSlice name, CbSlice dst);
    /* floor level 10 */
    int (*gpu_texture_3d)(CbCtx *, int32_t w, int32_t h, int32_t d, int32_t format, int32_t flags, int32_t *out);
    /* floor level 11 */
    int32_t (*gpu_busy)(CbCtx *);
    /* floor level 12 */
    int32_t (*tick_us)(CbCtx *);
    /* floor level 13 */
    int32_t (*gpu_show)(CbCtx *);
    int32_t (*ticks_behind)(CbCtx *);
    /* floor level 14 */
    void (*quit)(CbCtx *);
    void (*local_time)(CbCtx *, CbSlice dst);
    /* floor level 15 */
    void (*restart)(CbCtx *);
    /* floor level 16 */
    int (*island_start)(CbCtx *, int32_t id, int (*tick)(CbCtx *), int32_t hz, int32_t *out);
    int (*island_send)(CbCtx *, int32_t id, CbSlice src);
    int (*island_recv)(CbCtx *, int32_t id, CbSlice dst, int32_t *out);
    int (*island_stop)(CbCtx *, int32_t id);
    /* floor level 17: generated phase boundaries only */
    void (*phase_error)(int32_t code, const char *phase);
    /* floor level 20: GPU backend identity and CUDA compute queue */
    int32_t (*gpu_backend)(CbCtx *);
    int32_t (*gpu_vendor)(CbCtx *);
    int32_t (*cuda_ok)(CbCtx *);
    int32_t (*cuda_busy)(CbCtx *);
    int32_t (*cuda_message)(CbCtx *, CbSlice dst);
    int (*cuda_buffer)(CbCtx *, int32_t bytes, int32_t *out);
    int (*cuda_free)(CbCtx *, int32_t buffer);
    int (*cuda_write_ints)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*cuda_write_floats)(CbCtx *, int32_t buffer, int32_t offset, CbSlice data);
    int (*cuda_run)(CbCtx *, int32_t op, int32_t dst, int32_t src, int32_t aux, int32_t count);
    int (*cuda_read_request)(CbCtx *, int32_t buffer);
    int32_t (*cuda_read_ints)(CbCtx *, int32_t buffer, int32_t offset, CbSlice dst);
    int32_t (*cuda_read_floats)(CbCtx *, int32_t buffer, int32_t offset, CbSlice dst);
    int (*cuda_kernel)(CbCtx *, CbSlice wgsl, int32_t *out);
    int (*cuda_dispatch)(CbCtx *, int32_t kernel, CbSlice buffers, int32_t count);
    int32_t (*gpu_frame_us)(CbCtx *);
    int (*gpu_draw_counted)(CbCtx *, int32_t pipeline, int32_t bindings, int32_t vertices, int32_t instances,
                            int32_t first, int32_t count, int32_t max_instances, int32_t storage_count, int32_t byte_offset);
    int (*gpu_begin_over)(CbCtx *, CbSlice targets, int32_t depth, int32_t color);
    int (*gpu_forget)(CbCtx *, int32_t texture);
    /* floor level 23: other programs, input in order, the desktop, sleeping */
    int (*pty_open)(CbCtx *, CbSlice args, int32_t nargs, CbSlice env, int32_t nenv, CbSlice dir, int32_t cols, int32_t rows, int32_t *out);
    int (*pty_read)(CbCtx *, int32_t pty, CbSlice dst, int32_t *out);
    int (*pty_write)(CbCtx *, int32_t pty, CbSlice data, int32_t n, int32_t *out);
    int (*pty_resize)(CbCtx *, int32_t pty, int32_t cols, int32_t rows, int32_t xpixels, int32_t ypixels);
    int32_t (*pty_state)(CbCtx *, int32_t pty);
    int32_t (*pty_status)(CbCtx *, int32_t pty);
    int32_t (*pty_pid)(CbCtx *, int32_t pty);
    int32_t (*pty_dir)(CbCtx *, int32_t pty, CbSlice dst);
    int (*pty_close)(CbCtx *, int32_t pty);
    int32_t (*input_next)(CbCtx *, CbSlice ev);
    int (*clip_write)(CbCtx *, int32_t which, CbSlice type, CbSlice data, int32_t n);
    int (*clip_request)(CbCtx *, int32_t which, CbSlice type);
    int32_t (*clip_state)(CbCtx *);
    int32_t (*clip_size)(CbCtx *);
    int32_t (*clip_read)(CbCtx *, int32_t offset, CbSlice dst);
    void (*window_title)(CbCtx *, CbSlice text);
    void (*window_attention)(CbCtx *);
    float (*window_scale)(CbCtx *);
    int32_t (*window_id)(CbCtx *);
    int32_t (*copy_number)(CbCtx *);
    void (*mouse_shape)(CbCtx *, int32_t shape);
    int (*prop_set)(CbCtx *, CbSlice name, CbSlice text);
    int32_t (*prop_read)(CbCtx *, CbSlice name, CbSlice dst);
    int32_t (*prop_version)(CbCtx *, CbSlice name);
    int32_t (*arg_count)(CbCtx *);
    int (*arg_read)(CbCtx *, int32_t i, CbSlice dst, int32_t *out);
    void (*tick_wait)(CbCtx *, int32_t ms);
    int64_t (*time_us)(CbCtx *);
    /* floor level 24 */
    int (*random_bytes)(CbCtx *, CbSlice dst);
    int64_t (*utc_ms)(CbCtx *);
    int32_t (*term_ok)(CbCtx *);
    int32_t (*term_cols)(CbCtx *);
    int32_t (*term_rows)(CbCtx *);
    int32_t (*term_width)(CbCtx *);
    int32_t (*term_height)(CbCtx *);
    int (*term_read)(CbCtx *, CbSlice dst, int32_t *out);
    int (*term_write)(CbCtx *, CbSlice data, int32_t n, int32_t *out);
    int32_t (*term_queued)(CbCtx *);
    int (*term_at_end)(CbCtx *, CbSlice data, int32_t n);
    /* floor level 25: pictures and sound out of compressed streams */
    int (*decoder_open)(CbCtx *, int32_t codec, CbSlice setup, int32_t n, int32_t *out);
    int (*decoder_send)(CbCtx *, int32_t d, CbSlice data, int32_t at, int32_t n, int64_t us);
    int (*decoder_end)(CbCtx *, int32_t d);
    int (*decoder_flush)(CbCtx *, int32_t d);
    int32_t (*decoder_state)(CbCtx *, int32_t d);
    int32_t (*decoder_errors)(CbCtx *, int32_t d);
    int32_t (*decoder_queued)(CbCtx *, int32_t d);
    int32_t (*decoder_ready)(CbCtx *, int32_t d);
    int (*decoder_time)(CbCtx *, int32_t d, int32_t i, int64_t *out);
    int (*decoder_picture)(CbCtx *, int32_t d, CbSlice info);
    int (*decoder_read)(CbCtx *, int32_t d, int32_t plane, CbSlice dst, int32_t *out);
    int (*decoder_sound)(CbCtx *, int32_t d, CbSlice dst, int32_t *out);
    int (*decoder_drop)(CbCtx *, int32_t d, int32_t n);
    int (*decoder_close)(CbCtx *, int32_t d);
    /* floor level 26: files outside the program's directory */
    int (*disk_size)(CbCtx *, CbSlice path, int64_t *out);
    int (*disk_read)(CbCtx *, CbSlice path, int64_t at, CbSlice dst, int32_t *out);
    /* floor level 27: the window's place and kind, waiting for the display, the end */
    void (*tick_wait_frame)(CbCtx *);
    void (*tick_wait_us)(CbCtx *, int32_t us);
    int32_t (*tick_early)(CbCtx *);
    int32_t (*refresh_us)(CbCtx *);
    int32_t (*closing)(CbCtx *);
    void (*exit_status)(CbCtx *, int32_t status);
    void (*window_show)(CbCtx *, int32_t on);
    int32_t (*window_visible)(CbCtx *);
    void (*window_resize)(CbCtx *, int32_t w, int32_t h);
    void (*window_move)(CbCtx *, int32_t x, int32_t y);
    void (*window_resizable)(CbCtx *, int32_t on);
    void (*window_min_size)(CbCtx *, int32_t w, int32_t h);
    int (*window_class)(CbCtx *, CbSlice instance, CbSlice kind);
    void (*window_text_area)(CbCtx *, int32_t x, int32_t y, int32_t w, int32_t h);
    int32_t (*compose_text)(CbCtx *, CbSlice dst);
    int32_t (*compose_cursor)(CbCtx *);
    void (*option_is_alt)(CbCtx *, int32_t on);
    int32_t (*clip_version)(CbCtx *);
    int32_t (*file_names)(CbCtx *, CbSlice dst);
    int32_t (*copy_running)(CbCtx *, int32_t n);
    int32_t (*pty_queued)(CbCtx *, int32_t p);
    int32_t (*audio_unqueue)(CbCtx *);
    int64_t (*frame_us)(CbCtx *);
    /* floor level 28: files written beside the program */
    int (*file_write_later)(CbCtx *, CbSlice name, CbSlice src, int32_t n);
    int (*file_writes_left)(CbCtx *, int32_t *out);
    /* floor level 29: Opus and the microphone */
    int (*opus_decoder)(CbCtx *, int32_t *out);
    int (*opus_decode)(CbCtx *, int32_t decoder, CbSlice data, int32_t at, int32_t n, CbSlice dst, int32_t *out);
    int (*opus_lost)(CbCtx *, int32_t decoder, int32_t frames, CbSlice dst, int32_t *out);
    int (*opus_encoder)(CbCtx *, int32_t channels, int32_t kind, int32_t bitrate, int32_t *out);
    int (*opus_encode)(CbCtx *, int32_t encoder, CbSlice samples, CbSlice dst, int32_t *out);
    int (*opus_bitrate)(CbCtx *, int32_t encoder, int32_t bitrate);
    int (*opus_reset)(CbCtx *, int32_t opus);
    int (*opus_close)(CbCtx *, int32_t opus);
    int (*mic_open)(CbCtx *, CbSlice name);
    int32_t (*mic_state)(CbCtx *);
    int32_t (*mic_queued)(CbCtx *);
    int (*mic_read)(CbCtx *, CbSlice dst, int32_t *out);
    void (*mic_close)(CbCtx *);
    int32_t (*mic_count)(CbCtx *);
    int (*mic_name)(CbCtx *, int32_t i, CbSlice dst, int32_t *out);
    /* floor level 30: started ahead of need */
    int32_t (*spare)(CbCtx *);
    void (*window_opacity)(CbCtx *, float a);
    int32_t (*screen_width)(CbCtx *);
    int32_t (*screen_height)(CbCtx *);
    int32_t (*process_id)(CbCtx *);
    void (*window_steps)(CbCtx *, int32_t w, int32_t h);
    /* floor level 31 */
    int32_t (*audio_delay_us)(CbCtx *);
    int (*audio_name)(CbCtx *, CbSlice name, CbSlice role);
    /* floor level 33 */
    void (*term_suspend)(CbCtx *);
    int32_t (*term_resumes)(CbCtx *);
    /* floor level 34 */
    void (*tick_wait_fd)(CbCtx *, int32_t fd);
    /* floor level 35: a function that C called, on any thread, ended with an Error */
    void (*export_error)(CbCtx *, int32_t code, const char *name);
    /* floor level 36 */
    int (*file_lock)(CbCtx *, CbSlice name, int32_t *out);
    int (*file_unlock)(CbCtx *);
    /* floor level 37 */
    int (*file_space)(CbCtx *, int64_t *out);
    void (*window_fullscreen)(CbCtx *, int32_t on);
    int32_t (*window_is_fullscreen)(CbCtx *);
    /* floor level 38 */
    int (*file_lock_at)(CbCtx *, int32_t slot, CbSlice name, int32_t *out);
    int (*file_unlock_at)(CbCtx *, int32_t slot);
    /* floor level 39 */
    int32_t (*gpu_preparing)(CbCtx *);
    /* floor level 40 */
    int (*file_save_later)(CbCtx *, CbSlice name, CbSlice src, int32_t n);
    /* floor level 41 */
    void (*window_tick_rate)(CbCtx *, int32_t hz);
} CbHost;

struct CbCtx {
    int64_t budget;         /* spent on loop iterations and recursive calls */
    void *state;            /* the program's globals, laid out as struct S_state */
    CbPool *pools;
    const CbHost *host;
    uint32_t *depth;        /* one counter per recursive function */
    int32_t err_code;       /* where the last Error was raised */
    int32_t err_line;
    const char *err_fn;
    int32_t in_parallel;    /* set in the private context each parallel job runs with */
};

/* In a library with functions that C calls, as `cb_export_env`: where they find the program. */
typedef struct CbExportEnv {
    CbCtx *c;
    int64_t budget;         /* of a call that says none */
    uintptr_t thread;       /* the program's own */
} CbExportEnv;
#ifdef __linux__
static inline uintptr_t cb_self(void) { return (uintptr_t)__builtin_thread_pointer(); }
#endif

/* Schema tables: the layout of every type, readable by the holder. */
enum { CB_K_INT = 1, CB_K_FLOAT, CB_K_BOOL, CB_K_ERR, CB_K_ENUM, CB_K_STRUCT, CB_K_HANDLE, CB_K_BYTE, CB_K_LONG, CB_K_DOUBLE,
       CB_K_SHORT, CB_K_USHORT, CB_K_SBYTE, CB_K_UINT, CB_K_ULONG, CB_K_PTR };

typedef struct CbField {
    const char *name;
    uint8_t kind;
    int16_t ref;            /* type index (struct, handle) or enum index */
    uint32_t offset;
    uint32_t count;         /* 0 = not an array */
    uint32_t elem_size;
    uint8_t has_default;
    union { int32_t i; float f; } def; /* for wide fields, i indexes wide_defaults */
} CbField;

typedef struct CbEnum {
    const char *name;
    int n;
    const char *const *members;
} CbEnum;

typedef struct CbType {
    const char *name;
    uint32_t size;
    int nfields;
    const CbField *fields;
} CbType;

typedef struct CbMigrate {
    const char *type;
    int (*fn)(CbCtx *, const void *old_, void *new_);
} CbMigrate;

typedef struct CbOldSize { const char *type; uint32_t size; } CbOldSize;
typedef struct CbErrName { int32_t code; const char *name; } CbErrName;

/* Only modules with this prefix use the tail of CbModule. Earlier holders
 * safely refuse those swaps on the from-schema comparison, before any call. */
#define CB_MIG_V2 "m2:"
typedef struct { int type, field; const char *from; } CbRename; /* new indices, -1 for type rename */
typedef union { int64_t l; double d; } CbWideDefault;

typedef struct CbModule {
    int abi;
    const char *code_hash;          /* this binary */
    const char *source_hash;        /* the source it was built from */
    const char *schema_hash;
    const char *from_schema_hash;   /* schema this build can migrate from, or "" */
    int ntypes;                     /* pool index == type index */
    const CbType *types;
    int state_type;
    int nenums;
    const CbEnum *enums;
    int ndepth;
    int nerrors;
    const CbErrName *errors;
    int (*init)(CbCtx *);
    int (*tick)(CbCtx *);
    int nmigrate;
    const CbMigrate *migrate;
    int nold;
    const CbOldSize *old_sizes;
    const CbRename *renames;      /* CB_MIG_V2 only, terminated by NULL from */
    const CbWideDefault *wide_defaults; /* read only with CB_ABI_WIDE */
} CbModule;

/* cbang_places_v1 of a library with CB_ABI_POINTERS: its layout as the compiler
 * reads it, and for each struct and each global whether something may point to it. */
typedef struct CbPlaces { const char *text; const uint8_t *stays, *pinned; } CbPlaces;

/* ---- helpers used by generated code; all have defined behaviour ---- */

#define CB_RARE(x) __builtin_expect(!!(x), 0)
/* The hint helps the ARM mixer. On older Xeons it slows the same
 * handle-heavy loop, so leave the branch layout to the C compiler. */
#ifdef __aarch64__
#define CB_STALE(p) CB_RARE(!(p))
#else
#define CB_STALE(p) (!(p))
#endif
#ifdef __APPLE__
#define CB_C_NAME(n) "_" n
#else
#define CB_C_NAME(n) n
#endif

static inline void cb_raise(CbCtx *c, int32_t code, const char *fn, int32_t line) {
    c->err_code = code; c->err_fn = fn; c->err_line = line;
}

/* The same in a light build: the function's name and first line are in the
 * library's tables, and only the distance from that line in its code. */
typedef struct { int32_t line; char fn[]; } CbAt;
static inline void cb_raise_at(CbCtx *c, int32_t code, const CbAt *at, int32_t line) {
    c->err_code = code; c->err_fn = at->fn; c->err_line = at->line + line;
}

/* what a function that can fail gives back: its Error (0: none) and its value, each in a register of its own */
#define CB_PAIR(name, T) typedef struct { int32_t e __attribute__((aligned(8))); T v __attribute__((aligned(8))); } CbR_##name
CB_PAIR(i, int32_t);
CB_PAIR(u, uint32_t);
CB_PAIR(l, int64_t);
CB_PAIR(ul, uint64_t);
CB_PAIR(s, int16_t);
CB_PAIR(us, uint16_t);
CB_PAIR(sb, int8_t);
CB_PAIR(b, uint8_t);
CB_PAIR(f, float);
CB_PAIR(d, double);
CB_PAIR(h, CbHandle);
CB_PAIR(p, void *);

/* Split only the budget still available. Quotient first to avoid overflow
 * even with a very large CBANG_BUDGET. Return unused work at the boundary. */
static inline int64_t cb_phase_share(int64_t budget, int pct) {
    return budget <= 0 ? 0 : budget / 100 * pct + budget % 100 * pct / 100;
}

static inline void *cb_deref(CbCtx *c, int pool, CbHandle h) {
    CbPool *p = &c->pools[pool];
    if (h.idx >= p->hi || !(h.gen & 1u) || p->gens[h.idx] != h.gen) return 0;
    return p->chunks[h.idx >> p->shift] + (size_t)(h.idx & ((1u << p->shift) - 1u)) * p->slot_size;
}

/* Slot i of a pool whose slots have this many bytes. Compiled code knows the size, and so how many slots
 * the holder puts in a chunk (pool_shift in holder.c, the same since the first release). */
static inline __attribute__((always_inline)) uint32_t cb_chunk_shift(size_t size) {
    return size <= 1u << 10 ? 10 : size <= 1u << 11 ? 9 : size <= 1u << 12 ? 8 : size <= 1u << 13 ? 7 : size <= 1u << 14 ? 6 :
           size <= 1u << 15 ? 5 : size <= 1u << 16 ? 4 : size <= 1u << 17 ? 3 : size <= 1u << 18 ? 2 : size <= 1u << 19 ? 1 : 0;
}
static inline __attribute__((always_inline)) void *cb_slot(CbPool *p, uint32_t i, size_t size) {
    return p->chunks[i >> cb_chunk_shift(size)] + (size_t)(i & ((1u << cb_chunk_shift(size)) - 1u)) * size;
}

/* unsafe code: the author knows that the handle is good and the index inside */
static inline void *cb_at(CbCtx *c, int pool, CbHandle h, size_t size) { return cb_slot(&c->pools[pool], h.idx, size); }
static inline void *cb_vec_raw(CbPool *p, uint32_t i, size_t size) { return cb_slot(p, i, size); }

/* the object of a handle, or 0 if it is stale */
static inline __attribute__((always_inline)) void *cb_object(CbCtx *c, int pool, CbHandle h, size_t size) {
    CbPool *p = &c->pools[pool];
    if (h.idx >= p->hi || !(h.gen & 1u) || p->gens[h.idx] != h.gen) return 0;
    return cb_slot(p, h.idx, size);
}

static inline int32_t cb_alive(CbCtx *c, int pool, CbHandle h) {
    return cb_deref(c, pool, h) != 0;
}

/* A growable global owns a private pool with no handles and no holes.
 * Chunks never move, even when a call has a view into an element. The live
 * prefix doubles as the length. Truncation retains capacity, and each
 * subsequent allocation resets the slot to its schema defaults. */
static inline void *cb_vec_at(CbPool *p, uint32_t i) {
    if (i >= p->hi) return NULL;
    return p->chunks[i >> p->shift] + (size_t)(i & ((1u << p->shift) - 1u)) * p->slot_size;
}

static inline __attribute__((always_inline)) void *cb_vec_item(CbPool *p, uint32_t i, size_t size) {
    return i < p->hi ? cb_slot(p, i, size) : NULL;
}

static inline int cb_vec_resize(CbCtx *c, int pool, int64_t n) {
    CbPool *p = &c->pools[pool];
    if (n < 0 || n > INT32_MAX) return CB_E_BOUNDS;
    uint32_t start = p->hi;
    while (p->hi < (uint32_t)n) {
        CbHandle h;
        int err;
        if (c->budget < (int64_t)(p->slot_size / 64 + 1)) {
            /* No allocation to charge. A phase must still see exhaustion
             * even if the caller catches the Error. */
            c->budget = -1;
            err = CB_E_BUDGET;
        } else err = c->host->alloc(c, pool, &h);
        if (err) {
            p->hi = p->live = start;
            return err;
        }
        /* The holder migrates odd generations. No handle into this pool
         * can exist, so a reused slot always has generation one. */
        p->gens[h.idx] = 1;
    }
    p->hi = p->live = (uint32_t)n;
    return 0;
}

/* unsafe code: memory from `new T[n]` with another length, the added part zeros; NULL leaves it as it was */
static inline void *cb_resize(void *p, size_t from, size_t to, size_t size) {
    void *q = size && to > (size_t)-1 / 2 / size ? 0 : __builtin_realloc(p, to ? to * size : 1);
    if (q && to > from) memset((char *)q + from * size, 0, (to - from) * size);
    return q;
}

static inline int32_t cb_add(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
static inline int32_t cb_sub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
static inline int32_t cb_mul(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }
static inline int32_t cb_neg(int32_t a) { return (int32_t)(0u - (uint32_t)a); }
/* callers have already checked b != 0 */
static inline int32_t cb_div(int32_t a, int32_t b) { return b == -1 ? cb_neg(a) : a / b; }
static inline int32_t cb_mod(int32_t a, int32_t b) { return b == -1 ? 0 : a % b; }
static inline int32_t cb_shl(int32_t a, int32_t b) { return (int32_t)((uint32_t)a << ((uint32_t)b & 31u)); }
/* both compilers shift a negative number arithmetically */
static inline int32_t cb_shr(int32_t a, int32_t b) { return a >> ((uint32_t)b & 31u); }
/* Long follows int: wrap in unsigned arithmetic, mask shifts and avoid
 * evaluating signed MIN / -1 or MIN % -1. */
static inline int64_t cb_ladd(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static inline int64_t cb_lsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
static inline int64_t cb_lmul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
static inline int64_t cb_lneg(int64_t a) { return (int64_t)(0u - (uint64_t)a); }
static inline int64_t cb_labs(int64_t a) { return a < 0 ? cb_lneg(a) : a; }
static inline int64_t cb_ldiv(int64_t a, int64_t b) { return b == -1 ? cb_lneg(a) : a / b; }
static inline int64_t cb_lmod(int64_t a, int64_t b) { return b == -1 ? 0 : a % b; }
static inline int64_t cb_lshl(int64_t a, int64_t b) { return (int64_t)((uint64_t)a << ((uint64_t)b & 63u)); }
static inline int64_t cb_lshr(int64_t a, int64_t b) { return a >> ((uint64_t)b & 63u); }
static inline int64_t cb_d2l(double d) {
    if (isnan(d)) return 0;
    if (d >= 0x1p63) return INT64_MAX;
    if (d <= -0x1p63) return INT64_MIN;
    return (int64_t)d;
}
static inline uint32_t cb_d2u(double d) {
    if (!(d > 0)) return 0;
    return d >= 4294967296.0 ? UINT32_MAX : (uint32_t)d;
}
static inline uint64_t cb_d2ul(double d) {
    if (!(d > 0)) return 0;
    return d >= 0x1p64 ? UINT64_MAX : (uint64_t)d;
}
static inline float cb_d2f(double d) {
    if (d > FLT_MAX) return INFINITY;
    if (d < -FLT_MAX) return -INFINITY;
    return (float)d;
}
static inline int32_t cb_f2i(double f) {
    if (!(f == f)) return 0;
    if (f >= 2147483648.0f) return 2147483647;
    if (f <= -2147483648.0f) return (int32_t)(-2147483647 - 1);
    return (int32_t)f;
}
/* n elements of a view from `at` on: fewer where it ends, none from outside it */
static inline CbSlice cb_part(CbSlice s, int32_t at, int32_t n, size_t elem) {
    if (at < 0 || n < 0 || (uint32_t)at > s.n) at = n = 0;
    uint32_t left = s.n - (uint32_t)at;
    return (CbSlice){ (char *)s.p + (size_t)at * elem, (uint32_t)n < left ? (uint32_t)n : left };
}
/* copies as many elements as fit; the views may overlap */
static inline int32_t cb_copy(CbCtx *c, CbSlice dst, CbSlice src, size_t elem) {
    uint32_t n = dst.n < src.n ? dst.n : src.n;
    c->budget -= (int64_t)(n * elem / 64) + 1;
    if (n) memmove(dst.p, src.p, (size_t)n * elem);     /* an empty view may be of null, which memmove may not be given */
    return (int32_t)n;
}
/* C's text as a view: up to its zero, empty for NULL */
static inline CbSlice cb_cstr(const void *p) {
    size_t n = p ? strlen((const char *)p) : 0;
    return (CbSlice){ (void *)(uintptr_t)p, n > 0x40000000 ? 0x40000000 : (uint32_t)n };
}
/* length of the text in a byte view: up to the first zero byte */
static inline int cb_textlen(CbSlice s) {
    const uint8_t *p = (const uint8_t *)s.p;
    uint32_t n = 0;
    while (n < s.n && p[n]) n++;
    return (int)n;
}
static inline int32_t cb_heq(CbHandle a, CbHandle b) { return a.idx == b.idx && a.gen == b.gen; }
static inline int32_t cb_iabs(int32_t a) { return a < 0 ? cb_neg(a) : a; }

/* bits: of 0 there are as many zeros as it is wide */
static inline int32_t cb_clz32(uint32_t x) { return x ? __builtin_clz(x) : 32; }
static inline int32_t cb_clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }
static inline int32_t cb_ctz32(uint32_t x) { return x ? __builtin_ctz(x) : 32; }
static inline int32_t cb_ctz64(uint64_t x) { return x ? __builtin_ctzll(x) : 64; }
static inline int32_t cb_popcount32(uint32_t x) { return __builtin_popcount(x); }
static inline int32_t cb_popcount64(uint64_t x) { return __builtin_popcountll(x); }
static inline uint32_t cb_byteswap32(uint32_t x) { return __builtin_bswap32(x); }
static inline uint64_t cb_byteswap64(uint64_t x) { return __builtin_bswap64(x); }

/* numbers as bytes, low byte first: for packets and files */
static inline int32_t cb_float_bits(float f) { int32_t i; memcpy(&i, &f, 4); return i; }
static inline float cb_bits_float(int32_t i) { float f; memcpy(&f, &i, 4); return f; }
static inline int64_t cb_double_bits(double f) { int64_t i; memcpy(&i, &f, 8); return i; }
static inline double cb_bits_double(int64_t i) { double f; memcpy(&f, &i, 8); return f; }
static inline int cb_put_int(CbCtx *c, CbSlice dst, int32_t at, int32_t v) {
    (void)c;
    if (at < 0 || (int64_t)at + 4 > (int64_t)dst.n) return CB_E_BOUNDS;
    uint8_t *p = (uint8_t *)dst.p + at;
    uint32_t u = (uint32_t)v;
    p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
    return 0;
}
static inline int cb_get_int(CbCtx *c, CbSlice src, int32_t at, int32_t *out) {
    (void)c;
    if (at < 0 || (int64_t)at + 4 > (int64_t)src.n) return CB_E_BOUNDS;
    const uint8_t *p = (const uint8_t *)src.p + at;
    *out = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
    return 0;
}
static inline int cb_put_short(CbCtx *c, CbSlice dst, int32_t at, int32_t v) {
    (void)c;
    if (at < 0 || (int64_t)at + 2 > (int64_t)dst.n) return CB_E_BOUNDS;
    uint8_t *p = (uint8_t *)dst.p + at;
    p[0] = (uint8_t)v; p[1] = (uint8_t)((uint32_t)v >> 8);
    return 0;
}
static inline int cb_get_short(CbCtx *c, CbSlice src, int32_t at, int32_t *out) {
    (void)c;
    if (at < 0 || (int64_t)at + 2 > (int64_t)src.n) return CB_E_BOUNDS;
    const uint8_t *p = (const uint8_t *)src.p + at;
    *out = (int32_t)p[0] | ((int32_t)p[1] << 8);
    return 0;
}
/* the same where the place is known to be inside */
static inline int32_t cb_int_at(CbSlice s, int32_t at) {
    const uint8_t *p = (const uint8_t *)s.p + at;
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}
static inline int32_t cb_short_at(CbSlice s, int32_t at) {
    const uint8_t *p = (const uint8_t *)s.p + at;
    return (int32_t)p[0] | ((int32_t)p[1] << 8);
}
static inline void cb_int_to(CbSlice s, int32_t at, int32_t v) {
    uint8_t *p = (uint8_t *)s.p + at;
    uint32_t u = (uint32_t)v;
    p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}
static inline void cb_short_to(CbSlice s, int32_t at, int32_t v) {
    uint8_t *p = (uint8_t *)s.p + at;
    p[0] = (uint8_t)v; p[1] = (uint8_t)((uint32_t)v >> 8);
}
static inline int cb_put_float(CbCtx *c, CbSlice dst, int32_t at, float v) { return cb_put_int(c, dst, at, cb_float_bits(v)); }
static inline int cb_get_float(CbCtx *c, CbSlice src, int32_t at, float *out) {
    int32_t bits = 0;
    int e = cb_get_int(c, src, at, &bits);
    *out = cb_bits_float(bits);
    return e;
}

/* ---------- searching and comparing bytes (find, count, equal, ...) ---------- */
/* What a search reads counts towards the budget as copy does. */
#define CB_READ(c, n) ((c)->budget -= (int64_t)((n) / 64) + 1)
#ifdef __cplusplus
extern "C"
#endif
void *memmem(const void *, size_t, const void *, size_t);
/* 16 bytes at once, with nothing but what gcc and clang have on every machine */
typedef uint8_t CbV16 __attribute__((vector_size(16)));
typedef uint64_t CbV2 __attribute__((vector_size(16)));
static inline CbV16 cb_v16(const uint8_t *p) { CbV16 v; memcpy(&v, p, 16); return v; }

static inline int32_t cb_find(CbCtx *c, CbSlice v, int32_t x, int32_t from) {
    if (from < 0 || (uint32_t)from >= v.n || x < 0 || x > 255) return -1;
    const uint8_t *p = (const uint8_t *)v.p, *at = (const uint8_t *)memchr(p + from, x, v.n - (uint32_t)from);
    CB_READ(c, (at ? (uint32_t)(at - p) : v.n) - (uint32_t)from);
    return at ? (int32_t)(at - p) : -1;
}
static inline int32_t cb_find_text(CbCtx *c, CbSlice v, CbSlice t, int32_t from) {
    if (from < 0 || (uint32_t)from > v.n || t.n > v.n - (uint32_t)from) return -1;
    if (!t.n) return from;
    const uint8_t *p = (const uint8_t *)v.p, *at = (const uint8_t *)memmem(p + from, v.n - (uint32_t)from, t.p, t.n);
    CB_READ(c, (at ? (uint32_t)(at - p) : v.n) - (uint32_t)from + t.n);
    return at ? (int32_t)(at - p) : -1;
}
/* Where the first byte from `from` on is that is in `set` (in: 1) or is not (in: 0); v.n if there is none. */
static __attribute__((noinline, unused)) uint32_t cb_scan(CbCtx *c, CbSlice v, CbSlice set, uint32_t from, int in) {
    const uint8_t *p = (const uint8_t *)v.p, *s = (const uint8_t *)set.p;
    uint32_t i = from;
    if (set.n <= 4) {
        uint8_t a = s[0], b = s[set.n > 1], d = s[set.n > 2 ? 2 : 0], e = s[set.n > 3 ? 3 : 0];
        CbV16 va = (CbV16){ 0 } + a, vb = (CbV16){ 0 } + b, vd = (CbV16){ 0 } + d, ve = (CbV16){ 0 } + e;
        while (i < v.n) {
            uint32_t at = v.n - i >= 16 || v.n < 16 ? i : v.n - 16, over = i - at;      /* the last ones with some before them */
            if (v.n < 16) {
                for (; i < v.n; i++) if ((p[i] == a || p[i] == b || p[i] == d || p[i] == e) == in) break;
                break;
            }
            CbV16 x = cb_v16(p + at), hit = (CbV16)(x == va) | (CbV16)(x == vb) | (CbV16)(x == vd) | (CbV16)(x == ve);
            CbV2 w = (CbV2)(in ? hit : ~hit);
            uint64_t lo = over >= 8 ? 0 : w[0] >> over * 8 << over * 8, hi = over > 8 ? w[1] >> (over - 8) * 8 << (over - 8) * 8 : w[1];
            if (lo | hi) { i = at + (uint32_t)(lo ? __builtin_ctzll(lo) : 64 + __builtin_ctzll(hi)) / 8; break; }
            i = at + 16;
        }
    } else {
        uint64_t has[4] = { 0 };
        for (uint32_t k = 0; k < set.n; k++) has[s[k] >> 6] |= 1ull << (s[k] & 63);
        for (; i < v.n; i++) if ((int)(has[p[i] >> 6] >> (p[i] & 63) & 1) == in) break;
        CB_READ(c, (int64_t)set.n * 16);
    }
    CB_READ(c, (int64_t)(i - from) * 4);
    return i;
}
/* A set that is written down is compared in place, byte by byte, for the first few: mostly there is one soon. */
static inline __attribute__((always_inline)) uint32_t cb_scan_in(CbCtx *c, CbSlice v, CbSlice set, uint32_t from, int in) {
    if (__builtin_constant_p(set.n) && set.n <= 4) {
        const uint8_t *p = (const uint8_t *)v.p, *s = (const uint8_t *)set.p;
        uint32_t to = v.n - from > 12 ? from + 12 : v.n;
        for (; from < to; from++) {
            uint8_t x = p[from];
            if ((x == s[0] || (set.n > 1 && x == s[1]) || (set.n > 2 && x == s[2]) || (set.n > 3 && x == s[3])) == in) return from;
        }
        if (from == v.n) return from;
    }
    return cb_scan(c, v, set, from, in);
}
/* The same with a set known to the compiler, as a bit for each byte; made where the program is written (emit.c). */
static __attribute__((noinline, unused)) uint32_t cb_scan_map(CbCtx *c, CbSlice v, const uint64_t *has, uint32_t from, int in) {
    const uint8_t *p = (const uint8_t *)v.p;
    uint32_t i = from;
    for (; i < v.n; i++) if ((int)(has[p[i] >> 6] >> (p[i] & 63) & 1) == in) break;
    CB_READ(c, (int64_t)(i - from) * 4);
    return i;
}
static inline __attribute__((always_inline)) uint32_t cb_scan_map_in(CbCtx *c, CbSlice v, const uint64_t *has, uint32_t from, int in) {
    const uint8_t *p = (const uint8_t *)v.p;
    uint32_t to = v.n - from > 12 ? from + 12 : v.n;
    for (; from < to; from++) if ((int)(has[p[from] >> 6] >> (p[from] & 63) & 1) == in) return from;
    return from == v.n ? from : cb_scan_map(c, v, has, from, in);
}
static inline int32_t cb_find_any_map(CbCtx *c, CbSlice v, const uint64_t *has, int32_t from) {
    if (from < 0 || (uint32_t)from >= v.n) return -1;
    uint32_t i = cb_scan_map_in(c, v, has, (uint32_t)from, 1);
    return i < v.n ? (int32_t)i : -1;
}
static inline int32_t cb_skip_map(CbCtx *c, CbSlice v, const uint64_t *has, int32_t from) {
    uint32_t at = from < 0 ? 0 : (uint32_t)from;
    return at >= v.n ? (int32_t)v.n : (int32_t)cb_scan_map_in(c, v, has, at, 0);
}
static inline int32_t cb_find_any(CbCtx *c, CbSlice v, CbSlice set, int32_t from) {
    if (from < 0 || (uint32_t)from >= v.n || !set.n) return -1;
    uint32_t i = cb_scan_in(c, v, set, (uint32_t)from, 1);
    return i < v.n ? (int32_t)i : -1;
}
static inline int32_t cb_skip(CbCtx *c, CbSlice v, CbSlice set, int32_t from) {
    uint32_t at = from < 0 ? 0 : (uint32_t)from;
    if (at >= v.n) return (int32_t)v.n;
    return (int32_t)(set.n ? cb_scan_in(c, v, set, at, 0) : at);
}
static inline int32_t cb_count(CbCtx *c, CbSlice v, int32_t x) {
    if (x < 0 || x > 255) return 0;
    const uint8_t *p = (const uint8_t *)v.p;
    uint32_t i = 0;
    uint64_t n = 0;
    CB_READ(c, v.n);
    if (v.n < 16) {
        for (; i < v.n; i++) n += p[i] == x;
        return (int32_t)n;
    }
    CbV16 want = (CbV16){ 0 } + (uint8_t)x;
    while (v.n - i >= 16) {
        CbV16 some = { 0 };
        uint32_t to = v.n - i >= 255 * 16 ? i + 255 * 16 : i + (v.n - i) / 16 * 16;
        for (; i < to; i += 16) some -= (CbV16)(cb_v16(p + i) == want);
        CbV2 w = (CbV2)some, low = (CbV2){ 0 } + 0x00ff00ff00ff00ffull;
        w = (w & low) + (w >> 8 & low);         /* eight sums of two, below 511 */
        n += ((w[0] * 0x0001000100010001ull) >> 48) + ((w[1] * 0x0001000100010001ull) >> 48);
    }
    for (; i < v.n; i++) n += p[i] == x;
    return (int32_t)n;
}
static inline int cb_equal(CbCtx *c, CbSlice a, CbSlice b) {
    if (a.n != b.n) return 0;
    CB_READ(c, b.n);
    return !b.n || !memcmp(a.p, b.p, b.n);
}
static inline int32_t cb_compare(CbCtx *c, CbSlice a, CbSlice b) {
    uint32_t n = a.n < b.n ? a.n : b.n;
    CB_READ(c, n);
    int d = n ? memcmp(a.p, b.p, n) : 0;
    return d ? (d < 0 ? -1 : 1) : a.n == b.n ? 0 : a.n < b.n ? -1 : 1;
}
static inline int cb_starts(CbCtx *c, CbSlice v, CbSlice t) {
    CB_READ(c, t.n);
    return !t.n || (v.n >= t.n && !memcmp(v.p, t.p, t.n));
}
static inline int cb_ends(CbCtx *c, CbSlice v, CbSlice t) {
    CB_READ(c, t.n);
    return !t.n || (v.n >= t.n && !memcmp((const uint8_t *)v.p + (v.n - t.n), t.p, t.n));
}
/* A to Z are a to z here; every other byte is itself */
static inline uint64_t cb_low8(uint64_t w) {
    uint64_t low = w & 0x7f7f7f7f7f7f7f7full, up = (low + 0x3f3f3f3f3f3f3f3full) & ~(low + 0x2525252525252525ull) & ~w & 0x8080808080808080ull;
    return w | up >> 2;
}
/* not zero where they differ: by more than 0x20, or by that and it is no letter */
static inline CbV16 cb_differ_nocase(const uint8_t *p, const uint8_t *q) {
    CbV16 x = cb_v16(p), d = x ^ cb_v16(q), same = (CbV16)(d == 0x20) & (CbV16)((CbV16)((x | 0x20) - 'a') < 26);
    return d & ~same;
}
static inline int cb_none16(CbV16 v) { CbV2 w = (CbV2)v; return !(w[0] | w[1]); }
static inline int cb_equal_nocase(CbCtx *c, CbSlice a, CbSlice b) {
    if (a.n != b.n) return 0;
    const uint8_t *p = (const uint8_t *)a.p, *q = (const uint8_t *)b.p;
    uint32_t i = 0;
    CB_READ(c, a.n);
    if (a.n >= 16) {
        for (; a.n - i >= 64; i += 64)
            if (!cb_none16(cb_differ_nocase(p + i, q + i) | cb_differ_nocase(p + i + 16, q + i + 16) | cb_differ_nocase(p + i + 32, q + i + 32) | cb_differ_nocase(p + i + 48, q + i + 48))) return 0;
        for (; a.n - i >= 16; i += 16) if (!cb_none16(cb_differ_nocase(p + i, q + i))) return 0;
        return i == a.n || cb_none16(cb_differ_nocase(p + a.n - 16, q + a.n - 16));        /* the last ones, some of them again */
    }
    for (; a.n - i >= 8; i += 8) {
        uint64_t x, y;
        memcpy(&x, p + i, 8);
        memcpy(&y, q + i, 8);
        if (x != y && cb_low8(x) != cb_low8(y)) return 0;
    }
    if (i == a.n) return 1;
    if (a.n >= 8) {             /* the last eight, some of them again */
        uint64_t x, y;
        memcpy(&x, p + a.n - 8, 8);
        memcpy(&y, q + a.n - 8, 8);
        return cb_low8(x) == cb_low8(y);
    }
    uint64_t x, y;
    if (a.n >= 4) {
        uint32_t w[4];
        memcpy(w, p, 4);
        memcpy(w + 1, p + a.n - 4, 4);
        memcpy(w + 2, q, 4);
        memcpy(w + 3, q + a.n - 4, 4);
        x = (uint64_t)w[0] << 32 | w[1];
        y = (uint64_t)w[2] << 32 | w[3];
    } else {
        x = (uint64_t)p[0] << 16 | (uint64_t)p[a.n / 2] << 8 | p[a.n - 1];
        y = (uint64_t)q[0] << 16 | (uint64_t)q[a.n / 2] << 8 | q[a.n - 1];
    }
    return cb_low8(x) == cb_low8(y);
}

#endif
