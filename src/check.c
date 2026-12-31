#include "cbang.h"
#include "cinc.h"
#include "rt.h"

#define DEFAULT_DEPTH 1000
#define MAX_ARRAY (1 << 27)

static Type t_long = { TY_LONG }, t_double = { TY_DOUBLE }, t_uint = { TY_UINT }, t_ulong = { TY_ULONG },
            t_short = { TY_SHORT }, t_ushort = { TY_USHORT }, t_sbyte = { TY_SBYTE };
static Type t_void = { TY_VOID }, t_int = { TY_INT }, t_float = { TY_FLOAT }, t_bool = { TY_BOOL },
            t_err = { TY_ERR }, t_str = { TY_STR }, t_null = { TY_NULL }, t_bad = { TY_BAD }, t_byte = { TY_BYTE };
/* views of the element types the floor deals in */
static Type v_text = { TY_SLICE, .elem = &t_byte, .readonly = 1 }, v_bytes = { TY_SLICE, .elem = &t_byte },
            v_cfloats = { TY_SLICE, .elem = &t_float, .readonly = 1 }, v_cints = { TY_SLICE, .elem = &t_int, .readonly = 1 },
            v_floats = { TY_SLICE, .elem = &t_float }, v_ints = { TY_SLICE, .elem = &t_int };

Type *ty_prim(int kind) {
    switch (kind) {
    case TY_VOID: return &t_void;
    case TY_INT: return &t_int;
    case TY_LONG: return &t_long;
    case TY_UINT: return &t_uint;
    case TY_ULONG: return &t_ulong;
    case TY_SHORT: return &t_short;
    case TY_USHORT: return &t_ushort;
    case TY_SBYTE: return &t_sbyte;
    case TY_DOUBLE: return &t_double;
    case TY_FLOAT: return &t_float;
    case TY_BOOL: return &t_bool;
    case TY_ERR: return &t_err;
    case TY_STR: return &t_str;
    case TY_NULL: return &t_null;
    case TY_BYTE: return &t_byte;
    default: return &t_bad;
    }
}

int cb_number_name(const char *name) {
    static const struct { const char *name; int kind; } names[] = { { "long", TY_LONG }, { "double", TY_DOUBLE }, { "uint", TY_UINT },
        { "ulong", TY_ULONG }, { "short", TY_SHORT }, { "ushort", TY_USHORT }, { "sbyte", TY_SBYTE } };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(name, names[i].name)) return names[i].kind;
    return 0;
}

static const char *array_suffix(Type **base) {
    Buf b = { 0 };
    while ((*base)->kind == TY_ARRAY || (*base)->kind == TY_VECTOR) {
        if ((*base)->kind == TY_VECTOR) buf_puts(&b, "[*]");
        else buf_printf(&b, "[%d]", (*base)->count);
        *base = (*base)->elem;
    }
    return b.p;
}

const char *type_str(Type *t) {
    if (!t) return "?";
    switch (t->kind) {
    case TY_VOID: return "void";
    case TY_INT: return "int";
    case TY_LONG: return "long";
    case TY_UINT: return "uint";
    case TY_ULONG: return "ulong";
    case TY_SHORT: return "short";
    case TY_USHORT: return "ushort";
    case TY_SBYTE: return "sbyte";
    case TY_DOUBLE: return "double";
    case TY_FLOAT: return "float";
    case TY_BOOL: return "bool";
    case TY_ERR: return "Error";
    case TY_STR: return "string";
    case TY_NULL: return "null";
    case TY_CFUNC: {
        if (t->name) return t->name;
        const char *s = xfmt("%s(*)(", type_str(t->elem));
        for (int i = 0; i < t->nparams; i++) s = xfmt("%s%s%s", s, i ? ", " : "", type_str(t->params[i]));
        return xfmt("%s%s)", s, t->variadic ? ", ..." : "");
    }
    case TY_COTHER: return "a type that C! does not have";
    case TY_ENUM: return t->ed->name;
    case TY_STRUCT: return t->sd->name;
    case TY_HANDLE: return xfmt("%s@", t->sd->name);
    case TY_PTR: return t->readonly && t->elem->kind == TY_PTR ? xfmt("%s const*", type_str(t->elem)) : xfmt("%s%s*", t->readonly ? "const " : "", type_str(t->elem));
    case TY_ARRAY: case TY_VECTOR: {
        const char *suffix = array_suffix(&t);
        return xfmt("%s%s", type_str(t), suffix);
    }
    case TY_BYTE: return "byte";
    case TY_SLICE:
        if (t->readonly && !t->one && t->elem->kind == TY_PTR && t->elem->readonly) return xfmt("%s const[]", type_str(t->elem));
        return xfmt(t->one ? "%s%s&" : "%s%s[]", t->readonly ? "const " : "", type_str(t->elem));
    case TY_NAMED: return t->is_handle ? xfmt("%s@", t->name) : t->name;
    default: return "<error>";
    }
}

static const Builtin builtins[] = {
    { "width", "i", "c->host->width(c)" },
    { "height", "i", "c->host->height(c)" },
    { "clear", "vi", "c->host->clear(c, %s)" },
    { "pixel", "viii", "c->host->pixel(c, %s)" },
    { "rect", "viiiii", "c->host->rect(c, %s)" },
    { "key", "bi", "(c->host->key(c, %s) != 0)" },
    { "mouse_x", "i", "c->host->mouse_x(c)" },
    { "mouse_y", "i", "c->host->mouse_y(c)" },
    { "mouse_down", "b", "(c->host->mouse_down(c) != 0)" },
    { "key_pressed", "bi", "(c->host->key_pressed(c, %s) != 0)" },
    { "key_released", "bi", "(c->host->key_released(c, %s) != 0)" },
    { "key_typed", "bi", "(c->host->key_typed(c, %s) != 0)" },
    { "key_pos", "bi", "(c->host->key_pos(c, %s) != 0)" },
    { "key_pos_pressed", "bi", "(c->host->key_pos_pressed(c, %s) != 0)" },
    { "key_pos_released", "bi", "(c->host->key_pos_released(c, %s) != 0)" },
    { "text_input", "iS", NULL, "text_input", 0 },
    { "mouse_button", "bi", "(c->host->mouse_button(c, %s) != 0)" },
    { "mouse_pressed", "bi", "(c->host->mouse_pressed(c, %s) != 0)" },
    { "mouse_released", "bi", "(c->host->mouse_released(c, %s) != 0)" },
    { "mouse_u", "f", NULL, "mouse_u", 0 },
    { "mouse_v", "f", NULL, "mouse_v", 0 },
    { "mouse_inside", "b", "(c->host->mouse_inside(c) != 0)" },
    { "mouse_dx", "f", NULL, "mouse_dx", 0 },
    { "mouse_dy", "f", NULL, "mouse_dy", 0 },
    { "wheel_x", "f", NULL, "wheel_x", 0 },
    { "wheel_y", "f", NULL, "wheel_y", 0 },
    { "mouse_capture", "vb", NULL, "mouse_capture", 0 },
    { "mouse_show", "vb", NULL, "mouse_show", 0 },
    { "window_focused", "b", "(c->host->window_focused(c) != 0)" },
    { "time_ms", "i", "c->host->time_ms(c)" },
    { "rand", "i", "c->host->rand(c)" },
    { "sqrt", "ff", "sqrtf(%s)", .wide_cfmt = "sqrt(%s)", .pure = 1 },
    { "sin", "ff", "sinf(%s)", .wide_cfmt = "sin(%s)", .pure = 1 },
    { "cos", "ff", "cosf(%s)", .wide_cfmt = "cos(%s)", .pure = 1 },
    { "atan2", "fff", "atan2f(%s)", .wide_cfmt = "atan2(%s)", .pure = 1 },
    { "floor", "ff", "floorf(%s)", .wide_cfmt = "floor(%s)", .pure = 1 },
    { "fabs", "ff", "fabsf(%s)", .wide_cfmt = "fabs(%s)", .pure = 1 },
    { "abs", "ii", "cb_iabs(%s)", .wide_cfmt = "cb_labs(%s)", .pure = 1 },
    { "tan", "ff", "tanf(%s)", .wide_cfmt = "tan(%s)", .pure = 1 },
    { "asin", "ff", "asinf(%s)", .wide_cfmt = "asin(%s)", .pure = 1 },
    { "acos", "ff", "acosf(%s)", .wide_cfmt = "acos(%s)", .pure = 1 },
    { "atan", "ff", "atanf(%s)", .wide_cfmt = "atan(%s)", .pure = 1 },
    { "pow", "fff", "powf(%s)", .wide_cfmt = "pow(%s)", .pure = 1 },
    { "exp", "ff", "expf(%s)", .wide_cfmt = "exp(%s)", .pure = 1 },
    { "log", "ff", "logf(%s)", .wide_cfmt = "log(%s)", .pure = 1 },
    { "log2", "ff", "log2f(%s)", .wide_cfmt = "log2(%s)", .pure = 1 },
    { "fmod", "fff", "fmodf(%s)", .wide_cfmt = "fmod(%s)", .pure = 1 },
    { "ceil", "ff", "ceilf(%s)", .wide_cfmt = "ceil(%s)", .pure = 1 },
    { "trunc", "ff", "truncf(%s)", .wide_cfmt = "trunc(%s)", .pure = 1 },
    { "cbrt", "ff", "cbrtf(%s)", .wide_cfmt = "cbrt(%s)", .pure = 1 },
    { "hypot", "fff", "hypotf(%s)", .wide_cfmt = "hypot(%s)", .pure = 1 },
    { "round", "ff", "roundf(%s)", .wide_cfmt = "round(%s)", .pure = 1 },
    { "fmin", "fff", "fminf(%s)", .wide_cfmt = "fmin(%s)", .pure = 1 },
    { "fmax", "fff", "fmaxf(%s)", .wide_cfmt = "fmax(%s)", .pure = 1 },
    { "float_bits", "if", "cb_float_bits(%s)", .pure = 1 },
    { "bits_float", "fi", "cb_bits_float(%s)", .pure = 1 },
    { "double_bits", "ld", "cb_double_bits(%s)", .pure = 1 },
    { "bits_double", "dl", "cb_bits_double(%s)", .pure = 1 },
    { "put_int", "vSii", NULL, "cb_put_int", 1, .pure = 1 },
    { "get_int", "isi", NULL, "cb_get_int", 1, .pure = 1 },
    { "put_short", "vSii", NULL, "cb_put_short", 1, .pure = 1 },
    { "get_short", "isi", NULL, "cb_get_short", 1, .pure = 1 },
    { "put_float", "vSif", NULL, "cb_put_float", 1, .pure = 1 },
    { "get_float", "fsi", NULL, "cb_get_float", 1, .pure = 1 },
    { "blit", "vIiiii", NULL, "blit", 1 },
    { "file_read", "isS", NULL, "file_read", 1 },
    { "file_write", "vssi", NULL, "file_write", 1 },
    { "file_size", "is", NULL, "file_size", 1 },
    { "asset_read", "isS", NULL, "asset_read", 1 },
    { "asset_size", "is", NULL, "asset_size", 1 },
    { "asset_version", "is", NULL, "asset_version", 0 },
    { "assets_version", "i", NULL, "assets_version", 0 },
    { "audio_rate", "i", NULL, "audio_rate", 0 },
    { "audio_queued", "i", NULL, "audio_queued", 0 },
    { "audio_push", "iF", NULL, "audio_push", 0 },
    { "gpu_ok", "b", NULL, "gpu_ok", 0 },
    { "gpu_width", "i", NULL, "gpu_width", 0 },
    { "gpu_height", "i", NULL, "gpu_height", 0 },
    { "gpu_message", "iS", NULL, "gpu_message", 0 },
    { "gpu_resize", "vii", NULL, "gpu_resize", 1 },
    { "gpu_shader", "is", NULL, "gpu_shader", 1 },
    { "gpu_buffer", "iii", NULL, "gpu_buffer", 1 },
    { "gpu_write_floats", "viiF", NULL, "gpu_write_floats", 1 },
    { "gpu_write_ints", "viiI", NULL, "gpu_write_ints", 1 },
    { "gpu_texture", "iiii", NULL, "gpu_texture", 1 },
    { "gpu_texture_write", "viI", NULL, "gpu_texture_write", 1 },
    { "gpu_pipeline", "iiIi", NULL, "gpu_pipeline", 1 },
    { "gpu_bind", "iiI", NULL, "gpu_bind", 1 },
    { "gpu_begin", "vii", NULL, "gpu_begin", 1 },
    { "gpu_resume", "vi", NULL, "gpu_resume", 1 },
    { "gpu_draw", "viiiii", NULL, "gpu_draw", 1 },
    { "gpu_draw_indexed", "viiiiii", NULL, "gpu_draw_indexed", 1 },
    { "gpu_end", "v", NULL, "gpu_end", 1 },
    { "gpu_free", "vi", NULL, "gpu_free", 1 },
    { "gpu_pipeline_with", "iiI", NULL, "gpu_pipeline_with", 1, 6 },
    { "gpu_texture_with", "iiiii", NULL, "gpu_texture_with", 1, 6 },
    { "gpu_texture_write_rect", "viiiiiI", NULL, "gpu_texture_write_rect", 1, 6 },
    { "gpu_texture_write_bytes", "vis", NULL, "gpu_texture_write_bytes", 1, 6 },
    { "gpu_texture_write_floats", "viF", NULL, "gpu_texture_write_floats", 1, 6 },
    { "gpu_begin_depth", "viii", NULL, "gpu_begin_depth", 1, 6 },
    { "gpu_resume_depth", "vii", NULL, "gpu_resume_depth", 1, 6 },
    { "gpu_begin_targets", "vIii", NULL, "gpu_begin_targets", 1, 6 },
    { "gpu_draw_instanced", "viiiiiii", NULL, "gpu_draw_instanced", 1, 6 },
    { "gpu_draw_indexed_instanced", "viiiiiiii", NULL, "gpu_draw_indexed_instanced", 1, 6 },
    { "gpu_scissor", "viiii", NULL, "gpu_scissor", 1, 6 },
    { "gpu_viewport", "viiii", NULL, "gpu_viewport", 1, 6 },
    { "gpu_compute", "ii", NULL, "gpu_compute", 1, 6 },
    { "gpu_run", "viiiii", NULL, "gpu_run", 1, 6 },
    { "gpu_read_request", "vi", NULL, "gpu_read_request", 1, 6 },
    { "gpu_read_floats", "iiiG", NULL, "gpu_read_floats", 0, 6 },
    { "gpu_read_ints", "iiiJ", NULL, "gpu_read_ints", 0, 6 },
    { "window_width", "i", NULL, "window_width", 0, 6 },
    { "window_height", "i", NULL, "window_height", 0, 6 },
    { "net_resolve", "isi", NULL, "net_resolve", 1, 7 },
    { "net_address", "iiS", NULL, "net_address", 0, 7 },
    { "net_port", "ii", NULL, "net_port", 0, 7 },
    { "net_close", "vi", NULL, "net_close", 1, 7 },
    { "udp_open", "ii", NULL, "udp_open", 1, 7 },
    { "udp_send", "viisi", NULL, "udp_send", 1, 7 },
    { "udp_recv", "iiS", NULL, "udp_recv", 1, 7 },
    { "udp_from", "ii", NULL, "udp_from", 0, 7 },
    { "tcp_listen", "ii", NULL, "tcp_listen", 1, 7 },
    { "tcp_accept", "ii", NULL, "tcp_accept", 1, 7 },
    { "tcp_connect", "ii", NULL, "tcp_connect", 1, 7 },
    { "tcp_state", "ii", NULL, "tcp_state", 0, 7 },
    { "tcp_send", "iisi", NULL, "tcp_send", 1, 7 },
    { "tcp_recv", "iiS", NULL, "tcp_recv", 1, 7 },
    { "tcp_peer", "ii", NULL, "tcp_peer", 0, 7 },
    { "source_write", "vssi", NULL, "source_write", 1, 7 },
    { "source_read", "isS", NULL, "source_read", 1, 7 },
    { "source_size", "is", NULL, "source_size", 1, 7 },
    { "source_remove", "vs", NULL, "source_remove", 1, 7 },
    { "source_apply", "v", NULL, "source_apply", 1, 7 },
    { "source_state", "i", NULL, "source_state", 0, 7 },
    { "source_message", "iS", NULL, "source_message", 0, 7 },
    { "gpu_antialias", "vb", NULL, "gpu_antialias", 1, 7 },
    { "gpu_texture_write_layer", "viiI", NULL, "gpu_texture_write_layer", 1, 7 },
    { "gpu_draw_from", "viiiiiiii", NULL, "gpu_draw_from", 1, 8 },
    { "gpu_draw_indexed_from", "viiiiiiiiii", NULL, "gpu_draw_indexed_from", 1, 8 },
    { "gpu_draw_list", "viiiiIi", NULL, "gpu_draw_list", 1, 8 },
    { "gpu_draw_indexed_list", "viiiiiIi", NULL, "gpu_draw_indexed_list", 1, 8 },
    { "gpu_texture_array", "iiiii", NULL, "gpu_texture_array", 1, 8 },
    { "file_remove", "vs", NULL, "file_remove", 1, 8 },
    { "tick_rate", "i", NULL, "tick_rate", 0, 8 },
    { "local_connect", "is", NULL, "local_connect", 1, 9 },
    { "local_listen", "is", NULL, "local_listen", 1, 9 },
    { "env_read", "isS", NULL, "env_read", 0, 9 },
    { "gpu_texture_3d", "iiiiii", NULL, "gpu_texture_3d", 1, 10 },
    { "gpu_busy", "b", NULL, "gpu_busy", 0, 11 },
    { "budget_left", "i", "(c->budget <= 0 ? 0 : c->budget > INT32_MAX ? INT32_MAX : (int32_t)c->budget)" },
    { "tick_us", "i", NULL, "tick_us", 0, 12 },
    { "gpu_show", "b", NULL, "gpu_show", 0, 13 },
    { "ticks_behind", "i", NULL, "ticks_behind", 0, 13 },
    { "quit", "v", NULL, "quit", 0, 14 },
    { "local_time", "vJ", NULL, "local_time", 0, 14 },
    { "restart", "v", NULL, "restart", 0, 15 },
    { "island_start", "iiWi", NULL, "island_start", 1, 16 },
    { "island_send", "viI", NULL, "island_send", 1, 16 },
    { "island_recv", "iiJ", NULL, "island_recv", 1, 16 },
    { "island_stop", "vi", NULL, "island_stop", 1, 16 },
    { "gpu_frame_us", "i", NULL, "gpu_frame_us", 0, 20 },
    { "gpu_backend", "i", NULL, "gpu_backend", 0, 20 },
    { "gpu_vendor", "i", NULL, "gpu_vendor", 0, 20 },
    { "cuda_ok", "b", NULL, "cuda_ok", 0, 20 },
    { "cuda_busy", "b", NULL, "cuda_busy", 0, 20 },
    { "cuda_message", "iS", NULL, "cuda_message", 0, 20 },
    { "cuda_buffer", "ii", NULL, "cuda_buffer", 1, 20 },
    { "cuda_free", "vi", NULL, "cuda_free", 1, 20 },
    { "cuda_write_ints", "viiI", NULL, "cuda_write_ints", 1, 20 },
    { "cuda_write_floats", "viiF", NULL, "cuda_write_floats", 1, 20 },
    { "cuda_kernel", "is", NULL, "cuda_kernel", 1, 20 },
    { "cuda_dispatch", "viIi", NULL, "cuda_dispatch", 1, 20 },
    { "cuda_run", "viiiii", NULL, "cuda_run", 1, 20 },
    { "cuda_read_request", "vi", NULL, "cuda_read_request", 1, 20 },
    { "cuda_read_ints", "iiiJ", NULL, "cuda_read_ints", 0, 20 },
    { "cuda_read_floats", "iiiG", NULL, "cuda_read_floats", 0, 20 },
    { "gpu_draw_counted", "viiiiiiiii", NULL, "gpu_draw_counted", 1, 21 },
    { "gpu_begin_over", "vIii", NULL, "gpu_begin_over", 1, 22 },
    { "gpu_forget", "vi", NULL, "gpu_forget", 1, 22 },
    { "pty_open", "isisisii", NULL, "pty_open", 1, 23 },
    { "pty_read", "iiS", NULL, "pty_read", 1, 23 },
    { "pty_write", "iisi", NULL, "pty_write", 1, 23 },
    { "pty_resize", "viiiii", NULL, "pty_resize", 1, 23 },
    { "pty_state", "ii", NULL, "pty_state", 0, 23 },
    { "pty_status", "ii", NULL, "pty_status", 0, 23 },
    { "pty_pid", "ii", NULL, "pty_pid", 0, 23 },
    { "pty_dir", "iiS", NULL, "pty_dir", 0, 23 },
    { "pty_close", "vi", NULL, "pty_close", 1, 23 },
    { "input_next", "bJ", NULL, "input_next", 0, 23 },
    { "clip_write", "vissi", NULL, "clip_write", 1, 23 },
    { "clip_request", "vis", NULL, "clip_request", 1, 23 },
    { "clip_state", "i", NULL, "clip_state", 0, 23 },
    { "clip_size", "i", NULL, "clip_size", 0, 23 },
    { "clip_read", "iiS", NULL, "clip_read", 0, 23 },
    { "window_title", "vs", NULL, "window_title", 0, 23 },
    { "window_attention", "v", NULL, "window_attention", 0, 23 },
    { "window_scale", "f", NULL, "window_scale", 0, 23 },
    { "window_id", "i", NULL, "window_id", 0, 23 },
    { "copy_number", "i", NULL, "copy_number", 0, 23 },
    { "mouse_shape", "vi", NULL, "mouse_shape", 0, 23 },
    { "prop_set", "vss", NULL, "prop_set", 1, 23 },
    { "prop_read", "isS", NULL, "prop_read", 0, 23 },
    { "prop_version", "is", NULL, "prop_version", 0, 23 },
    { "arg_count", "i", NULL, "arg_count", 0, 23 },
    { "arg_read", "iiS", NULL, "arg_read", 1, 23 },
    { "tick_wait", "vi", NULL, "tick_wait", 0, 23 },
    { "time_us", "l", NULL, "time_us", 0, 23 },
    { "random_bytes", "vS", NULL, "random_bytes", 1, 24 },
    { "utc_ms", "l", NULL, "utc_ms", 0, 24 },
    { "term_ok", "b", NULL, "term_ok", 0, 24 },
    { "term_cols", "i", NULL, "term_cols", 0, 24 },
    { "term_rows", "i", NULL, "term_rows", 0, 24 },
    { "term_width", "i", NULL, "term_width", 0, 24 },
    { "term_height", "i", NULL, "term_height", 0, 24 },
    { "term_read", "iS", NULL, "term_read", 1, 24 },
    { "term_write", "isi", NULL, "term_write", 1, 24 },
    { "term_queued", "i", NULL, "term_queued", 0, 24 },
    { "term_at_end", "vsi", NULL, "term_at_end", 1, 24 },
    { "decoder_open", "iisi", NULL, "decoder_open", 1, 25 },
    { "decoder_send", "visiil", NULL, "decoder_send", 1, 25 },
    { "decoder_end", "vi", NULL, "decoder_end", 1, 25 },
    { "decoder_flush", "vi", NULL, "decoder_flush", 1, 25 },
    { "decoder_state", "ii", NULL, "decoder_state", 0, 25 },
    { "decoder_errors", "ii", NULL, "decoder_errors", 0, 25 },
    { "decoder_queued", "ii", NULL, "decoder_queued", 0, 25 },
    { "decoder_ready", "ii", NULL, "decoder_ready", 0, 25 },
    { "decoder_time", "lii", NULL, "decoder_time", 1, 25 },
    { "decoder_picture", "viJ", NULL, "decoder_picture", 1, 25 },
    { "decoder_read", "iiiS", NULL, "decoder_read", 1, 25 },
    { "decoder_sound", "iiG", NULL, "decoder_sound", 1, 25 },
    { "decoder_drop", "vii", NULL, "decoder_drop", 1, 25 },
    { "decoder_close", "vi", NULL, "decoder_close", 1, 25 },
    { "disk_size", "ls", NULL, "disk_size", 1, 26 },
    { "disk_read", "islS", NULL, "disk_read", 1, 26 },
    { "tick_wait_frame", "v", NULL, "tick_wait_frame", 0, 27 },
    { "tick_wait_us", "vi", NULL, "tick_wait_us", 0, 27 },
    { "tick_early", "b", NULL, "tick_early", 0, 27 },
    { "refresh_us", "i", NULL, "refresh_us", 0, 27 },
    { "closing", "b", NULL, "closing", 0, 27 },
    { "exit_status", "vi", NULL, "exit_status", 0, 27 },
    { "window_show", "vb", NULL, "window_show", 0, 27 },
    { "window_visible", "b", NULL, "window_visible", 0, 27 },
    { "window_resize", "vii", NULL, "window_resize", 0, 27 },
    { "window_move", "vii", NULL, "window_move", 0, 27 },
    { "window_resizable", "vb", NULL, "window_resizable", 0, 27 },
    { "window_min_size", "vii", NULL, "window_min_size", 0, 27 },
    { "window_class", "vss", NULL, "window_class", 1, 27 },
    { "window_text_area", "viiii", NULL, "window_text_area", 0, 27 },
    { "compose_text", "iS", NULL, "compose_text", 0, 27 },
    { "compose_cursor", "i", NULL, "compose_cursor", 0, 27 },
    { "option_is_alt", "vb", NULL, "option_is_alt", 0, 27 },
    { "clip_version", "i", NULL, "clip_version", 0, 27 },
    { "file_names", "iS", NULL, "file_names", 0, 27 },
    { "copy_running", "bi", NULL, "copy_running", 0, 27 },
    { "pty_queued", "ii", NULL, "pty_queued", 0, 27 },
    { "frame_us", "l", NULL, "frame_us", 0, 27 },
    { "audio_unqueue", "i", NULL, "audio_unqueue", 0, 27 },
    { "file_write_later", "vssi", NULL, "file_write_later", 1, 28 },
    { "file_save_later", "vssi", NULL, "file_save_later", 1, 40 },
    { "file_writes_left", "i", NULL, "file_writes_left", 1, 28 },
    { "opus_decoder", "i", NULL, "opus_decoder", 1, 29 },
    { "opus_decode", "iisiiG", NULL, "opus_decode", 1, 29 },
    { "opus_lost", "iiiG", NULL, "opus_lost", 1, 29 },
    { "opus_encoder", "iiii", NULL, "opus_encoder", 1, 29 },
    { "opus_encode", "iiFS", NULL, "opus_encode", 1, 29 },
    { "opus_bitrate", "vii", NULL, "opus_bitrate", 1, 29 },
    { "opus_reset", "vi", NULL, "opus_reset", 1, 29 },
    { "opus_close", "vi", NULL, "opus_close", 1, 29 },
    { "mic_open", "vs", NULL, "mic_open", 1, 29 },
    { "mic_state", "i", NULL, "mic_state", 0, 29 },
    { "mic_queued", "i", NULL, "mic_queued", 0, 29 },
    { "mic_read", "iG", NULL, "mic_read", 1, 29 },
    { "mic_close", "v", NULL, "mic_close", 0, 29 },
    { "mic_count", "i", NULL, "mic_count", 0, 29 },
    { "mic_name", "iiS", NULL, "mic_name", 1, 29 },
    { "spare", "b", NULL, "spare", 0, 30 },
    { "window_opacity", "vf", NULL, "window_opacity", 0, 30 },
    { "screen_width", "i", NULL, "screen_width", 0, 30 },
    { "screen_height", "i", NULL, "screen_height", 0, 30 },
    { "process_id", "i", NULL, "process_id", 0, 30 },
    { "window_steps", "vii", NULL, "window_steps", 0, 30 },
    { "audio_delay_us", "i", NULL, "audio_delay_us", 0, 31 },
    { "audio_name", "vss", NULL, "audio_name", 1, 31 },
    { "term_suspend", "v", NULL, "term_suspend", 0, 33 },
    { "term_resumes", "i", NULL, "term_resumes", 0, 33 },
    { "tick_wait_fd", "vi", NULL, "tick_wait_fd", 0, 34 },
    { "file_lock", "bs", NULL, "file_lock", 1, 36 },
    { "file_unlock", "v", NULL, "file_unlock", 1, 36 },
    { "file_space", "l", NULL, "file_space", 1, 37 },
    { "window_fullscreen", "vb", NULL, "window_fullscreen", 0, 37 },
    { "window_is_fullscreen", "b", NULL, "window_is_fullscreen", 0, 37 },
    { "file_lock_at", "bis", NULL, "file_lock_at", 1, 38 },
    { "file_unlock_at", "vi", NULL, "file_unlock_at", 1, 38 },
    { "gpu_preparing", "i", NULL, "gpu_preparing", 0, 39 },
    { "window_tick_rate", "vi", NULL, "window_tick_rate", 0, 41 },
    { NULL, NULL, NULL }
};

/* On bytes; which of a name's is meant shows in what it is called with. A function of the program's or of C's with the name wins. */
static const Builtin on_bytes[] = {
    { "find", "isi", "cb_find(c, %s, 0)", .pure = 1 },
    { "find", "isii", "cb_find(c, %s)", .pure = 1 },
    { "find", "iss", "cb_find_text(c, %s, 0)", .pure = 1 },
    { "find", "issi", "cb_find_text(c, %s)", .pure = 1 },
    { "find_any", "iss", "cb_find_any(c, %s, 0)", .pure = 1 },
    { "find_any", "issi", "cb_find_any(c, %s)", .pure = 1 },
    { "skip", "iss", "cb_skip(c, %s, 0)", .pure = 1 },
    { "skip", "issi", "cb_skip(c, %s)", .pure = 1 },
    { "count", "isi", "cb_count(c, %s)", .pure = 1 },
    { "equal", "bss", "cb_equal(c, %s)", .pure = 1 },
    { "equal_nocase", "bss", "cb_equal_nocase(c, %s)", .pure = 1 },
    { "compare", "iss", "cb_compare(c, %s)", .pure = 1 },
    { "starts_with", "bss", "cb_starts(c, %s)", .pure = 1 },
    { "ends_with", "bss", "cb_ends(c, %s)", .pure = 1 },
    { NULL, NULL, NULL }
};

static const struct { const char *name; int code; } builtin_errors[] = {
    { "OutOfBounds", CB_E_BOUNDS }, { "DivByZero", CB_E_DIVZERO }, { "StaleHandle", CB_E_STALE },
    { "OutOfMemory", CB_E_NOMEM }, { "DepthExceeded", CB_E_DEPTH }, { "OutOfBudget", CB_E_BUDGET },
    { "NotFound", CB_E_NOTFOUND }, { "TooBig", CB_E_TOOBIG }, { "BadName", CB_E_BADNAME }, { "IoError", CB_E_IO },
    { "NoGpu", CB_E_NOGPU }, { "GpuError", CB_E_GPU }, { "BadHandle", CB_E_BADHANDLE }, { "Busy", CB_E_BUSY }, { "TooMany", CB_E_TOOMANY },
    { "NotAllowed", CB_E_NOTALLOWED },
    { NULL, 0 }
};

static const struct { const char *name; int value; } builtin_consts[] = {
    { "MOUSE_LEFT", 1 }, { "MOUSE_MIDDLE", 2 }, { "MOUSE_RIGHT", 3 }, { "MOUSE_BACK", 4 }, { "MOUSE_FORWARD", 5 },
    { "GPU_VERTEX", 1 }, { "GPU_INDEX", 2 }, { "GPU_UNIFORM", 3 }, { "GPU_NEAREST", 0 }, { "GPU_LINEAR", 1 },
    { "GPU_BLEND_NONE", 0 }, { "GPU_BLEND_ALPHA", 1 }, { "GPU_BLEND_ADD", 2 },
    { "GPU_TRIANGLES", 0 }, { "GPU_LINES", 16 }, { "GPU_POINTS", 32 }, { "GPU_TRIANGLE_STRIP", 48 }, { "GPU_LINE_STRIP", 64 },
    /* Backend 1 is retired. */
    { "GPU_METAL", 2 }, { "GPU_VULKAN", 3 },
    { "GPU_APPLE", 0x106b }, { "GPU_AMD", 0x1002 }, { "GPU_INTEL", 0x8086 }, { "GPU_NVIDIA", 0x10de },
    { "CUDA_ADD_I32", 1 }, { "CUDA_MUL_I32", 2 }, { "CUDA_ADD_F32", 3 }, { "CUDA_MUL_F32", 4 },
    { "CUDA_SCAN_U32", 5 }, { "CUDA_SORT_U32", 6 }, { "CUDA_COMPACT_U32", 7 }, { "CUDA_FRUSTUM_F32", 8 },
    { "GPU_STORAGE", 4 }, { "GPU_REPEAT", 2 }, { "GPU_MIPS", 4 },
    { "GPU_BLEND_PREMULTIPLIED", 3 }, { "GPU_BLEND_MULTIPLY", 4 },
    { "GPU_RGBA8", 1 }, { "GPU_R8", 2 }, { "GPU_RGBA16F", 3 }, { "GPU_RGBA32F", 4 }, { "GPU_R32F", 5 }, { "GPU_DEPTH", 6 },
    { "GPU_ATTRS", 1001 }, { "GPU_INSTANCE_ATTRS", 1002 }, { "GPU_BLEND", 1003 }, { "GPU_TOPOLOGY", 1004 }, { "GPU_DEPTH_TEST", 1005 },
    { "GPU_CULL", 1006 }, { "GPU_TARGETS", 1007 }, { "GPU_U32", 11 }, { "GPU_I32", 12 },
    { "GPU_DEPTH_OFF", 0 }, { "GPU_DEPTH_LESS", 1 }, { "GPU_DEPTH_READ", 2 }, { "GPU_DEPTH_LEQUAL", 3 }, { "GPU_DEPTH_EQUAL", 4 },
    { "GPU_CULL_NONE", 0 }, { "GPU_CULL_BACK", 1 }, { "GPU_CULL_FRONT", 2 },
    { "GPU_SCREEN", 0 }, { "GPU_SCREEN_DEPTH", -1 }, { "GPU_NO_SAMPLER", -1 }, { "GPU_NONE", -2 },
    { "GPU_ANTIALIAS", 8 }, { "GPU_CUBE", 16 }, { "GPU_ANISOTROPIC", 32 }, { "GPU_DEPTH_BIAS", 1008 },
    { "NET_CONNECTING", 0 }, { "NET_OPEN", 1 }, { "NET_CLOSED", 2 },
    { "SOURCE_IDLE", 0 }, { "SOURCE_APPLYING", 1 }, { "SOURCE_APPLIED", 2 }, { "SOURCE_REFUSED", 3 },
    { "PTY_RUNNING", 1 }, { "PTY_EXITED", 2 },
    { "DECODE_H264", 1 }, { "DECODE_AAC", 2 }, { "DECODE_H264_LIVE", 3 },
    { "DECODER_BUSY", 1 }, { "DECODER_IDLE", 2 }, { "DECODER_FAILED", 3 }, { "DECODER_TOO_BIG", 4 },
    { "OPUS_VOICE", 1 }, { "OPUS_MUSIC", 2 },
    { "MIC_CLOSED", 0 }, { "MIC_OPENING", 1 }, { "MIC_OPEN", 2 }, { "MIC_GONE", 3 }, { "MIC_REFUSED", 4 },
    { "INPUT_KEY", 1 }, { "INPUT_KEY_UP", 2 }, { "INPUT_TEXT", 3 }, { "INPUT_MOUSE", 4 }, { "INPUT_BUTTON", 5 }, { "INPUT_BUTTON_UP", 6 },
    { "INPUT_WHEEL", 7 }, { "INPUT_FOCUS", 8 }, { "INPUT_LOST", 9 },
    { "MOD_SHIFT", 1 }, { "MOD_CTRL", 2 }, { "MOD_ALT", 4 }, { "MOD_CMD", 8 }, { "MOD_CAPS", 16 }, { "MOD_NUM", 32 },
    { "WHEEL_STEPS", 0 }, { "WHEEL_TOUCH", 1 }, { "WHEEL_GLIDE", 2 }, { "WHEEL_END", 3 },
    { "SHAPE_ARROW", 0 }, { "SHAPE_TEXT", 1 }, { "SHAPE_HAND", 2 },
    { "CLIP_COPIED", 0 }, { "CLIP_SELECTED", 1 },
    { "CLIP_IDLE", 0 }, { "CLIP_WAITING", 1 }, { "CLIP_READY", 2 }, { "CLIP_NONE", 3 }, { NULL, 0 }
};

static Program *P;
static Func *F;
/* parallel bodies being checked, outermost first */
static Stmt *par_stack[16];
static int par_level;
static Stmt *enclosing_loop;    /* break and continue target in this job */
static void capture(Var *v, Loc loc);
static int for_header_depth;
static int unsafe_level;        /* inside unsafe code: a check nobody asked for with try or catch is not made */
static Var **scope;
static int nscope;
static int var_id;

/* ---------- lookup ---------- */
static StructDecl *find_struct(Program *p, const char *name) {
    for (int i = 0; i < p->nstructs; i++)
        if (!strcmp(p->structs[i]->name, name)) return p->structs[i];
    if (p->state && !strcmp(name, "state")) return p->state;
    return NULL;
}
static EnumDecl *find_enum(Program *p, const char *name) {
    for (int i = 0; i < p->nenums; i++)
        if (!strcmp(p->enums[i]->name, name)) return p->enums[i];
    return NULL;
}
/* Lookups by name. Functions and constants are only ever appended, so an index
 * of a program grows with it; enums are sorted once declared, so their index is
 * rebuilt then (idx_reset), and whenever the program or its counts change. */
typedef struct { NameMap m; Program *p; int n, total; } NameIdx;
static NameIdx func_idx, const_idx, enum_idx;
typedef struct { EnumDecl *ed; int val; } EnumAt;

static void idx_reset(void) {
    NameIdx *all[] = { &func_idx, &const_idx, &enum_idx };
    for (int i = 0; i < 3; i++) {
        nmap_clear(&all[i]->m);
        all[i]->p = NULL;
        all[i]->n = all[i]->total = 0;
    }
}
/* One-shot helpers and constants must not change what a name means in
 * the game. Every token from one cb_parse shares the same file pointer. */
static int migration_only(Loc def, Loc use) {
    return P->migration_file && def.file == P->migration_file && use.file != P->migration_file;
}
static Func *find_func(const char *name) {
    if (func_idx.p != P || func_idx.n > P->nfuncs) { nmap_clear(&func_idx.m); func_idx.p = P; func_idx.n = 0; }
    for (; func_idx.n < P->nfuncs; func_idx.n++) nmap_put(&func_idx.m, P->funcs[func_idx.n]->name, P->funcs[func_idx.n]);
    Func *f = nmap_get(&func_idx.m, name);
    return f && F && migration_only(f->loc, F->loc) ? NULL : f;
}
static ConstDecl *find_const(const char *name, Loc use) {
    if (const_idx.p != P || const_idx.n > P->nconsts) { nmap_clear(&const_idx.m); const_idx.p = P; const_idx.n = 0; }
    for (; const_idx.n < P->nconsts; const_idx.n++) nmap_put(&const_idx.m, P->consts[const_idx.n]->name, P->consts[const_idx.n]);
    ConstDecl *cd = nmap_get(&const_idx.m, name);
    return cd && migration_only(cd->loc, use) ? NULL : cd;
}
static Field *find_field(StructDecl *sd, const char *name) {
    if (sd->nfields < 8) {
        for (int i = 0; i < sd->nfields; i++)
            if (!strcmp(sd->fields[i]->name, name)) return sd->fields[i];
        return NULL;
    }
    if (sd->fmap_n > sd->nfields) { nmap_clear(&sd->fmap); sd->fmap_n = 0; }
    for (; sd->fmap_n < sd->nfields; sd->fmap_n++) nmap_put(&sd->fmap, sd->fields[sd->fmap_n]->name, sd->fields[sd->fmap_n]);
    return nmap_get(&sd->fmap, name);
}
/* how the program says it: a module's enum has the module in front of its members too */
static const char *member_of(const EnumDecl *ed, int i) {
    const char *in = strstr(ed->name, "::");
    return in ? xfmt("%.*s::%s", (int)(in - ed->name), ed->name, ed->members[i]) : ed->members[i];
}
static int find_enum_member(const char *name, EnumDecl **ed, int *val) {
    int total = 0;
    for (int i = 0; i < P->nenums; i++) total += P->enums[i]->n;
    if (enum_idx.p != P || enum_idx.n != P->nenums || enum_idx.total != total) {
        nmap_clear(&enum_idx.m);
        enum_idx.p = P;
        enum_idx.n = P->nenums;
        enum_idx.total = total;
        for (int i = 0; i < P->nenums; i++)
            for (int j = 0; j < P->enums[i]->n; j++) {
                EnumAt *at = xalloc(sizeof *at);
                at->ed = P->enums[i];
                at->val = j;
                nmap_put(&enum_idx.m, member_of(P->enums[i], j), at);
            }
    }
    EnumAt *at = nmap_get(&enum_idx.m, name);
    if (!at) return 0;
    *ed = at->ed;
    *val = at->val;
    return 1;
}
static int find_error(const char *name, int *code) {
    for (int i = 0; builtin_errors[i].name; i++)
        if (!strcmp(builtin_errors[i].name, name)) { *code = builtin_errors[i].code; return 1; }
    for (int i = 0; i < P->nerrors; i++)
        if (!strcmp(P->errors[i]->name, name)) { *code = P->errors[i]->code; return 1; }
    return 0;
}
static int find_builtin_const(const char *name, int *val) {
    for (int i = 0; builtin_consts[i].name; i++)
        if (!strcmp(builtin_consts[i].name, name)) { *val = builtin_consts[i].value; return 1; }
    int key = cb_key_code(name);
    if (key >= 0) { *val = key; return 1; }
    return 0;
}
static Var *find_var(const char *name) {
    for (int i = nscope - 1; i >= 0; i--)
        if (!strcmp(scope[i]->name, name)) return scope[i];
    return NULL;
}

/* ---------- constants ---------- */
typedef struct { int kind; EnumDecl *ed; int64_t i; double f; } CV;

static int integral(int kind) { return kind == TY_INT || kind == TY_LONG || kind == TY_UINT || kind == TY_ULONG; }
static int unsign(int kind) { return kind == TY_UINT || kind == TY_ULONG; }
/* kept in one or two bytes, computed with as an int */
static int small(int kind) { return kind == TY_BYTE || kind == TY_SHORT || kind == TY_USHORT || kind == TY_SBYTE; }
static int in_range(int kind, int64_t v) {
    switch (kind) {
    case TY_BYTE: return v >= 0 && v <= 255;
    case TY_SBYTE: return v >= -128 && v <= 127;
    case TY_SHORT: return v >= -32768 && v <= 32767;
    case TY_USHORT: return v >= 0 && v <= 65535;
    case TY_UINT: return v >= 0 && v <= UINT32_MAX;
    default: return 1;
    }
}
static int64_t truncated(int kind, int64_t v) {
    switch (kind) {
    case TY_BYTE: return (uint8_t)v;
    case TY_SBYTE: return (int8_t)v;
    case TY_SHORT: return (int16_t)v;
    case TY_USHORT: return (uint16_t)v;
    case TY_UINT: return (uint32_t)v;
    case TY_INT: return (int32_t)v;
    default: return v;
    }
}
static int real(int kind) { return kind == TY_FLOAT || kind == TY_DOUBLE; }
static int numeric(int kind) { return integral(kind) || real(kind); }
/* what an operator works in; TY_BAD where neither type holds both, as for int and uint */
static int common_kind(int a, int b) {
    if (a == TY_DOUBLE || b == TY_DOUBLE) return TY_DOUBLE;
    if (unsign(a) || unsign(b)) {
        if (a == TY_FLOAT || b == TY_FLOAT) return TY_DOUBLE;
        if (a == b) return a;
        int other = a == TY_UINT ? b : b == TY_UINT ? a : TY_BAD;
        return other == TY_LONG || other == TY_ULONG ? other : TY_BAD;
    }
    if (a == TY_LONG || b == TY_LONG) return a == TY_FLOAT || b == TY_FLOAT ? TY_DOUBLE : TY_LONG;
    return a == TY_FLOAT || b == TY_FLOAT ? TY_FLOAT : TY_INT;
}

/* C reads 0.1 as a double. In a file that knows C, where code comes from C, one that is rounded to a
 * float on its way to a double has to say so. */
static void not_short(const Expr *e) {
    while (e->kind == EX_UNARY || e->kind == EX_CAST) {
        if (e->kind == EX_CAST && e->cast_to->kind != TY_DOUBLE) return;
        e = e->a;
    }
    if (e->kind != EX_FLOAT || !e->hex || !cinc_at(P, e->loc)) return;
    diag(e->loc, "%.7g is a float here, which cuts it to %.17g before it becomes a double: write it with a d (or an f, if that is meant)", e->fval, e->fval);
}

/* Initializers are folded before function bodies are checked. Casts obey the same rules in both. */
static int scalar_cast(int from, int to) {
    if (integral(to)) return numeric(from) || from == TY_BOOL || from == TY_ENUM || from == TY_ERR || small(from);
    if (real(to)) return numeric(from) || small(from);
    if (to == TY_BOOL || small(to)) return integral(from) || from == TY_BOOL || small(from);
    return 0;
}

static double as_double(CV v) {
    if (v.kind == TY_FLOAT) return cb_d2f(v.f);
    if (v.kind == TY_ULONG) return (double)(uint64_t)v.i;
    return v.kind == TY_DOUBLE ? v.f : (double)v.i;
}

/* a whole constant where an unsigned type is wanted: one that is not negative, or a hex literal for its bits */
static int unsigned_const(int kind, Expr *e, CV *cv) {
    if (!unsign(kind) || (cv->kind != TY_INT && cv->kind != TY_LONG)) return 0;
    if (cv->i < 0 && e->kind == EX_INT && e->hex) cv->i = (uint32_t)cv->i;
    if (cv->i < 0 || !in_range(kind, cv->i)) return 0;
    cv->kind = kind;
    return 1;
}

/* A constant can widen wherever a variable can, including uint to either 64-bit type. */
static int integer_const(int kind, Expr *e, CV *cv) {
    if (integral(kind) && integral(cv->kind) && common_kind(kind, cv->kind) == kind) return 1;
    return unsigned_const(kind, e, cv);
}

static int const_eval(Expr *e, CV *out, int quiet);
static Type *resolve_type(Program *p, Type *t, int allow_void);

static void resolve_const(Program *p, ConstDecl *cd);
static int const_ident(Expr *e, CV *out, int quiet) {
    ConstDecl *cd = find_const(e->name, e->loc);
    int v;
    EnumDecl *ed;
    if (cd && cd->table) return 0;
    if (cd) {
        if (!cd->resolved && quiet) return 0;
        resolve_const(P, cd);
        out->kind = cd->type->kind;
        out->i = cd->i;
        out->f = cd->f;
        return 1;
    }
    /* As in cx, a global wins over an enum member, Error or built-in.
     * Never prove an index or a divisor using the hidden constant. */
    if ((F && find_var(e->name)) || (P->state && find_field(P->state, e->name))) return 0;
    if (find_enum_member(e->name, &ed, &v)) { out->kind = TY_ENUM; out->ed = ed; out->i = v; return 1; }
    if (find_error(e->name, &v)) { out->kind = TY_ERR; out->i = v; return 1; }
    if (find_builtin_const(e->name, &v)) { out->kind = TY_INT; out->i = v; return 1; }
    CName *n = cinc_name(P, e->loc, e->name);
    if (n && (n->kind == CN_INT || n->kind == CN_REAL)) { out->kind = n->type->kind; out->i = n->i; out->f = n->f; return 1; }
    return 0;
}

static int const_eval(Expr *e, CV *out, int quiet) {
    CV a, b;
    memset(out, 0, sizeof *out);
    switch (e->kind) {
    case EX_LONG:
        /* After type checking, named uint and ulong constants are EX_LONG too. */
        out->kind = e->type ? e->type->kind : TY_LONG;
        out->i = e->ival;
        return 1;
    case EX_DOUBLE: out->kind = TY_DOUBLE; out->f = e->fval; return 1;
    case EX_INT: out->kind = TY_INT; out->i = (int32_t)e->ival; return 1;
    case EX_FLOAT: out->kind = TY_FLOAT; out->f = e->fval; return 1;
    case EX_BOOL: out->kind = TY_BOOL; out->i = e->ival; return 1;
    case EX_IDENT:
        if (e->ident_kind == ID_ENUM && e->type && e->type->kind == TY_ENUM) {
            out->kind = TY_ENUM; out->ed = e->type->ed; out->i = e->ival; return 1;
        }
        if (e->ident_kind == ID_ERR && e->type && e->type->kind == TY_ERR) {
            out->kind = TY_ERR; out->i = e->ival; return 1;
        }
        if (const_ident(e, out, quiet)) return 1;
        break;
    case EX_CAST:
        if (e->cast_to->kind == TY_NAMED) resolve_type(P, e->cast_to, 0);
        if (!const_eval(e->a, &a, quiet)) return 0;
        out->kind = e->cast_to->kind;
        if (!scalar_cast(a.kind, out->kind)) {
            if (!quiet) diag(e->loc, "cannot cast %s to %s", a.ed ? a.ed->name : type_str(ty_prim(a.kind)), type_str(e->cast_to));
            return 0;
        }
        if (out->kind == TY_BOOL) { out->i = a.i != 0; return 1; }
        if (out->kind == TY_DOUBLE) { out->f = as_double(a); return 1; }
        if (out->kind == TY_FLOAT) {
            out->f = a.kind == TY_LONG ? (float)a.i : a.kind == TY_ULONG ? (float)(uint64_t)a.i : cb_d2f(as_double(a));
            return 1;
        }
        if (out->kind == TY_UINT) { out->i = real(a.kind) ? cb_d2u(as_double(a)) : (uint32_t)a.i; return 1; }
        if (out->kind == TY_ULONG) { out->i = real(a.kind) ? (int64_t)cb_d2ul(as_double(a)) : a.i; return 1; }
        if (out->kind == TY_LONG) {
            out->i = real(a.kind) ? cb_d2l(as_double(a)) : a.i;
            return 1;
        }
        if (out->kind == TY_INT) {
            out->i = real(a.kind) ? cb_f2i(as_double(a)) : (int32_t)a.i;
            return 1;
        }
        if (small(out->kind)) {
            out->i = truncated(out->kind, a.i);
            out->kind = TY_INT;
            return 1;
        }
        break;
    case EX_UNARY:
        if (!const_eval(e->a, &a, quiet)) return 0;
        *out = a;
        if (e->op[0] == '-' && a.kind == TY_INT) { out->i = cb_neg((int32_t)a.i); return 1; }
        if (e->op[0] == '-' && a.kind == TY_LONG) { out->i = cb_lneg(a.i); return 1; }
        if (e->op[0] == '~' && a.kind == TY_LONG) { out->i = ~a.i; return 1; }
        if (e->op[0] == '-' && unsign(a.kind)) { out->i = truncated(a.kind, cb_lneg(a.i)); return 1; }
        if (e->op[0] == '~' && unsign(a.kind)) { out->i = truncated(a.kind, ~a.i); return 1; }
        if (e->op[0] == '-' && real(a.kind)) { out->f = -a.f; return 1; }
        if (e->op[0] == '~' && a.kind == TY_INT) { out->i = ~(int32_t)a.i; return 1; }
        if (e->op[0] == '!' && a.kind == TY_BOOL) { out->i = !a.i; return 1; }
        break;
    case EX_BINARY: {
        if (!const_eval(e->a, &a, quiet) || !const_eval(e->b, &b, quiet)) return 0;
        const char *op = e->op;
        int shift = !strcmp(op, "<<") || !strcmp(op, ">>");
        if (shift && (!integral(a.kind) || !integral(b.kind))) {
            if (!quiet) diag(e->loc, "'%s' needs integers on both sides", op);
            return 0;
        }
        if (!numeric(a.kind) || !numeric(b.kind)) break;
        out->kind = shift && (unsign(a.kind) || unsign(b.kind)) ? a.kind : common_kind(a.kind, b.kind);
        /* As in common_number, a fitting constant only decides the type if there is no common one. */
        if (out->kind == TY_BAD) {
            if (unsigned_const(a.kind, e->b, &b)) out->kind = a.kind;
            else if (unsigned_const(b.kind, e->a, &a)) out->kind = b.kind;
            else break;
        }
        if (out->kind == TY_DOUBLE && !quiet) { not_short(e->a); not_short(e->b); }
        if (unsign(out->kind)) {
            uint64_t x = (uint64_t)a.i, y = (uint64_t)b.i, r = 0;
            uint64_t bits = out->kind == TY_UINT ? 31 : 63;
            if (!strcmp(op, "+")) r = x + y;
            else if (!strcmp(op, "-")) r = x - y;
            else if (!strcmp(op, "*")) r = x * y;
            else if (!strcmp(op, "/") || !strcmp(op, "%")) {
                if (y == 0) { if (!quiet) diag(e->loc, "division by zero in a constant"); return 0; }
                r = op[0] == '/' ? x / y : x % y;
            }
            else if (!strcmp(op, "<<")) r = x << (y & bits);
            else if (!strcmp(op, ">>")) r = x >> (y & bits);
            else if (!strcmp(op, "&")) r = x & y;
            else if (!strcmp(op, "|")) r = x | y;
            else if (!strcmp(op, "^")) r = x ^ y;
            else break;
            out->i = truncated(out->kind, (int64_t)r);
            return 1;
        }
        if (integral(out->kind)) {
            int wide = out->kind == TY_LONG;
            int64_t x = a.i, y = b.i;
            if (!strcmp(op, "+")) out->i = wide ? cb_ladd(x, y) : cb_add(x, y);
            else if (!strcmp(op, "-")) out->i = wide ? cb_lsub(x, y) : cb_sub(x, y);
            else if (!strcmp(op, "*")) out->i = wide ? cb_lmul(x, y) : cb_mul(x, y);
            else if (!strcmp(op, "/") || !strcmp(op, "%")) {
                if (y == 0) { if (!quiet) diag(e->loc, "division by zero in a constant"); return 0; }
                if (op[0] == '/') out->i = wide ? cb_ldiv(x, y) : cb_div(x, y);
                else out->i = wide ? cb_lmod(x, y) : cb_mod(x, y);
            }
            else if (!strcmp(op, "<<")) out->i = wide ? cb_lshl(x, y) : cb_shl(x, y);
            else if (!strcmp(op, ">>")) out->i = wide ? cb_lshr(x, y) : cb_shr(x, y);
            else if (!strcmp(op, "&")) out->i = x & y;
            else if (!strcmp(op, "|")) out->i = x | y;
            else if (!strcmp(op, "^")) out->i = x ^ y;
            else break;
            return 1;
        }
        double x = as_double(a), y = as_double(b);
        int wide = out->kind == TY_DOUBLE;
        if (!strcmp(op, "+")) out->f = wide ? x + y : (float)x + (float)y;
        else if (!strcmp(op, "-")) out->f = wide ? x - y : (float)x - (float)y;
        else if (!strcmp(op, "*")) out->f = wide ? x * y : (float)x * (float)y;
        else if (!strcmp(op, "/")) out->f = wide ? x / y : (float)x / (float)y;
        else break;
        return 1;
    }
    default:
        break;
    }
    if (!quiet) diag(e->loc, "this must be a constant known at compile time");
    return 0;
}

/* ---------- types ---------- */
static int type_eq(Type *a, Type *b);
static int type_eq(Type *a, Type *b) {
    if (a->kind != b->kind) return 0;
    switch (a->kind) {
    case TY_STRUCT: case TY_HANDLE: return a->sd == b->sd || (a->sd->vector && b->sd->vector && !strcmp(a->sd->vector, b->sd->vector));
    case TY_ENUM: return a->ed == b->ed;
    case TY_ARRAY: return a->count == b->count && type_eq(a->elem, b->elem);
    case TY_SLICE: case TY_PTR: return a->readonly == b->readonly && a->one == b->one && type_eq(a->elem, b->elem);
    case TY_CFUNC:
        if (a->nparams != b->nparams || a->variadic != b->variadic || !type_eq(a->elem, b->elem)) return 0;
        for (int i = 0; i < a->nparams; i++) if (!type_eq(a->params[i], b->params[i])) return 0;
        return 1;
    default: return 1;
    }
}

static int views_ok;    /* set while resolving parameter types */

/* a program whose memory holds pointers leaves where they lie what they may point to (layout.c) */
static void points_to(Type *elem) {
    while (elem->kind == TY_ARRAY) elem = elem->elem;
    if (elem->kind == TY_STRUCT) elem->sd->pointed = 1;
}

/* memory that `new` did not make is used as elem: what lies in the spare room of a struct in it is anybody's guess */
static void uncleared(Type *elem, Loc loc) {
    while (elem->kind == TY_ARRAY) elem = elem->elem;
    if (elem->kind != TY_STRUCT || elem->sd->uncleared) return;
    elem->sd->uncleared = 1;
    elem->sd->uncleared_at = loc;
}

static int holds_pointer(Type *t) {
    while (t->kind == TY_ARRAY || t->kind == TY_VECTOR) t = t->elem;
    return t->kind == TY_PTR;
}

static Type *resolve_type(Program *p, Type *t, int allow_void) {
    switch (t->kind) {
    case TY_NAMED: {
        StructDecl *sd = NULL;
        for (int i = 0; i < p->nstructs; i++)
            if (!strcmp(p->structs[i]->name, t->name)) sd = p->structs[i];
        EnumDecl *ed = find_enum(p, t->name);
        if (sd) { t->kind = t->is_handle ? TY_HANDLE : TY_STRUCT; t->sd = sd; }
        else if (ed) {
            if (t->is_handle) { diag(t->loc, "'%s' is an enum; only structs can be referenced with '@'", t->name); t->kind = TY_BAD; }
            else { t->kind = TY_ENUM; t->ed = ed; }
        } else if (!t->is_handle && cb_number_name(t->name)) t->kind = cb_number_name(t->name);
        else {
            int handle = t->is_handle;
            const char *name = t->name;
            if (!cinc_type(p, t)) { diag(t->loc, "unknown type '%s'", name); t->kind = TY_BAD; }
            else if (handle) { diag(t->loc, "'%s' is C's: point to it with %s*", name, name); t->kind = TY_BAD; }
        }
        return t;
    }
    case TY_VECTOR:
        resolve_type(p, t->elem, 0);
        return t;
    case TY_ARRAY: {
        resolve_type(p, t->elem, 0);
        CV cv;
        if (t->count_expr && t->count == 0) {
            Program *save = P;
            P = p;
            if (const_eval(t->count_expr, &cv, 0)) {
                if (cv.kind != TY_INT || cv.i <= 0 || cv.i > MAX_ARRAY) {
                    diag(t->loc, "array length must be an int between 1 and %d", MAX_ARRAY);
                    t->count = MAX_ARRAY;
                } else t->count = (int)cv.i;
            } else t->count = MAX_ARRAY;
            P = save;
        }
        int product = 1;
        for (Type *d = t; d->kind == TY_ARRAY && d->count > 0; d = d->elem) {
            if (product > MAX_ARRAY / d->count) {
                diag(t->loc, "an array can have at most %d elements in all dimensions together", MAX_ARRAY);
                break;
            }
            product *= d->count;
        }
        return t;
    }
    case TY_PTR:
        {
            int views = views_ok;
            views_ok = 0;
            resolve_type(p, t->elem, 1);
            views_ok = views;
            if (t->elem->kind == TY_CFUNC && t->elem->bare) {
                Loc loc = t->loc;
                *t = *t->elem;
                t->loc = loc;
                t->bare = 0;
                t->name = t->name ? xfmt("%s *", t->name) : NULL;
                return t;
            }
            points_to(t->elem);
        }
        return t;
    case TY_VOID:
        if (!allow_void) { diag(t->loc, "'void' is only valid as a return type"); t->kind = TY_BAD; }
        return t;
    case TY_SLICE:
        if (!views_ok) {
            if (t->one) diag(t->loc, "`%s&` exists only as a function parameter; keep a %s, or where it is", type_str(t->elem), type_str(t->elem));
            else diag(t->loc, "a view like `%s[]` exists only as a function parameter; memory holds arrays of a fixed length", type_str(t->elem));
            t->kind = TY_BAD;
            return t;
        }
        views_ok = 0;
        resolve_type(p, t->elem, 0);
        views_ok = 1;
        if (t->elem->kind == TY_ARRAY) { diag(t->loc, "a view has one dimension"); t->kind = TY_BAD; }
        return t;
    default:
        return t;
    }
}

/* a value of a struct of C's, not only a pointer to it: what is in it has to be known here */
static int whole(Type *t, Loc loc) {
    while (t->kind == TY_ARRAY) t = t->elem;
    if (t->kind == TY_CFUNC && t->bare) { diag(loc, "%s is a function: point to it with %s*", type_str(t), type_str(t)); return 0; }
    return t->kind != TY_STRUCT || !t->sd->c_key || cinc_open(P, loc, t->sd);
}

static const char *short_path(const char *file) { const char *at = file ? strstr(file, "/changeable/") : NULL; return at ? at + strlen("/changeable/") : file; }

static void context(int bit) { if (F) F->ctx |= bit; }

/* ---------- expressions ---------- */
static void need(int cov, Loc loc, const char *what) {
    context(2);
    if (!cov)
        diag(loc, "%s can fail: add 'try' to pass the Error to the caller, or 'catch' to handle it", what);
}

/* What a whole number can be, as far as it is plain to see: x & 15, a byte, u % 10, u >> 28, and sums of such. */
static int seen_range(Expr *e, int64_t *lo, int64_t *hi) {
    CV cv;
    int64_t a, b, c, d;
    Type *t = e->type;
    if (!t || !(integral(t->kind) || small(t->kind))) return 0;
    if (const_eval(e, &cv, 1) && integral(cv.kind)) { if (cv.kind == TY_ULONG && cv.i < 0) return 0; *lo = *hi = cv.i; return 1; }
    int64_t most = t->kind == TY_BYTE ? 255 : t->kind == TY_USHORT ? 65535 : t->kind == TY_SHORT ? 32767 : t->kind == TY_SBYTE ? 127 : t->kind == TY_UINT ? (int64_t)UINT32_MAX : t->kind == TY_INT ? INT32_MAX : -1;
    if (e->kind == EX_TRY) return seen_range(e->a, lo, hi);
    if (e->kind == EX_CAST && e->a->type && seen_range(e->a, &a, &b) && a >= 0 && b <= INT32_MAX && (most < 0 || b <= most)) { *lo = a; *hi = b; return 1; }
    if (e->kind == EX_CALL && e->special == SP_MIN && seen_range(e->args[0], &a, &b) && seen_range(e->args[1], &c, &d)) { *lo = a < c ? a : c; *hi = b < d ? b : d; return 1; }
    if (e->kind == EX_COND && seen_range(e->b, &a, &b) && seen_range(e->c, &c, &d)) { *lo = a < c ? a : c; *hi = b > d ? b : d; return 1; }
    if (e->kind == EX_BINARY) {
        const char *op = e->op;
        int left = seen_range(e->a, &a, &b), right = seen_range(e->b, &c, &d);
        if (!strcmp(op, "&") && ((left && a >= 0) || (right && c >= 0))) {
            *lo = 0;
            *hi = !left || a < 0 ? d : !right || c < 0 ? b : b < d ? b : d;
            return 1;
        }
        if (!strcmp(op, "%") && right && c > 0 && (unsign(t->kind) || (left && a >= 0))) { *lo = 0; *hi = d - 1; return 1; }
        if (!strcmp(op, ">>") && left && a >= 0 && right && c == d && c >= 0 && c < 32) { *lo = a >> c; *hi = b >> c; return 1; }
        if (!strcmp(op, ">>") && t->kind == TY_ULONG && right && c == d && c > 0 && c < 64) { *lo = 0; *hi = (int64_t)(UINT64_MAX >> c); return 1; }
        if (left && right && a >= 0 && c >= 0 && b <= INT32_MAX && d <= INT32_MAX) {
            int64_t from, to;
            if (!strcmp(op, "+")) { from = a + c; to = b + d; }
            else if (!strcmp(op, "*")) { from = a * c; to = b * d; }
            else if (!strcmp(op, "-")) { from = a - d; to = b - c; }
            else if (!strcmp(op, "/") && c > 0) { from = a / d; to = b / c; }
            else goto kind;
            if (from >= (unsign(t->kind) ? 0 : INT32_MIN) && to <= INT32_MAX) { *lo = from; *hi = to; return 1; }
        }
    }
kind:
    if (t->kind == TY_BYTE || t->kind == TY_USHORT || t->kind == TY_UINT) { *lo = 0; *hi = most; return 1; }
    return 0;
}

/* A test the language makes: in unsafe code only where try or catch asks for it. */
static int need_check(int cov, Loc loc, const char *what) {
    if (!cov && unsafe_level) return 1;
    need(cov, loc, what);
    return 0;
}

static void only_unsafe(Loc loc, const char *what) {
    if (!unsafe_level) diag(loc, "%s belongs in unsafe code: `unsafe { ... }`, or a function that starts with unsafe", what);
}

static Type *cx(Expr *e, int cov);

static Expr *wrap_cast(Expr *e, Type *to) {
    Expr *c = xalloc(sizeof *c);
    c->kind = EX_CAST;
    c->loc = e->loc;
    c->cast_to = to;
    c->type = to;
    c->a = e;
    return c;
}

static Type *decay(Expr **pe);
static int is_lvalue(Expr *e, int report);
static int is_lvalue_path(Expr *e);
static int written_here(Expr *e, Loc loc);
static void kept(Expr *e, int view);
static void kept_array(Expr *e, Type *pointer);

static Expr *view_of(Expr *e, Type *want) {
    kept(e, 1);
    Expr *v = xalloc(sizeof *v);
    v->kind = EX_VIEW;
    v->loc = e->loc;
    v->a = e;
    v->type = want;
    return v;
}

/* the name of a parameter `T& x` is what it refers to: the one element of a view */
static Type *what_it_is(Expr *e) {
    Expr *view = xalloc(sizeof *view), *first = xalloc(sizeof *first);
    *view = *e;
    view->type = e->var->type;
    first->kind = EX_INT;
    first->loc = e->loc;
    first->type = &t_int;
    e->kind = EX_INDEX;
    e->a = view;
    e->b = first;
    e->unchecked = 1;
    return view->type->elem;
}

/* something in memory, for a parameter `T& x` */
static int coerce_one(Expr **pe, Type *want, int report) {
    Expr *e = *pe;
    if (!type_eq(e->type, want->elem)) return 0;
    if (!is_lvalue_path(e)) {
        if (report) diag(e->loc, "a %s refers to something in memory: a variable, a field or an element", type_str(want));
        return report;
    }
    if (e->kind == EX_FIELD && e->field->how == CH_RAW) {
        if (report) diag(e->loc, "%s.%s is a bit-field, volatile or atomic: nothing can refer to it", e->sd->name, e->name);
        return report;
    }
    if (!want->readonly) {
        if (!is_lvalue(e, report)) return report;
        if (!written_here(e, e->loc)) return report;
    }
    *pe = view_of(e, want);
    return 1;
}

/* turn an array, another view or a string literal into the view `want` */
static int coerce_view(Expr **pe, Type *want, int report) {
    Expr *e = *pe;
    Type *have = e->type;
    if (want->one) return coerce_one(pe, want, report);
    if (have->kind == TY_SLICE) {
        if (!type_eq(have->elem, want->elem)) return 0;
        if (have->readonly && !want->readonly) {
            if (report) diag(e->loc, "this is a const view and cannot be passed where it would be written to");
            return report;
        }
        return 1;
    }
    if (have->kind != TY_ARRAY || !type_eq(have->elem, want->elem)) return 0;
    if (!is_lvalue(e, 0)) {
        if (want->readonly && is_lvalue_path(e)) { /* a read-only array is fine for a const view */ }
        else {
            if (report) diag(e->loc, want->readonly ? "only an array held in a variable, field or global can be passed as a view"
                                                    : "this array is read-only and cannot be passed where it would be written to");
            return report;
        }
    }
    *pe = view_of(e, want);
    return 1;
}

static const char *old_name(StructDecl *sd) {
    return sd->renamed_from ? sd->renamed_from->name : sd->name;
}

/* Until it has a type, null is emitted as a handle. A pointer context
 * must reach the literals too, without losing a condition or a catch. */
static void type_null(Expr *e, Type *t) {
    e->type = t;
    if (e->kind == EX_COND) {
        type_null(e->b, t);
        type_null(e->c, t);
    } else if (e->kind == EX_CATCH || e->kind == EX_TRY) {
        type_null(e->a, t);
        if (e->kind == EX_CATCH) type_null(e->b, t);
    }
}

/* make *pe usable where `want` is expected; returns 0 on mismatch */
static int coerce(Expr **pe, Type *want) {
    Expr *e = *pe;
    Type *have = e->type;
    if (!have || have->kind == TY_BAD || want->kind == TY_BAD) return 1;
    if (type_eq(have, want)) return 1;
    if (numeric(want->kind) && numeric(have->kind) && common_kind(want->kind, have->kind) == want->kind) {
        if (want->kind == TY_DOUBLE) not_short(e);
        *pe = wrap_cast(e, want);
        return 1;
    }
    if (unsign(want->kind)) {
        CV cv;
        Type *from = have->kind == TY_INT && e->kind == EX_CAST ? e->a->type : have;     /* a byte or ushort, also once promoted */
        if (from && (from->kind == TY_BYTE || from->kind == TY_USHORT)) { *pe = wrap_cast(e, want); return 1; }
        if (integral(have->kind) && const_eval(e, &cv, 1) && unsigned_const(want->kind, e, &cv)) {
            /* An unsuffixed hex literal supplies 32 bits, even beside a ulong. */
            if (want->kind == TY_ULONG && e->kind == EX_INT && e->hex) e = wrap_cast(e, &t_uint);
            *pe = wrap_cast(e, want);
            return 1;
        }
        return 0;
    }
    if (numeric(want->kind) && small(have->kind)) {
        *pe = wrap_cast(wrap_cast(e, &t_int), want);
        return 1;
    }
    if (small(want->kind) && have->kind == TY_INT) {
        /* only constants that fit convert silently */
        CV cv;
        if (const_eval(e, &cv, 1) && cv.kind == TY_INT && in_range(want->kind, cv.i)) { *pe = wrap_cast(e, want); return 1; }
        return 0;
    }
    if (want->kind == TY_SLICE) return coerce_view(pe, want, 1);
    if ((want->kind == TY_HANDLE || want->kind == TY_CFUNC || want->kind == TY_PTR) && have->kind == TY_NULL) { type_null(e, want); return 1; }
    if (want->kind == TY_PTR) {
        if (have->kind == TY_PTR) {
            if (have->readonly && !want->readonly) return 0;
            if (want->elem->kind != TY_VOID && !type_eq(want->elem, have->elem)) return 0;
            *pe = wrap_cast(e, want);
            return 1;
        }
        /* an array or a view gives the address of its first element, a literal that of its first byte (a zero follows the last) */
        if ((have->kind == TY_ARRAY || have->kind == TY_SLICE) && (want->elem->kind == TY_VOID || type_eq(want->elem, have->elem))) {
            if (!want->readonly && (have->kind == TY_SLICE ? have->readonly : !is_lvalue(e, 0))) return 0;
            if (have->kind == TY_ARRAY && !is_lvalue_path(e)) return 0;
            kept_array(e, want);
            *pe = wrap_cast(e, want);
            return 1;
        }
        return 0;
    }
    if (want->kind == TY_HANDLE && have->kind == TY_HANDLE && have->sd->is_old &&
        !strcmp(have->sd->name, old_name(want->sd))) return 1;
    return 0;
}

static int is_numeric(Type *t) { return numeric(t->kind); }

static Type *common_number(Expr **a, Expr **b) {
    int ka = (*a)->type->kind, kb = (*b)->type->kind;
    Type *t = ty_prim(common_kind(ka, kb));
    if (t->kind == TY_BAD) {
        Expr **uns = ka == TY_ULONG || (ka == TY_UINT && kb != TY_ULONG) ? a : b, **other = uns == a ? b : a;
        t = (*uns)->type;
        if (!coerce(other, t)) {
            diag((*other)->loc, "%s and %s have no common type: cast one of them", type_str((*a)->type), type_str((*b)->type));
            *other = wrap_cast(*other, t);
        }
        return t;
    }
    coerce(a, t);
    coerce(b, t);
    return t;
}

/* Neither arm of ?: or catch may discard the other's const. This
 * concerns only the outer pointer or view, never its element type. */
static Type *common_access(Expr **a, Expr **b) {
    Type *x = (*a)->type, *y = (*b)->type;
    if (x->kind == TY_PTR && y->kind == TY_PTR && type_eq(x->elem, y->elem)) {
        Type *t = x->readonly ? x : y;
        coerce(a, t);
        coerce(b, t);
        return t;
    }
    if (x->kind != TY_SLICE && y->kind != TY_SLICE) return NULL;
    if ((x->kind != TY_SLICE && x->kind != TY_ARRAY) ||
        (y->kind != TY_SLICE && y->kind != TY_ARRAY) ||
        x->one || y->one || !type_eq(x->elem, y->elem)) return NULL;

    Type *view = x->kind == TY_SLICE ? x : y;
    if (x->kind == TY_SLICE && y->kind == TY_SLICE) return x->readonly ? x : y;
    Expr **array = x->kind == TY_ARRAY ? a : b;
    if (!view->readonly && !is_lvalue(*array, 0)) {
        Type *ro = xalloc(sizeof *ro);
        *ro = *view;
        ro->readonly = 1;
        view = ro;
    }
    return coerce_view(array, view, 1) ? view : NULL;
}

static int nonzero(Expr *e) {
    CV cv;
    return const_eval(e, &cv, 1) && integral(cv.kind) && cv.i != 0;
}

/* a byte or a short takes part in arithmetic as an int */
static Type *promote(Expr **pe) {
    if ((*pe)->type && small((*pe)->type->kind)) *pe = wrap_cast(*pe, &t_int);
    return (*pe)->type;
}

/* names a place in memory, whether or not it may be written */
static int is_lvalue_path(Expr *e) {
    switch (e->kind) {
    case EX_IDENT: return e->ident_kind == ID_GLOBAL || e->ident_kind == ID_VAR || e->ident_kind == ID_TABLE || (e->ident_kind == ID_C && e->cn->lvalue);
    case EX_FIELD: if (e->field && e->field->how == CH_FIRST) return 0;
        return e->via_handle || e->via_ptr || is_lvalue_path(e->a);
    case EX_INDEX:
        /* Even a computed view refers to storage owned by the caller. */
        if (e->a->type && (e->a->type->kind == TY_PTR || e->a->type->kind == TY_SLICE)) return 1;
        return is_lvalue_path(e->a);
    case EX_DEREF: return 1;
    default: return 0;
    }
}

static int through_pointer(Expr *e, Type *t, int report) {
    if (t->readonly && report) diag(e->loc, "this pointer is const and cannot be written through");
    return !t->readonly;
}

static int c_struct(Type *t) {
    while (t && t->kind == TY_ARRAY) t = t->elem;
    return t && t->kind == TY_STRUCT && t->sd->c_key;
}

/* Whether writing e changes a struct of C's that a reference or a view leads
 * to: C trusts what is in there, so only unsafe code writes it. One in this
 * program's own variables, globals and pools is C!'s. */
static int is_cs(Expr *e) {
    int c = c_struct(e->type);
    for (;;) {
        if (e->kind == EX_FIELD) {
            if (e->via_handle || e->via_ptr) return 0;
            c |= e->sd && e->sd->c_key;
        } else if (e->kind == EX_INDEX) {
            if (e->a->type && e->a->type->kind == TY_SLICE) return c;
            if (e->a->type && e->a->type->kind == TY_PTR) return 0;
        } else return 0;
        e = e->a;
    }
}

static int is_lvalue(Expr *e, int report) {
    if (!unsafe_level && !c_struct(e->type) && is_cs(e)) {      /* a whole one may be passed on: who gets it has the same rule */
        if (report) only_unsafe(e->loc, "writing a struct of C's");
        return 0;
    }
    switch (e->kind) {
    case EX_IDENT:
        if (e->ident_kind == ID_GLOBAL) return 1;
        if (e->ident_kind == ID_VAR) {
            if (e->var->readonly) { if (report) diag(e->loc, "'%s' is read-only", e->name); return 0; }
            return 1;
        }
        if (e->ident_kind == ID_C && e->cn->lvalue) {
            if (e->cn->readonly && report) diag(e->loc, "'%s' is const", e->name);
            return !e->cn->readonly;
        }
        if (e->ident_kind == ID_TABLE) { if (report) diag(e->loc, "'%s' is constant", e->name); return 0; }
        break;
    case EX_FIELD:
        if (e->field && (e->field->fixed || e->field->how == CH_FIRST)) { if (report) diag(e->loc, "%s.%s is %s", e->sd->name, e->name, e->field->fixed ? "const" : "an array"); return 0; }
        if (e->via_handle) {
            if (!e->sd->is_old) return 1;
            if (report) diag(e->loc, "objects in the running program are read-only");
            return 0;
        }
        if (e->via_ptr) return through_pointer(e, e->a->type, report);
        return is_lvalue(e->a, report);
    case EX_DEREF:
        return through_pointer(e, e->a->type, report);
    case EX_INDEX:
        if (e->a->type && e->a->type->kind == TY_PTR) return through_pointer(e, e->a->type, report);
        if (e->a->type && e->a->type->kind == TY_SLICE) {
            if (e->a->type->readonly && report) {
                if (e->a->type->one) diag(e->loc, "'%s' is const", e->a->name);
                else diag(e->loc, "this view is const and cannot be written through");
            }
            return !e->a->type->readonly;
        }
        return is_lvalue(e->a, report);
    default:
        break;
    }
    if (report) diag(e->loc, "this cannot be assigned to");
    return 0;
}

/* The address of the place e names may be kept: what holds it stays where it
 * is (layout.c), if this program's memory holds pointers. With `view`, only a
 * view of it is passed, which counts if any function makes a view a pointer. */
static void kept(Expr *e, int view) {
    for (;;) {
        StructDecl *sd = NULL;
        switch (e->kind) {
        case EX_IDENT:
            if (e->ident_kind != ID_GLOBAL) return;
            if (view) e->field->viewed = 1;
            else e->field->pinned = 1;
            return;
        case EX_FIELD:
            if (e->via_ptr) return;
            sd = e->sd;
            if (view) sd->viewed = 1;
            else sd->pointed = 1;
            if (e->via_handle) return;
            e = e->a;
            break;
        case EX_INDEX:
            if (e->a->type && e->a->type->kind == TY_PTR) return;
            if (e->a->type && e->a->type->kind == TY_SLICE) { if (!view) P->view_pointers = 1; return; }
            e = e->a;
            break;
        default: return;
        }
    }
}

/* the array or view e becomes a pointer to its first element */
static void kept_array(Expr *e, Type *pointer) {
    points_to(pointer->elem);
    if (e->type->kind == TY_SLICE) P->view_pointers = 1;
    else kept(e, 0);
}

static void add_callee(Func *callee) {
    if (!F) return;
    for (int i = 0; i < F->ncallees; i++)
        if (F->callees[i] == callee) return;
    PUSH(F->callees, F->ncallees, callee);
}

static Type *sig_type(char c) {
    switch (c) {
    case 'i': return &t_int;
    case 'l': return &t_long;
    case 'f': return &t_float;
    case 'd': return &t_double;
    case 'b': return &t_bool;
    case 's': return &v_text;
    case 'S': return &v_bytes;
    case 'F': return &v_cfloats;
    case 'I': return &v_cints;
    case 'G': return &v_floats;
    case 'J': return &v_ints;
    default: return &t_void;
    }
}

/* A helper runs in the ordinary (new) type universe. Only the migration
 * body itself may inspect old pools. Mark effects during checking, then walk
 * the resolved call graph once, including recursive components. */
static void impure(const char *what) {
    if (F && !F->impure) F->impure = what;
}

static void check_helper(Func *f) {
    if (f->helper_checked) return;
    f->helper_checked = 1;
    if (f->recursive) P->migration_v2 = 1;
    if (!f->is_migrate && f->impure) diag(f->loc, "migration helper '%s' is not pure: uses %s", f->name, f->impure);
    for (int i = 0; i < f->ncallees; i++) check_helper(f->callees[i]);
}

static Program *pool_schema(void) {
    context(2);
    if (F && F->is_migrate) {
        P->migration_v2 = 1;
        return P->old;
    }
    impure("a pool");
    return P;
}

static void warm_forbid(const char *what) {
    if (F && !F->warm_forbidden) F->warm_forbidden = what;
}

static void check_warm(Func *f) {
    if (f->warm_checked) return;
    f->warm_checked = 1;
    /* Older holders have gpu_backend in live code but not in the
     * private host that runs an asset recipe. */
    if (f->warm_backend && P->floor_needed < 39) {
        P->floor_needed = 39;
        P->floor_needed_by = "gpu_backend in cbang_prewarm";
    }
    if (f->warm_forbidden)
        diag(f->loc, "cbang_prewarm cannot use %s (in %s)", f->warm_forbidden, f->name);
    for (int i = 0; i < f->ncallees; i++) check_warm(f->callees[i]);
}

/* Worker code has private globals, pools, a clock and a pair of queues.
 * A new device is game-only unless explicitly admitted here. */
static void game_only(Loc loc, const char *what) {
    if (F && !F->game_only) { F->game_only = what; F->game_only_at = loc; }
}

static void check_island(Func *f) {
    if (f->island_checked) return;
    f->island_checked = 1;
    if (f->game_only)
        diag(f->game_only_at, "island workers cannot use %s (in %s)", f->game_only, f->name);
    for (int i = 0; i < f->ncallees; i++) check_island(f->callees[i]);
}

/* `f(&a[i], n) catch ...` in unsafe code: the catch is for f, and a[i] is not read. It may lie at the end of a. */
static void address_only(Expr *e) {
    while (e->kind == EX_CAST) e = e->a;
    if (e->kind != EX_ADDR) return;
    for (e = e->a; e->kind == EX_INDEX || (e->kind == EX_FIELD && !e->via_ptr && !e->via_handle); e = e->a) {
        if (e->kind == EX_FIELD) continue;
        if (!e->static_ok) e->unchecked = 1;
        if (e->a->type->kind != TY_ARRAY) return;       /* what comes before is read */
    }
}

static void check_args(Expr *e, Func *fn, int cov) {
    if (fn->variadic && e->nargs > fn->nparams) {
        for (int k = fn->nparams; k < e->nargs; k++) {
            cx(e->args[k], cov);
            Type *t = promote(&e->args[k]);
            if (e->args[k]->kind == EX_STR || t->kind == TY_ARRAY || t->kind == TY_SLICE) {
                Type *pt = xalloc(sizeof *pt);
                pt->kind = TY_PTR;
                pt->elem = t->elem;
                pt->readonly = 1;
                coerce(&e->args[k], pt);
            } else if (t->kind == TY_FLOAT) coerce(&e->args[k], &t_double);
            else if (!is_numeric(t) && t->kind != TY_PTR && t->kind != TY_BOOL && t->kind != TY_ENUM && t->kind != TY_BAD && t->kind != TY_CFUNC)
                diag(e->args[k]->loc, "%s cannot be passed through ...", type_str(t));
        }
    } else if (e->nargs != fn->nparams)
        diag(e->loc, "%s takes %d argument%s, not %d", fn->name, fn->nparams, fn->nparams == 1 ? "" : "s", e->nargs);
    int rest = fn->variadic ? fn->nparams : e->nargs;       /* those after them are done above, and once is all */
    for (int k = 0; k < e->nargs && k < rest; k++) {
        cx(e->args[k], cov);
        if (unsafe_level) address_only(e->args[k]);
        if (k < fn->nparams && !coerce(&e->args[k], fn->params[k]->type))
            diag(e->args[k]->loc, "argument %d of %s must be %s, not %s", k + 1, fn->name,
                 type_str(fn->params[k]->type), type_str(e->args[k]->type));
    }
}

/* a call through a pointer to a function of C's */
static Type *check_through(Expr *e, Type *t, int cov) {
    only_unsafe(e->loc, "calling a function of C's");
    if (t->kind != TY_CFUNC) {
        if (t->kind != TY_BAD) diag(e->loc, "%s is not a function", type_str(t));
        for (int k = 0; k < e->nargs; k++) cx(e->args[k], 1);
        return &t_bad;
    }
    Func *fn = xalloc(sizeof *fn);
    fn->name = e->a->name ? e->a->name : "this function";
    fn->index = -1;
    fn->c = t->c;
    fn->through = 1;
    fn->is_extern = fn->is_unsafe = 1;
    fn->ret = t->elem;
    fn->variadic = t->variadic;
    for (int i = 0; i < t->nparams; i++) {
        Var *v = xalloc(sizeof *v);
        v->type = t->params[i];
        PUSH(fn->params, fn->nparams, v);
    }
    e->fn = fn;
    check_args(e, fn, cov);
    return t->elem;
}

/* The pointer that C gets for a function. */
static Type *function_type(Func *fn) {
    Type *t = xalloc(sizeof *t);
    t->kind = TY_CFUNC;
    t->elem = fn->ret;
    t->variadic = fn->variadic;
    for (int i = 0; i < fn->nparams; i++) {
        Type *a = fn->params[i]->type;
        if (a->kind == TY_SLICE) {          /* C passes a pointer and a length */
            Type *p = xalloc(sizeof *p);
            p->kind = TY_PTR;
            p->elem = a->elem;
            p->readonly = a->readonly;
            PUSH(t->params, t->nparams, p);
            a = ty_prim(TY_ULONG);
        }
        PUSH(t->params, t->nparams, a);
    }
    return t;
}

static Type *check_call(Expr *e, int cov) {
    Var *through = P->nincs ? find_var(e->name) : NULL;
    if (through && through->type && through->type->kind == TY_CFUNC) {
        e->kind = EX_CALLP;
        e->a = xalloc(sizeof *e->a);
        e->a->kind = EX_IDENT;
        e->a->loc = e->loc;
        e->a->name = e->name;
        return check_through(e, cx(e->a, cov), cov);
    }
    if (!strcmp(e->name, "view") && e->nargs == 2 && !find_func(e->name)) {
        only_unsafe(e->loc, "view(p, n)");
        cx(e->args[0], cov);
        Type *t = decay(&e->args[0]), *tn = cx(e->args[1], cov);
        if (t->kind == TY_BAD || tn->kind == TY_BAD) return &t_bad;
        if (t->kind != TY_PTR || t->elem->kind == TY_VOID) { diag(e->loc, "view(p, n) takes a pointer to the first element and how many there are, not %s", type_str(t)); return &t_bad; }
        if (!coerce(&e->args[1], &t_int)) diag(e->args[1]->loc, "a view has an int as its length, not %s: write (int)n", type_str(tn));
        Type *v = xalloc(sizeof *v);
        v->kind = TY_SLICE;
        v->elem = t->elem;
        v->readonly = t->readonly;
        e->special = SP_VIEW;
        return v;
    }
    if (!strcmp(e->name, "text") && e->nargs == 1 && !find_func(e->name) && !cinc_name(P, e->loc, e->name)) {
        static const Builtin b = { "text", "sp", "cb_cstr(%s)", .pure = 1 };
        only_unsafe(e->loc, "text(p)");
        cx(e->args[0], cov);
        Type *t = decay(&e->args[0]);
        if (t->kind == TY_BAD) return &t_bad;
        if (t->kind != TY_PTR || (t->elem->kind != TY_BYTE && t->elem->kind != TY_SBYTE)) { diag(e->loc, "text(p) takes a pointer to bytes that end with a zero, not %s", type_str(t)); return &t_bad; }
        e->bi = &b;
        return &v_text;
    }
    if (!strcmp(e->name, "print")) {
        if (F && F->is_migrate) diag(e->loc, "migrate cannot call print");
        impure("print");
        game_only(e->loc, "print");
        e->is_print = 1;
        context(2);
        for (int i = 0; i < e->nargs; i++) {
            Expr *a = e->args[i];
            if (a->kind == EX_STR) { a->type = &t_str; continue; }
            Type *t = cx(a, cov);
            if ((t->kind == TY_ARRAY || t->kind == TY_SLICE) && t->elem->kind == TY_BYTE) {
                coerce_view(&e->args[i], &v_text, 1);      /* bytes print as text */
                continue;
            }
            if (t->kind == TY_STRUCT || t->kind == TY_ARRAY || t->kind == TY_VECTOR || t->kind == TY_SLICE || t->kind == TY_VOID || t->kind == TY_NULL)
                diag(a->loc, "print takes strings, numbers, bools, enums, Errors, handles and byte arrays, not %s", type_str(t));
        }
        return &t_void;
    }
    if (!strcmp(e->name, "resize") && e->nargs == 3 && !find_func(e->name)) {
        only_unsafe(e->loc, "resize(p, from, to)");
        Type *t = cx(e->args[0], cov);
        for (int k = 1; k < 3; k++) {
            Type *tn = cx(e->args[k], cov);
            if (tn->kind != TY_BAD && !coerce(&e->args[k], integral(tn->kind) ? tn : &t_long)) diag(e->args[k]->loc, "how many is a whole number, not %s", type_str(tn));
        }
        if (t->kind == TY_BAD) return &t_bad;
        if (t->kind != TY_PTR || t->elem->kind == TY_VOID || t->readonly) { diag(e->loc, "resize(p, from, to) takes a pointer from `new T[n]`, how many it has and how many it is to have, not %s", type_str(t)); return &t_bad; }
        e->kind = EX_RESIZE;
        return t;
    }
    if ((!strcmp(e->name, "push") || !strcmp(e->name, "resize")) && !find_func(e->name)) {
        if (e->nargs != 2) { diag(e->loc, "%s takes a growable array and a second argument", e->name); return &t_void; }
        Type *t = cx(e->args[0], cov);
        Type *value = cx(e->args[1], cov);
        if (t->kind != TY_VECTOR || e->args[0]->kind != EX_IDENT) {
            diag(e->loc, "%s needs a growable global array", e->name);
            return &t_void;
        }
        e->special = !strcmp(e->name, "push") ? SP_PUSH : SP_RESIZE;
        Type *want = e->special == SP_PUSH ? t->elem : &t_int;
        if (want->kind == TY_ARRAY) diag(e->loc, "use resize and write the new row's elements");
        else if (!coerce(&e->args[1], want))
            diag(e->loc, "%s needs %s, not %s", e->name, type_str(want), type_str(value));
        need(cov, e->loc, e->name);
        return &t_void;
    }
    if (!strcmp(e->name, "len") && !find_func("len")) {
        if (e->nargs != 1) { diag(e->loc, "len takes one array or view"); return &t_int; }
        Type *t = cx(e->args[0], cov);
        if (t->kind == TY_VECTOR) {
            if (e->args[0]->kind != EX_IDENT) diag(e->loc, "len needs the name of a growable array");
            e->special = SP_LEN;
            context(2);
        } else if (t->kind == TY_ARRAY && e->args[0]->kind != EX_IDENT) {
            e->special = SP_LEN;   /* check the outer index even when the row length is known */
        } else if (t->kind == TY_ARRAY) {
            e->kind = EX_INT;
            e->ival = t->count;
        } else if (t->kind == TY_SLICE) {
            e->special = SP_LEN;
        } else if (t->kind != TY_BAD) diag(e->loc, "len takes an array or a view, not %s", type_str(t));
        return &t_int;
    }
    if ((!strcmp(e->name, "copy") && !find_func("copy")) || (!strcmp(e->name, "fill") && !find_func("fill"))) {
        int is_copy = e->name[0] == 'c';
        context(2);
        int part = is_copy ? e->nargs == 5 : e->nargs == 4;     /* a part: copy(dst, at, src, from, n), fill(dst, v, at, n) */
        if (e->nargs != 2 && !part) {
            diag(e->loc, is_copy ? "copy takes a destination and a source, or for a part copy(dst, at, src, from, n)"
                                 : "fill takes a destination and a value, or for a part fill(dst, value, at, n)");
            return &t_int;
        }
        if (part && is_copy && e->special != SP_COPY) { e->special = SP_COPY; Expr *at = e->args[1]; e->args[1] = e->args[2]; e->args[2] = at; }   /* the views come first */
        Type *td = cx(e->args[0], cov), *ts = cx(e->args[1], cov);
        for (int i = 2; i < e->nargs; i++) {
            Type *t = cx(e->args[i], cov);
            if (t->kind == TY_BAD) return &t_int;
            if (!coerce(&e->args[i], &t_int)) { diag(e->args[i]->loc, "places and counts are int, not %s", type_str(t)); return &t_int; }
        }
        if (td->kind == TY_BAD || ts->kind == TY_BAD) return &t_int;
        if (td->kind != TY_ARRAY && td->kind != TY_SLICE) { diag(e->args[0]->loc, "the destination must be an array or a view, not %s", type_str(td)); return &t_int; }
        if (td->elem->kind == TY_ARRAY) { diag(e->loc, "pass a single row to %s", e->name); return &t_int; }
        Type *dst = xalloc(sizeof *dst), *src = xalloc(sizeof *src);
        dst->kind = src->kind = TY_SLICE;
        dst->elem = src->elem = td->elem;
        src->readonly = 1;
        if (!coerce_view(&e->args[0], dst, 1)) diag(e->args[0]->loc, "the destination must be an array or a view");
        if (is_copy) {
            if (!coerce_view(&e->args[1], src, 1)) diag(e->args[1]->loc, "the source must be an array or view of %s, not %s", type_str(td->elem), type_str(ts));
            e->special = SP_COPY;
            return &t_int;
        }
        if (td->elem->kind == TY_ARRAY || !coerce(&e->args[1], td->elem)) diag(e->args[1]->loc, "the value must be %s, not %s", type_str(td->elem), type_str(ts));
        e->special = SP_FILL;
        return &t_void;
    }
    if ((!strcmp(e->name, "min") || !strcmp(e->name, "max")) && !find_func(e->name) && !cinc_name(P, e->loc, e->name)) {
        if (e->nargs != 2) { diag(e->loc, "%s takes two numbers", e->name); return &t_int; }
        for (int i = 0; i < 2; i++) {
            Type *t = cx(e->args[i], cov);
            if (t->kind == TY_BAD) return t;
            t = promote(&e->args[i]);
            if (!is_numeric(t)) { diag(e->args[i]->loc, "%s takes two numbers, not %s", e->name, type_str(t)); return &t_int; }
        }
        e->special = !strcmp(e->name, "min") ? SP_MIN : SP_MAX;
        return common_number(&e->args[0], &e->args[1]);
    }
    int bits = !strcmp(e->name, "clz") || !strcmp(e->name, "ctz") || !strcmp(e->name, "popcount");
    if ((bits || !strcmp(e->name, "byteswap")) && !find_func(e->name) && !cinc_name(P, e->loc, e->name)) {
        if (e->nargs != 1) { diag(e->loc, "%s takes one whole number", e->name); return &t_int; }
        if (cx(e->args[0], cov)->kind == TY_BAD) return &t_bad;
        Type *t = promote(&e->args[0]);
        if (!integral(t->kind)) { diag(e->args[0]->loc, "%s takes a whole number, not %s", e->name, type_str(t)); return &t_int; }
        e->special = SP_BITS;
        return bits ? &t_int : t;
    }
    if (!strcmp(e->name, "alive")) {
        e->is_alive = 1;
        if (e->nargs != 1) { diag(e->loc, "alive takes one handle"); return &t_bool; }
        Type *t = cx(e->args[0], cov);
        if (t->kind != TY_HANDLE && t->kind != TY_BAD) diag(e->loc, "alive takes a handle, not %s", type_str(t));
        else if (t->kind == TY_HANDLE && !t->sd->is_old && F && F->is_migrate)
            diag(e->loc, "migrate can only inspect old handles");
        pool_schema();
        return &t_bool;
    }
    const Builtin *bytes = on_bytes;
    while (bytes->name && strcmp(bytes->name, e->name)) bytes++;
    if (bytes->name && !(e->nargs == 1 && !strcmp(e->name, "count")) && !find_func(e->name) && !cinc_name(P, e->loc, e->name)) {
        context(2);
        for (int i = 0; i < e->nargs; i++) if (cx(e->args[i], cov)->kind == TY_BAD) return sig_type(bytes->sig[0]);
        const char *name = bytes->name;
        const Builtin *b = NULL;
        for (; bytes->name && !strcmp(bytes->name, name); bytes++) {
            if ((int)strlen(bytes->sig) - 1 != e->nargs) continue;
            int text = e->nargs > 1 && (e->args[1]->kind == EX_STR || e->args[1]->type->kind == TY_ARRAY || e->args[1]->type->kind == TY_SLICE);
            if (!b || (bytes->sig[2] == 's') == text) b = bytes;
        }
        if (!b) {
            diag(e->loc, !strcmp(name, "find") ? "find takes bytes and the byte or the text to look for, and where to begin if not at 0" :
                         !strcmp(name, "count") ? "count takes the name of a struct, or bytes and the byte to count" :
                         !strcmp(name, "find_any") || !strcmp(name, "skip") ? "%s takes bytes and a set of bytes, and where to begin if not at 0" : "%s takes two views of bytes", name);
            return sig_type(bytes[-1].sig[0]);
        }
        for (int i = 0; i < e->nargs; i++)
            if (!coerce(&e->args[i], sig_type(b->sig[i + 1])))
                diag(e->args[i]->loc, "argument %d of %s must be %s, not %s", i + 1, name, type_str(sig_type(b->sig[i + 1])), type_str(e->args[i]->type));
        e->bi = b;
        return sig_type(b->sig[0]);
    }
    if (!strcmp(e->name, "count")) {
        Program *p = pool_schema();
        if (e->nargs != 1 || e->args[0]->kind != EX_IDENT || !(e->sd = find_struct(p, e->args[0]->name)) ||
            e->sd == p->state) {
            diag(e->loc, "count takes a struct name and returns how many are alive");
            return &t_int;
        }
        return &t_int;
    }
    Func *fn = find_func(e->name);   /* a user function with the same name wins */
    for (int i = 0; !fn && builtins[i].name; i++) {
        if (strcmp(builtins[i].name, e->name)) continue;
        const Builtin *b = &builtins[i];
        if (!strcmp(b->name, "tick_wait_fd") && cb_target_windows())
            diag(e->loc, "tick_wait_fd needs a POSIX file descriptor and is not supported on Windows");
        int np = (int)strlen(b->sig) - 1;
        e->bi = b;
        if (b->host || strstr(b->cfmt, "c->")) context(2);
        if (!b->pure) {
            impure(b->name);
            if (F && F->is_migrate) diag(e->loc, "migrate cannot call %s", b->name);
        }
        if (!strncmp(b->name, "island_", 7) && F && F->is_migrate)
            diag(e->loc, "migrate cannot access islands");
        if (!(b->cfmt && !strstr(b->cfmt, "c->host")) && !(b->host && !strncmp(b->host, "cb_", 3))
            && strcmp(b->name, "time_ms") && strcmp(b->name, "tick_us") && strcmp(b->name, "tick_rate")
            && strcmp(b->name, "island_send") && strcmp(b->name, "island_recv"))
            game_only(e->loc, b->name);
        /* The prewarm entry has a private host. Admit only inline operations,
         * asset reads and pipeline construction, including through helpers. */
        if (F && !strcmp(b->name, "gpu_backend")) F->warm_backend = 1;
        if (!(b->cfmt && !strstr(b->cfmt, "c->host")) && !(b->host && !strncmp(b->host, "cb_", 3))
            && strcmp(b->name, "asset_read") && strcmp(b->name, "asset_size") && strcmp(b->name, "asset_version")
            && strcmp(b->name, "gpu_shader") && strcmp(b->name, "gpu_pipeline_with") && strcmp(b->name, "gpu_compute")
            && strcmp(b->name, "gpu_backend") && strcmp(b->name, "gpu_message") && strcmp(b->name, "gpu_free"))
            warm_forbid(b->name);
        if (b->level > P->floor_needed) { P->floor_needed = b->level; P->floor_needed_by = b->name; }
        if (b->fallible) need(cov, e->loc, xfmt("%s", b->name));
        if (e->nargs != np) diag(e->loc, "%s takes %d argument%s, not %d", e->name, np, np == 1 ? "" : "s", e->nargs);
        Type *wide = NULL;
        for (int k = 0; k < e->nargs; k++) {
            if (k < np && b->sig[k + 1] == 'W') {
                /* The bare name denotes a function here, not a value.
                 * Look it up like a call, starting in the current module. */
                Expr *a = e->args[k];
                Func *worker = NULL;
                if (a->kind == EX_IDENT) {
                    if (F && F->module) worker = nmap_get(&F->module->functions, a->name);
                    if (!worker) worker = find_func(a->name);
                }
                if (!worker || worker->ret->kind != TY_VOID || worker->nparams)
                    diag(a->loc, "island_start needs the name of a void function taking no arguments");
                else { a->fn = worker; worker->island_entry = 1; }
                continue;
            }
            Type *t = cx(e->args[k], cov);
            if (b->wide_cfmt && (t->kind == TY_LONG || t->kind == TY_DOUBLE || t->kind == TY_UINT))
                wide = b->sig[0] == 'i' ? &t_long : &t_double;
        }
        for (int k = 0; k < e->nargs && k < np; k++) {
            if (b->sig[k + 1] == 'W') continue;
            Type *want = wide ? wide : sig_type(b->sig[k + 1]);
            if (!coerce(&e->args[k], want))
                diag(e->args[k]->loc, "argument %d of %s must be %s, not %s", k + 1, e->name,
                     type_str(want), type_str(e->args[k]->type));
        }
        return wide ? wide : sig_type(b->sig[0]);
    }
    e->bi = NULL;
    CName *n = fn ? NULL : cinc_name(P, e->loc, e->name);
    if (n && n->kind == CN_FUNC) { fn = n->fn; e->cn = n; }
    else if (n && n->kind == CN_MACRO) {
        static Type t_macro = { .kind = TY_VOID, .name = "what a macro of C's gives: say its type in front of it, as in (int)" };
        only_unsafe(e->loc, "a macro of C's");
        e->special = SP_MACRO;
        e->cn = n;
        for (int k = 0; k < e->nargs; k++) {
            Type *t = cx(e->args[k], 0);
            if (e->args[k]->kind != EX_STR && (t->kind == TY_SLICE || t->kind == TY_VECTOR || t->kind == TY_HANDLE || t->kind == TY_ERR)) diag(e->args[k]->loc, "C has no %s", type_str(t));
        }
        return n->gives ? n->gives : &t_macro;
    } else if (n && (n->kind == CN_VAR || n->kind == CN_EXPR) && n->type->kind == TY_CFUNC) {
        e->kind = EX_CALLP;
        e->a = xalloc(sizeof *e->a);
        e->a->kind = EX_IDENT;
        e->a->loc = e->loc;
        e->a->name = e->name;
        return check_through(e, cx(e->a, cov), cov);
    }
    if (!fn) {
        diag(e->loc, "unknown function '%s'", e->name);
        for (int k = 0; k < e->nargs; k++) cx(e->args[k], 1);
        return &t_bad;
    }
    e->fn = fn;
    if (fn->is_unsafe) {
        only_unsafe(e->loc, xfmt("calling %s", fn->name));
        impure("unsafe code");
        warm_forbid("unsafe code");
    } else need(cov, e->loc, xfmt("the call to %s", fn->name));
    if (fn->index >= 0) add_callee(fn);
    check_args(e, fn, cov);
    return fn->ret;
}

/* in unsafe code an array or a view next to a pointer, or stepped over, is the address of its first element */
static Type *decay(Expr **pe) {
    Expr *e = *pe;
    Type *t = e->type;
    if ((t->kind != TY_ARRAY && t->kind != TY_SLICE) || (t->kind == TY_ARRAY && !is_lvalue_path(e))) return t;
    Type *pt = xalloc(sizeof *pt);
    pt->kind = TY_PTR;
    pt->elem = t->elem;
    pt->readonly = t->kind == TY_SLICE ? t->readonly : !is_lvalue(e, 0);
    kept_array(e, pt);
    *pe = wrap_cast(e, pt);
    return pt;
}

/* p + n and p - n step over elements, p - q counts them, and comparisons are of addresses */
static Type *pointer_binary(Expr *e, Type *ta, Type *tb) {
    const char *op = e->op;
    int compares = !strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") || !strcmp(op, ">=");
    if (compares) {
        if (ta->kind == TY_NULL) { type_null(e->a, tb); return &t_bool; }
        if (tb->kind == TY_NULL) { type_null(e->b, ta); return &t_bool; }
        if (ta->kind == TY_PTR && tb->kind == TY_PTR &&
            (type_eq(ta->elem, tb->elem) || ta->elem->kind == TY_VOID || tb->elem->kind == TY_VOID)) return &t_bool;
        diag(e->loc, "cannot compare %s with %s", type_str(ta), type_str(tb));
        return &t_bool;
    }
    only_unsafe(e->loc, "pointer arithmetic");
    if (ta->kind == TY_PTR && tb->kind == TY_PTR && !strcmp(op, "-") && type_eq(ta->elem, tb->elem) && ta->elem->kind != TY_VOID) return &t_long;
    if (ta->kind == TY_PTR && integral(tb->kind) && (!strcmp(op, "+") || !strcmp(op, "-"))) {
        if (ta->elem->kind == TY_VOID) diag(e->loc, "a void* has no elements to step over; cast it first");
        return ta;
    }
    diag(e->loc, "'%s' cannot be applied to %s and %s", op, type_str(ta), type_str(tb));
    return &t_bad;
}

static Type *check_binary(Expr *e, int cov) {
    cx(e->a, cov);
    cx(e->b, cov);
    Type *ta = promote(&e->a), *tb = promote(&e->b);
    const char *op = e->op;
    if (ta->kind == TY_BAD || tb->kind == TY_BAD) return &t_bad;
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        if (ta->kind != TY_BOOL || tb->kind != TY_BOOL)
            diag(e->loc, "'%s' needs bool on both sides, not %s and %s", op, type_str(ta), type_str(tb));
        return &t_bool;
    }
    if (unsafe_level && (tb->kind == TY_PTR || integral(tb->kind) || tb->kind == TY_ARRAY)) ta = decay(&e->a);
    if (unsafe_level && ta->kind == TY_PTR) tb = decay(&e->b);
    if (ta->kind == TY_PTR || tb->kind == TY_PTR) return pointer_binary(e, ta, tb);
    if ((ta->kind == TY_CFUNC || tb->kind == TY_CFUNC) && (!strcmp(op, "==") || !strcmp(op, "!="))) {
        if (!coerce(&e->a, tb->kind == TY_CFUNC ? tb : ta) || !coerce(&e->b, ta->kind == TY_CFUNC ? ta : tb)) diag(e->loc, "cannot compare %s with %s", type_str(ta), type_str(tb));
        return &t_bool;
    }
    if (!strcmp(op, "==") || !strcmp(op, "!=")) {
        if (is_numeric(ta) && is_numeric(tb)) {
            common_number(&e->a, &e->b);
            return &t_bool;
        }
        if (ta->kind == TY_NULL && tb->kind == TY_HANDLE) { e->a->type = tb; return &t_bool; }
        if (tb->kind == TY_NULL && ta->kind == TY_HANDLE) { e->b->type = ta; return &t_bool; }
        if (type_eq(ta, tb) && (ta->kind == TY_BOOL || ta->kind == TY_ENUM || ta->kind == TY_ERR || ta->kind == TY_HANDLE))
            return &t_bool;
        diag(e->loc, "cannot compare %s with %s", type_str(ta), type_str(tb));
        return &t_bool;
    }
    if (!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") || !strcmp(op, ">=")) {
        if (!is_numeric(ta) || !is_numeric(tb)) diag(e->loc, "'%s' needs numbers, not %s and %s", op, type_str(ta), type_str(tb));
        else common_number(&e->a, &e->b);
        return &t_bool;
    }
    if (!strcmp(op, "+") || !strcmp(op, "-") || !strcmp(op, "*") || !strcmp(op, "/")) {
        if (!is_numeric(ta) || !is_numeric(tb)) {
            diag(e->loc, "'%s' needs numbers, not %s and %s", op, type_str(ta), type_str(tb));
            return &t_bad;
        }
    } else if (!integral(ta->kind) || !integral(tb->kind)) {
        diag(e->loc, "'%s' needs integers on both sides, not %s and %s", op, type_str(ta), type_str(tb));
        return &t_bad;
    }
    if ((!strcmp(op, "<<") || !strcmp(op, ">>")) && (unsign(ta->kind) || unsign(tb->kind))) {
        if (!type_eq(ta, tb)) e->b = wrap_cast(e->b, ta);       /* only its low bits count */
        return ta;
    }
    Type *result = common_number(&e->a, &e->b);
    if (integral(result->kind) && (op[0] == '/' || op[0] == '%')) {
        if (nonzero(e->b)) e->unchecked = unsafe_level > 0;
        else e->unchecked = need_check(cov, e->loc, op[0] == '/' ? "integer division" : "integer remainder");
    }
    return result;
}

static Type *cx(Expr *e, int cov) {
    Type *t = &t_bad;
    switch (e->kind) {
    case EX_LONG: t = &t_long; break;
    case EX_DOUBLE: t = &t_double; break;
    case EX_INT: t = &t_int; break;
    case EX_FLOAT: t = &t_float; break;
    case EX_BOOL: t = &t_bool; break;
    case EX_NULL: t = &t_null; break;
    case EX_STR:
        t = &v_text;        /* a literal is a const view of its bytes */
        break;
    case EX_IDENT: {
        if (e->ident_kind == ID_ERR) { t = &t_err; break; } /* generated registry failure */
        Var *v = find_var(e->name);
        ConstDecl *cd;
        Field *g;
        EnumDecl *ed;
        int val;
        if (v) {
            e->ident_kind = ID_VAR;
            e->var = v;
            t = v->type;
            if (v->par_level < par_level) capture(v, e->loc);
            if (t->kind == TY_SLICE && t->one) t = what_it_is(e);
            break;
        }
        if ((cd = find_const(e->name, e->loc)) && cd->table) {
            e->ident_kind = ID_TABLE;
            e->table = cd;
            t = cd->type;
            break;
        }
        if (cd) {
            e->ident_kind = ID_CONST;
            if (integral(cd->type->kind) && cd->type->kind != TY_INT) { e->kind = EX_LONG; e->ival = cd->i; t = ty_prim(cd->type->kind); }
            else if (cd->type->kind == TY_DOUBLE) { e->kind = EX_DOUBLE; e->fval = cd->f; t = &t_double; }
            else if (cd->type->kind == TY_FLOAT) { e->kind = EX_FLOAT; e->fval = cd->f; t = &t_float; }
            else if (cd->type->kind == TY_BOOL) { e->kind = EX_BOOL; e->ival = cd->i; t = &t_bool; }
            else { e->kind = EX_INT; e->ival = cd->i; t = &t_int; }
            break;
        }
        if (P->state && (g = find_field(P->state, e->name))) {
            if (F && F->is_migrate) { diag(e->loc, "migrate cannot read globals directly; use migrate state(old, new)"); break; }
            impure("a global");
            context(1);
            e->ident_kind = ID_GLOBAL;
            e->field = g;
            t = g->type;
            break;
        }
        if (find_enum_member(e->name, &ed, &val)) {
            e->ident_kind = ID_ENUM;
            e->ival = val;
            Type *et = xalloc(sizeof *et);
            et->kind = TY_ENUM;
            et->ed = ed;
            t = et;
            break;
        }
        if (find_error(e->name, &val)) { e->ident_kind = ID_ERR; e->ival = val; t = &t_err; break; }
        if (find_builtin_const(e->name, &val)) { e->kind = EX_INT; e->ival = val; t = &t_int; break; }
        CName *n;
        if (P->nincs && (e->fn = find_func(e->name))) {
            if (!e->fn->is_export) { diag(e->loc, "%s is a C! function: only one that says `export` has an address, for C to call", e->name); break; }
            only_unsafe(e->loc, "a function's address");
            if (!cinc_at(P, e->loc)) { diag(e->loc, "%s is a function for C: only a file that includes C headers can take its address", e->name); break; }
            e->ident_kind = ID_FUNC;
            t = function_type(e->fn);
            break;
        }
        if ((n = cinc_name(P, e->loc, e->name))) {
            e->cn = n;
            e->ident_kind = ID_CONST;
            t = n->type;
            switch (n->kind) {
            case CN_INT: e->kind = t->kind == TY_INT ? EX_INT : EX_LONG; e->ival = n->i; break;
            case CN_REAL: e->kind = t->kind == TY_FLOAT ? EX_FLOAT : EX_DOUBLE; e->fval = n->f; break;
            case CN_FUNC: only_unsafe(e->loc, "a function's address"); e->ident_kind = ID_FUNC; e->fn = n->fn; t = function_type(n->fn); break;
            case CN_VAR: case CN_EXPR: only_unsafe(e->loc, "C's memory"); e->ident_kind = ID_C; break;
            case CN_TYPE: diag(e->loc, "%s is a type", e->name); t = &t_bad; break;
            case CN_BRACES: diag(e->loc, "%s is what a struct of C's begins with: `T name = %s;`", e->name, e->name); t = &t_bad; break;
            case CN_MACRO: diag(e->loc, "%s is a macro that takes arguments", e->name); t = &t_bad; break;
            default: diag(e->loc, "%s is %s in C, which C! cannot use", e->name, n->why); t = &t_bad; break;
            }
            break;
        }
        diag(e->loc, "unknown name '%s'", e->name);
        break;
    }
    case EX_FIELD: {
        Type *ta = cx(e->a, cov);
        if (ta->kind == TY_BAD) break;
        if (ta->kind == TY_PTR && ta->elem->kind == TY_STRUCT) { only_unsafe(e->loc, "following a pointer"); e->via_ptr = 1; ta = ta->elem; }
        if (ta->kind != TY_STRUCT && ta->kind != TY_HANDLE) {
            diag(e->loc, "%s has no fields", type_str(ta));
            break;
        }
        if (ta->sd->c_key && !cinc_open(P, e->loc, ta->sd)) break;
        Field *f = find_field(ta->sd, e->name);
        if (!f) { diag(e->loc, "%s has no field '%s'", ta->sd->name, e->name); break; }
        e->field = f;
        e->sd = ta->sd;
        if (ta->kind == TY_HANDLE) {
            e->via_handle = 1;
            pool_schema();
            if (F && F->is_migrate && !ta->sd->is_old) diag(e->loc, "migrate can only follow old handles");
            e->unchecked = need_check(cov, e->loc, xfmt("reading through a %s@ (it may be stale)", ta->sd->name));
        }
        t = f->type;
        if (t->kind == TY_VECTOR) diag(e->loc, "migrate cannot access a growable array directly; migrate its element struct");
        break;
    }
    case EX_PART: {
        Type *ta = cx(e->a, cov);
        for (int k = 0; k < 2; k++) {
            Expr **at = k ? &e->c : &e->b;
            if (!*at) continue;
            cx(*at, cov);
            Type *tn = promote(at);
            if (tn->kind != TY_BAD && !coerce(at, &t_int)) diag((*at)->loc, "a part begins and ends at an int, not %s", type_str(tn));
        }
        if (ta->kind == TY_BAD) break;
        if (ta->kind != TY_ARRAY && ta->kind != TY_SLICE) { diag(e->loc, "only an array or a view has parts, not %s", type_str(ta)); break; }
        if (ta->kind == TY_ARRAY && !is_lvalue_path(e->a)) { diag(e->loc, "only an array held in a variable, field or global has parts"); break; }
        e->unchecked = need_check(cov, e->loc, "a part of an array");
        Type *part = xalloc(sizeof *part);
        part->kind = TY_SLICE;
        part->elem = ta->elem;
        part->readonly = ta->kind == TY_SLICE ? ta->readonly : !is_lvalue(e->a, 0);
        if (ta->kind == TY_ARRAY) kept(e->a, 1);
        t = part;
        break;
    }
    case EX_INDEX: {
        Type *ta = cx(e->a, cov);
        if (e->a->kind == EX_PART) { diag(e->loc, "index the array itself, not a part of it"); break; }
        cx(e->b, cov);
        Type *tb = promote(&e->b);
        if (ta->kind == TY_PTR) {
            only_unsafe(e->loc, "following a pointer");
            if (!integral(tb->kind) && tb->kind != TY_BAD) diag(e->b->loc, "an index must be int or long, not %s", type_str(tb));
            if (ta->elem->kind == TY_VOID) { diag(e->loc, "a void* has no elements; cast it first"); break; }
            if (!whole(ta->elem, e->loc)) break;
            t = ta->elem;
            break;
        }
        if (tb->kind != TY_INT && tb->kind != TY_UINT && tb->kind != TY_BAD && !(unsafe_level && !cov && integral(tb->kind)))
            diag(e->b->loc, "an index must be int, not %s", type_str(tb));
        if (ta->kind == TY_BAD) break;
        if (ta->kind == TY_SLICE || ta->kind == TY_VECTOR) {
            if (ta->kind == TY_VECTOR && e->a->kind != EX_IDENT) diag(e->loc, "index a growable array by its global name");
            if (ta->kind == TY_VECTOR) context(2);
            e->unchecked = need_check(cov, e->loc, "indexing");
            t = ta->elem;
            break;
        }
        if (ta->kind != TY_ARRAY) { diag(e->loc, "%s is not an array", type_str(ta)); break; }
        CV cv;
        if (const_eval(e->b, &cv, 1) && cv.kind == TY_INT) {
            if (cv.i < 0 || cv.i >= ta->count) diag(e->loc, "index %d is outside the array (length %d)", (int)cv.i, ta->count);
            /* Use the exact value proved in bounds. Recomputing a floating
             * expression in generated C could round differently. */
            e->ival = cv.i;
            e->static_ok = 1;
        } else {
            int64_t lo, hi;
            e->unchecked = seen_range(e->b, &lo, &hi) && lo >= 0 && hi < ta->count ? 1 : need_check(cov, e->loc, "indexing");
        }
        t = ta->elem;
        break;
    }
    case EX_CALL:
        t = check_call(e, cov);
        break;
    case EX_CALLP:
        t = check_through(e, cx(e->a, cov), cov);
        break;
    case EX_UNARY: {
        cx(e->a, cov);
        Type *ta = promote(&e->a);
        if (ta->kind == TY_BAD) break;
        if (e->op[0] == '-' && is_numeric(ta)) t = ta;
        else if (e->op[0] == '!' && ta->kind == TY_BOOL) t = ta;
        else if (e->op[0] == '~' && integral(ta->kind)) t = ta;
        else diag(e->loc, "'%s' cannot be applied to %s", e->op, type_str(ta));
        break;
    }
    case EX_BINARY:
        t = check_binary(e, cov);
        break;
    case EX_CAST: {
        if (e->cast_to->kind == TY_NAMED) resolve_type(P, e->cast_to, 0);
        Type *ta = cx(e->a, cov);
        Type *to = e->cast_to;
        t = to;
        if (ta->kind == TY_BAD) break;
        if (to->kind == TY_DOUBLE) not_short(e->a);
        if (e->a->special == SP_MACRO) { resolve_type(P, to, 0); break; }
        if (to->kind == TY_PTR) {
            resolve_type(P, to, 0);
            if (to->kind == TY_BAD || to->elem->kind == TY_BAD) break;
            only_unsafe(e->loc, "a pointer");
            if (ta->kind == TY_NULL) { type_null(e->a, to); break; }
            if (ta->kind == TY_CFUNC && to->elem->kind == TY_VOID) break;
            if (ta->kind == TY_HANDLE && to->elem->kind == TY_STRUCT && to->elem->sd == ta->sd) { pool_schema(); break; }
            if (ta->kind == TY_ARRAY || ta->kind == TY_SLICE) {
                if (ta->kind == TY_SLICE ? ta->readonly && !to->readonly : !is_lvalue(e->a, 0) && !(to->readonly && is_lvalue_path(e->a)))
                    diag(e->loc, "this array is read-only: cast it to a const pointer");
                kept_array(e->a, to);
                if (!type_eq(ta->elem, to->elem)) uncleared(to->elem, e->loc);
                break;
            }
            if (ta->kind != TY_PTR && !integral(ta->kind)) diag(e->loc, "cannot cast %s to %s", type_str(ta), type_str(to));
            if (ta->kind != TY_PTR || !type_eq(ta->elem, to->elem)) uncleared(to->elem, e->loc);
            break;
        }
        if (ta->kind == TY_PTR && to->kind == TY_LONG) break;
        if (unsafe_level && !cov && integral(to->kind) && real(ta->kind)) e->unchecked = 1;
        if (!scalar_cast(ta->kind, to->kind)) diag(e->loc, "cannot cast %s to %s", type_str(ta), type_str(to));
        break;
    }
    case EX_NEW: {
        StructDecl *sd = find_struct(P, e->name);
        if (!sd || sd == P->state) { diag(e->loc, "unknown struct '%s'", e->name); break; }
        impure("new");
        if (F && F->is_migrate) diag(e->loc, "migrate cannot create objects");
        e->sd = sd;
        need(cov, e->loc, "'new' (memory may run out)");
        Type *ht = xalloc(sizeof *ht);
        ht->kind = TY_HANDLE;
        ht->sd = sd;
        t = ht;
        break;
    }
    case EX_NEWMEM: {
        only_unsafe(e->loc, "memory from `new T[n]`");
        Type *elem = resolve_type(P, e->cast_to, 0), *tn = cx(e->a, cov);
        Type *pt = xalloc(sizeof *pt);
        pt->kind = TY_PTR;
        pt->elem = elem;
        points_to(elem);
        if (!whole(elem, e->loc)) break;
        if (!integral(tn->kind) && !small(tn->kind) && tn->kind != TY_BAD) diag(e->a->loc, "how many is a whole number, not %s", type_str(tn));
        if (elem->kind != TY_BAD) t = pt;
        break;
    }
    case EX_ADDR: {
        only_unsafe(e->loc, "taking an address");
        Type *ta = cx(e->a, cov);
        if (ta->kind == TY_BAD) break;
        if (!is_lvalue_path(e->a) || ta->kind == TY_SLICE || ta->kind == TY_VECTOR) { diag(e->loc, "only something in memory has an address"); break; }
        if (e->a->kind == EX_FIELD && e->a->field->how == CH_RAW) { diag(e->loc, "%s.%s is a bit-field, volatile or atomic: C! has no pointer to it", e->a->sd->name, e->a->name); break; }
        if (ta->kind == TY_ARRAY) { diag(e->loc, "take the address of an element, as in &a[0]"); break; }
        Type *pt = xalloc(sizeof *pt);
        pt->kind = TY_PTR;
        pt->elem = ta;
        pt->readonly = !is_lvalue(e->a, 0);
        kept(e->a, 0);
        points_to(ta);
        t = pt;
        break;
    }
    case EX_DEREF: {
        only_unsafe(e->loc, "following a pointer");
        Type *ta = cx(e->a, cov);
        if (ta->kind == TY_BAD) break;
        if (ta->kind != TY_PTR || ta->elem->kind == TY_VOID) { diag(e->loc, "'*' follows a pointer to a value, not %s", type_str(ta)); break; }
        if (!whole(ta->elem, e->loc)) break;
        t = ta->elem;
        break;
    }
    case EX_SIZEOF: {
        resolve_type(P, e->cast_to, 0);
        whole(e->cast_to, e->loc);
        t = &t_int;
        break;
    }
    case EX_TRY:
        if (F && F->is_unsafe) diag(e->loc, "an unsafe function cannot fail: handle the Error here with catch");
        t = cx(e->a, 1);
        break;
    case EX_CATCH: {
        Type *ta = cx(e->a, 1);
        Type *tb = cx(e->b, cov);
        t = ta;
        if (ta->kind == TY_BAD || tb->kind == TY_BAD) break;
        Type *access = common_access(&e->a, &e->b);
        if (access) { t = access; break; }
        if (ta->kind == TY_VECTOR || ta->kind == TY_ARRAY) { diag(e->loc, "a whole array cannot be used as a value"); break; }
        if (ta->kind == TY_VOID) { diag(e->loc, "this has no value, so 'catch' needs a { block } instead of a fallback value"); break; }
        if (ta->kind == TY_NULL && (tb->kind == TY_HANDLE || tb->kind == TY_PTR || tb->kind == TY_CFUNC)) { type_null(e->a, tb); t = tb; break; }
        if (small(ta->kind) && !type_eq(ta, tb) && is_numeric(tb)) {
            CV cv;
            if (!const_eval(e->b, &cv, 1) || cv.kind != TY_INT || !in_range(ta->kind, cv.i)) t = ta = promote(&e->a);
        }
        if (is_numeric(ta) && is_numeric(tb)) { t = common_number(&e->a, &e->b); break; }
        if (!coerce(&e->b, ta)) diag(e->b->loc, "the fallback must be %s, not %s", type_str(ta), type_str(tb));
        break;
    }
    case EX_COND: {
        Type *tc = cx(e->a, cov);
        Type *ta = cx(e->b, cov), *tb = cx(e->c, cov);
        if (tc->kind != TY_BOOL && tc->kind != TY_BAD) diag(e->a->loc, "a condition must be bool, not %s", type_str(tc));
        t = ta;
        if (ta->kind == TY_BAD || tb->kind == TY_BAD) break;
        Type *access = common_access(&e->b, &e->c);
        if (access) { t = access; break; }
        if (ta->kind == TY_VECTOR) { diag(e->loc, "a whole array cannot be used as a value"); break; }
        if (ta->kind == TY_NULL && (tb->kind == TY_HANDLE || tb->kind == TY_PTR || tb->kind == TY_CFUNC)) { type_null(e->b, tb); t = tb; break; }
        if (!type_eq(ta, tb) && (small(ta->kind) || small(tb->kind))) { ta = promote(&e->b); tb = promote(&e->c); t = ta; }     /* a byte beside an int is one */
        if (is_numeric(ta) && is_numeric(tb)) { t = common_number(&e->b, &e->c); break; }
        if (!coerce(&e->c, ta)) diag(e->loc, "both branches must have one type, not %s and %s", type_str(ta), type_str(tb));
        break;
    }
    }
    e->type = t;
    return t;
}

/* ---------- statements ---------- */
static void cs(Stmt *s);

static void check_cond(Expr *e) {
    Type *t = cx(e, 0);
    if (t->kind != TY_BOOL && t->kind != TY_BAD) diag(e->loc, "a condition must be bool, not %s", type_str(t));
}


static void push_var(Var *v) {
    v->id = ++var_id;
    v->par_level = par_level;
    PUSH(scope, nscope, v);
}

/* A new local may not reuse a name that already means something here. Two
 * things called k in one function is how a loop counter gets written where a
 * parameter was meant, and nothing downstream notices. */
static void declare_local(Var *v, Loc loc) {
    Var *other = find_var(v->name);
    int unused;
    EnumDecl *ed;
    if (other && v->is_param) {
        diag(loc, "parameter '%s' is defined twice", v->name);
    } else if (other) {
        diag(loc, "'%s' is already %s here (line %d); a second '%s' would hide it, so give this one another name", v->name,
             other->is_param ? "a parameter" : "a variable", other->loc.line, v->name);
    } else if (F && F->module && nmap_get(&F->module->values, v->name)) {
        diag(loc, "'%s' would hide a member of module %s", v->name, F->module->name);
    } else if (P->state && find_field(P->state, v->name)) {
        diag(loc, "'%s' is a global; a %s with the same name would hide it, so give this one another name", v->name, v->is_param ? "parameter" : "local");
    } else if (find_const(v->name, loc) || find_enum_member(v->name, &ed, &unused)) {
        diag(loc, "'%s' is already a constant; give this variable another name", v->name);
    }
    push_var(v);
}

/* a parallel body reads this outer local: it is handed a copy */
static void capture(Var *v, Loc loc) {
    if (v->type && v->type->kind == TY_ARRAY) {
        diag(loc, "a parallel body cannot use the local array '%s' declared outside it; keep the array in a global or a pooled struct", v->name);
        return;
    }
    for (int k = v->par_level; k < par_level; k++) {
        Stmt *s = par_stack[k];
        int have = 0;
        for (int i = 0; i < s->ncaps; i++)
            if (s->caps[i] == v) have = 1;
        if (!have) PUSH(s->caps, s->ncaps, v);
    }
}

/* the local variable an assignment target lives in, or NULL */
static Var *root_local(Expr *e) {
    for (;;) {
        if (e->kind == EX_IDENT) return e->ident_kind == ID_VAR ? e->var : NULL;
        if (e->kind == EX_FIELD && !e->via_handle) e = e->a;
        else if (e->kind == EX_INDEX && e->a->type && e->a->type->kind == TY_ARRAY) e = e->a;
        else return NULL;
    }
}

/* e is written, or may be by who is called with it: 0 if it is a local that every job of a parallel body has a copy of */
static int written_here(Expr *e, Loc loc) {
    Var *root = root_local(e);
    if (root && e->kind == EX_IDENT) root->assigned = 1;
    if (!root || root->par_level >= par_level) return 1;
    diag(loc, "a parallel body cannot assign to '%s', which is declared outside it: every job would write the same variable", root->name);
    return 0;
}

static void enter_parallel(Stmt *s) {
    impure("parallel");
    game_only(s->loc, "parallel");
    warm_forbid("parallel");
    if (F && F->is_migrate) diag(s->loc, "'parallel' cannot be used inside migrate");
    if (par_level == 16) { diag(s->loc, "parallel bodies are nested too deeply"); return; }
    par_stack[par_level++] = s;
}

static void check_body(Stmt **body, int n) {
    int mark = nscope;
    for (int i = 0; i < n; i++) cs(body[i]);
    nscope = mark;
}

/* Both bounds are evaluated before any job has its index. */
static int mentions_var(Expr *e, Var *v) {
    if (!e) return 0;
    if (e->kind == EX_IDENT && e->ident_kind == ID_VAR && e->var == v) return 1;
    for (int i = 0; i < e->nargs; i++)
        if (mentions_var(e->args[i], v)) return 1;
    return mentions_var(e->a, v) || mentions_var(e->b, v) || mentions_var(e->c, v);
}

static void check_loop_body(Stmt *s) {
    Stmt *saved = enclosing_loop;
    enclosing_loop = s;
    check_body(&s->then, 1);
    enclosing_loop = saved;
}

static int64_t cb_type_bytes(Type *t);

static void check_phase(Stmt *s) {
    if (strcmp(F->name, "tick") || F->is_migrate || par_level || enclosing_loop || for_header_depth)
        diag(s->loc, "a phase belongs in tick, outside loops and parallel jobs");
    game_only(s->loc, "a tick phase");
    warm_forbid("a tick phase");
    F->has_phase = 1;
    if (!s->e->fn || s->e->type->kind != TY_VOID)
        diag(s->loc, "a phase needs a call to a user-defined void function");
    if (P->floor_needed < CB_PHASE_LEVEL) {
        P->floor_needed = CB_PHASE_LEVEL;
        P->floor_needed_by = "phase";
    }
    int64_t bytes = 0;
    for (int i = 0; i < s->nprotected; i++) {
        Expr *g = s->protected_globals[i];
        Type *t = cx(g, 0);
        if (t->kind == TY_VECTOR) {
            diag(g->loc, "protect cannot snapshot a growable array; protect fixed-size values");
            continue;
        }
        if (g->ident_kind != ID_GLOBAL) {
            diag(g->loc, "protect needs a global variable");
            continue;
        }
        for (int j = 0; j < i; j++)
            if (g->field == s->protected_globals[j]->field)
                diag(g->loc, "protect lists '%s' twice", g->name);
        bytes += cb_type_bytes(t);
        if (bytes > 65536) {
            diag(g->loc, "a phase can protect at most 65536 bytes of globals");
            return;
        }
    }
    /* Reserve the cost of both copies before changing anything. */
    s->protect_cost = 2 * (s->nprotected + (int)(bytes / 64));
}

static void cs(Stmt *s) {
    int cov = s->is_try || s->catch_block != NULL;
    if (s->is_parallel && F && F->is_unsafe) diag(s->loc, "parallel can fail, and an unsafe function cannot: use it in an ordinary function");
    if (s->is_try && F && F->is_unsafe) diag(s->loc, "an unsafe function cannot fail: handle the Error here with catch");
    switch (s->kind) {
    case ST_BLOCK:
        if (s->is_parallel) {
            /* each statement is a job; the jobs run at the same time */
            if (s->nbody < 1) diag(s->loc, "a parallel block needs at least one job");
            enter_parallel(s);
            Stmt *saved = enclosing_loop;
            enclosing_loop = NULL;
            for (int i = 0; i < s->nbody; i++) check_body(&s->body[i], 1);
            enclosing_loop = saved;
            par_level--;
            break;
        }
        if (s->is_unsafe) {
            if (F && F->is_migrate) diag(s->loc, "migrate cannot use unsafe code");
            unsafe_level++;
            impure("unsafe code");
            warm_forbid("unsafe code");
        }
        check_body(s->body, s->nbody);
        if (s->is_unsafe) unsafe_level--;
        if (s->is_unsafe) P->uses_unsafe = 1;
        break;
    case ST_DECL: {
        if (s->decl_type->kind == TY_ARRAY && s->decl_type->count == -1) {
            if (!s->ninits) { diag(s->loc, "an array declared with [] takes its length from the values in { }"); s->decl_type->count = 1; }
            else s->decl_type->count = s->ninits;
        }
        Type *ty = resolve_type(P, s->decl_type, 0);
        whole(ty, s->loc);
        if (s->is_unsafe) {
            only_unsafe(s->loc, "memory that is not cleared");
            if (s->e || s->has_inits) diag(s->loc, "'unsafe' leaves a variable uncleared; this one is given a value");
            uncleared(ty, s->loc);
        }
        if (s->has_inits) {
            if (ty->kind != TY_ARRAY) diag(s->loc, "only an array takes a { } list of values");
            else if (ty->elem->kind == TY_ARRAY) diag(s->loc, "initialise a multidimensional array one row at a time");
            else {
                if (s->ninits > ty->count) diag(s->loc, "%d values for an array of %d", s->ninits, ty->count);
                for (int i = 0; i < s->ninits; i++) {
                    cx(s->inits[i], cov);
                    if (!coerce(&s->inits[i], ty->elem))
                        diag(s->inits[i]->loc, "value %d must be %s, not %s", i + 1, type_str(ty->elem), type_str(s->inits[i]->type));
                }
            }
        }
        CName *braces = s->e && s->e->kind == EX_IDENT && ty->kind == TY_STRUCT && ty->sd->c_key ? cinc_name(P, s->e->loc, s->e->name) : NULL;
        if (braces && braces->kind == CN_BRACES) {
            s->e->cn = braces;
            s->e->ident_kind = ID_C;
            s->e->type = ty;
        } else if (s->e) {
            cx(s->e, cov);
            if (ty->kind == TY_ARRAY) diag(s->loc, "arrays start zeroed and cannot be given an initial value");
            else if (!coerce(&s->e, ty))
                diag(s->e->loc, "cannot initialise %s '%s' with %s", type_str(ty), s->var->name, type_str(s->e->type));
        }
        s->var->type = ty;
        declare_local(s->var, s->loc);
        break;
    }
    case ST_ASSIGN: {
        Type *tl = cx(s->lhs, cov);
        Type *tr = cx(s->e, cov);
        if (tl->kind == TY_BAD || tr->kind == TY_BAD) break;
        if (tl->kind == TY_SLICE) { diag(s->loc, "a view cannot be reassigned; write to its elements"); break; }
        if (!is_lvalue(s->lhs, 1)) break;
        if (c_struct(tl) && is_cs(s->lhs)) only_unsafe(s->loc, "writing a struct of C's");
        if (!written_here(s->lhs, s->loc)) break;
        if (tl->kind == TY_ARRAY || tl->kind == TY_VECTOR) { diag(s->loc, "a whole array cannot be assigned; use copy(dst, src) or assign its elements"); break; }
        if (!strcmp(s->op, "=")) {
            if (!coerce(&s->e, tl)) diag(s->e->loc, "cannot assign %s to %s", type_str(tr), type_str(tl));
            break;
        }
        char op = s->op[0];
        tr = promote(&s->e);
        if (tl->kind == TY_PTR) {
            only_unsafe(s->loc, "pointer arithmetic");
            if ((op != '+' && op != '-') || !integral(tr->kind) || tl->elem->kind == TY_VOID) diag(s->loc, "'%s' cannot be applied to %s and %s", s->op, type_str(tl), type_str(tr));
            break;
        }
        if (small(tl->kind)) tl = &t_int;           /* computed as int, stored back modulo its size */
        if (op == '+' || op == '-' || op == '*' || op == '/') {
            if (!is_numeric(tl) || !is_numeric(tr)) { diag(s->loc, "'%s' needs numbers, not %s and %s", s->op, type_str(tl), type_str(tr)); break; }
        } else if (!integral(tl->kind) || !integral(tr->kind)) {
            diag(s->loc, "'%s' needs integers on both sides", s->op);
            break;
        }
        if ((op == '<' || op == '>') && !type_eq(tl, tr) && (unsign(tl->kind) || unsign(tr->kind))) s->e = wrap_cast(s->e, tl);
        if (!coerce(&s->e, tl)) {
            diag(s->loc, "cannot store %s into %s without a cast", type_str(tr), type_str(tl));
            break;
        }
        if (integral(tl->kind) && (op == '/' || op == '%'))
            s->is_unsafe = nonzero(s->e) ? unsafe_level > 0 : need_check(cov, s->loc, op == '/' ? "integer division" : "integer remainder");
        break;
    }
    case ST_EXPR:
        cx(s->e, cov || s->phase_pct);
        if (s->phase_pct) check_phase(s);
        break;
    case ST_IF:
        check_cond(s->e);
        check_body(&s->then, 1);
        if (s->els) check_body(&s->els, 1);
        break;
    case ST_WHILE:
        s->is_unsafe = unsafe_level > 0;
        check_cond(s->e);
        check_loop_body(s);
        break;
    case ST_FOR: {
        int mark = nscope;
        s->is_unsafe = unsafe_level > 0;
        for_header_depth++;  /* a step can have a catch block of its own */
        if (s->init) cs(s->init);
        if (s->e) check_cond(s->e);
        if (s->step) check_body(&s->step, 1);  /* step locals are not in scope in the loop body */
        for_header_depth--;
        if (s->is_parallel) {
            /* only the plainest shape: for (int i = a; i < b; i++) */
            Var *v = s->init && s->init->kind == ST_DECL ? s->init->var : NULL;
            Expr *c = s->e;
            int ok = v && v->type->kind == TY_INT && s->init->e && c && c->kind == EX_BINARY && !strcmp(c->op, "<") &&
                     c->a->kind == EX_IDENT && c->a->ident_kind == ID_VAR && c->a->var == v && s->step && s->step->kind == ST_ASSIGN &&
                     !strcmp(s->step->op, "+=") && s->step->lhs->kind == EX_IDENT && s->step->lhs->var == v &&
                     s->step->e->kind == EX_INT && s->step->e->ival == 1 && !s->init->catch_block && !s->step->catch_block;
            if (!ok) {
                diag(s->loc, "a parallel for over numbers must have the form `parallel for (int i = a; i < b; i++)`");
                nscope = mark;
                break;
            }
            if (mentions_var(c->b, v))
                diag(c->b->loc, "the upper bound of a parallel for cannot use its own index '%s'", v->name);
            s->range_end = c->b;
            v->assigned = 0;
            v->readonly = 1;
            enter_parallel(s);
            v->par_level = par_level;       /* each job has its own i */
        }
        check_loop_body(s);
        if (s->is_parallel) par_level--;
        nscope = mark;
        break;
    }
    case ST_FOREACH: {
        int mark = nscope;
        s->is_unsafe = unsafe_level > 0;
        Program *p = pool_schema();
        Type *ty = resolve_type(p, s->decl_type, 0);
        StructDecl *sd = find_struct(p, s->pool_name);
        if (!sd || sd == p->state) diag(s->loc, "unknown struct '%s'", s->pool_name);
        else if (ty->kind != TY_HANDLE || ty->sd != sd)
            diag(s->loc, "the loop variable must be %s@ to visit every live %s", sd->name, sd->name);
        s->pool_sd = sd;
        s->var->type = ty;
        declare_local(s->var, s->loc);
        if (s->is_parallel) {
            s->var->readonly = 1;
            enter_parallel(s);
            s->var->par_level = par_level;  /* each job has its own object */
        }
        check_loop_body(s);
        if (s->is_parallel) par_level--;
        nscope = mark;
        break;
    }
    case ST_BREAK:
    case ST_CONTINUE:
        if (!enclosing_loop) diag(s->loc, "'%s' outside a loop", s->kind == ST_BREAK ? "break" : "continue");
        else if (s->kind == ST_BREAK && enclosing_loop->is_parallel)
            diag(s->loc, "a parallel for cannot be left with 'break': its iterations run at the same time");
        break;
    case ST_RETURN:
        if (par_level) { diag(s->loc, "a parallel body cannot 'return' from the function; use 'continue', or 'fail' to stop with an Error"); break; }
        if (F->ret->kind == TY_VOID) {
            if (s->e) { cx(s->e, cov); diag(s->loc, "%s returns nothing", F->name); }
        } else if (!s->e) {
            diag(s->loc, "%s must return %s", F->name, type_str(F->ret));
        } else {
            cx(s->e, cov);
            if (!coerce(&s->e, F->ret)) diag(s->e->loc, "%s returns %s, not %s", F->name, type_str(F->ret), type_str(s->e->type));
        }
        break;
    case ST_FAIL: {
        if (F->is_unsafe) diag(s->loc, "an unsafe function cannot fail: return something its callers can tell");
        Type *t = cx(s->e, cov);
        if (t->kind != TY_ERR && t->kind != TY_BAD) diag(s->loc, "'fail' takes an Error, not %s", type_str(t));
        break;
    }
    case ST_FREE: {
        Type *t = cx(s->e, cov);
        if (t->kind == TY_PTR) { only_unsafe(s->loc, "freeing a pointer"); break; }
        if (t->kind != TY_HANDLE && t->kind != TY_BAD) diag(s->loc, "'free' takes a handle, not %s", type_str(t));
        impure("free");
        if (F && F->is_migrate) diag(s->loc, "migrate cannot free objects");
        need(cov, s->loc, "'free' (the handle may be stale)");
        break;
    }
    case ST_SWITCH: {
        cx(s->e, 0);
        Type *t = promote(&s->e);
        if (!integral(t->kind) && t->kind != TY_ENUM && t->kind != TY_BAD) diag(s->e->loc, "'switch' takes an integer or an enum, not %s", type_str(t));
        int ndefault = 0;
        int64_t *seen = NULL;
        int nseen = 0;
        for (int i = 0; i < s->ncases; i++) {
            Case *c = s->cases[i];
            if (c->is_default && ndefault++) diag(c->loc, "more than one 'default'");
            for (int k = 0; k < c->nlabels; k++) {
                CV cv;
                Type *lt = cx(c->labels[k], 1);
                if (!const_eval(c->labels[k], &cv, 0)) continue;
                if (t->kind != TY_BAD && lt->kind != TY_BAD && !type_eq(lt, t) && !integer_const(t->kind, c->labels[k], &cv)) diag(c->labels[k]->loc, "case label is %s but the switch is on %s", type_str(lt), type_str(t));
                for (int q = 0; q < nseen; q++)
                    if (seen[q] == cv.i) diag(c->labels[k]->loc, "duplicate case label");
                PUSH(seen, nseen, cv.i);
                c->labels[k]->ival = cv.i;
                c->labels[k]->kind = integral(t->kind) && t->kind != TY_INT ? EX_LONG : EX_INT;
                if (integral(t->kind)) c->labels[k]->type = t;
            }
            check_body(c->body, c->nbody);
        }
        break;
    }
    }
    if (s->catch_block) {
        int mark = nscope;
        if (s->catch_var) {
            s->catch_var->type = &t_err;
            declare_local(s->catch_var, s->catch_var->loc);
        }
        cs(s->catch_block);
        nscope = mark;
    }
}

static int always_returns(Stmt *s) {
    int r = 0;
    switch (s->kind) {
    case ST_RETURN: case ST_FAIL: r = 1; break;
    case ST_BLOCK:
        for (int i = 0; i < s->nbody; i++)
            if (always_returns(s->body[i])) return 1;
        return 0;
    case ST_IF: return s->els && always_returns(s->then) && always_returns(s->els);
    case ST_SWITCH: {
        int has_default = 0;
        for (int i = 0; i < s->ncases; i++) {
            Case *c = s->cases[i];
            int ret = 0;
            for (int k = 0; k < c->nbody; k++)
                if (always_returns(c->body[k])) ret = 1;
            if (!ret) return 0;
            if (c->is_default) has_default = 1;
        }
        return has_default;
    }
    default: return 0;
    }
    if (r && s->catch_block) return always_returns(s->catch_block);
    return r;
}

/* ---------- declarations ---------- */
static int cmp_struct(const void *a, const void *b) { return strcmp((*(StructDecl **)a)->name, (*(StructDecl **)b)->name); }
static int cmp_enum(const void *a, const void *b) { return strcmp((*(EnumDecl **)a)->name, (*(EnumDecl **)b)->name); }
static int cmp_field(const void *a, const void *b) { return strcmp((*(Field **)a)->name, (*(Field **)b)->name); }

static int one_value(Type *t) { return is_numeric(t) || t->kind == TY_BOOL || t->kind == TY_ENUM || t->kind == TY_ERR || small(t->kind); }

/* the constant v, written as e, as a t: into i or f */
/* A constant's value; one it names is found first, wherever that is written. */
static void resolve_const(Program *p, ConstDecl *cd) {
    CV cv;
    if (cd->resolved) return;
    if (cd->resolving) { diag(cd->loc, "constant %s needs its own value", cd->name); cd->resolved = 1; return; }
    cd->resolving = 1;
    if (cd->type->kind == TY_NAMED) resolve_type(p, cd->type, 0);
    if (!is_numeric(cd->type) && cd->type->kind != TY_BOOL) {
        diag(cd->loc, "a constant must be int, uint, long, ulong, float, double or bool");
        cd->type = &t_int;
    }
    if (const_eval(cd->value, &cv, 0)) {
        if (cd->type->kind == TY_DOUBLE && numeric(cv.kind)) { not_short(cd->value); cd->f = as_double(cv); }
        else if (integer_const(cd->type->kind, cd->value, &cv)) cd->i = cv.i;
        else if (cd->type->kind == TY_FLOAT && (cv.kind == TY_FLOAT || cv.kind == TY_INT)) cd->f = cb_d2f(as_double(cv));
        else if (cd->type->kind == cv.kind) cd->i = cv.i;
        else diag(cd->loc, "constant %s must be %s", cd->name, type_str(cd->type));
    }
    if (cd->task_count && cd->i < 0) diag(cd->loc, "a task count cannot be negative");
    cd->resolved = 1;
}

static int const_as(Type *t, Expr *e, CV v, int64_t *i, double *f) {
    if (t->kind == TY_DOUBLE && numeric(v.kind)) { not_short(e); *f = as_double(v); }
    else if (integer_const(t->kind, e, &v)) *i = v.i;
    else if (t->kind == TY_FLOAT && (v.kind == TY_FLOAT || v.kind == TY_INT)) *f = cb_d2f(as_double(v));
    else if (small(t->kind) && v.kind == TY_INT && in_range(t->kind, v.i)) *i = (int32_t)v.i;
    else if (t->kind == v.kind && (t->kind != TY_ENUM || t->ed == v.ed)) *i = (int32_t)v.i;
    else return 0;
    return 1;
}

static void check_default(Field *f, const char *owner) {
    if (!f->def) return;
    CV cv;
    Type *t = f->type;
    if (t->kind == TY_BAD) return;
    if (!one_value(t)) {
        diag(f->loc, "%s.%s: only number, bool, enum and Error fields can have a default; others start zeroed", owner, f->name);
        return;
    }
    if (!const_eval(f->def, &cv, 0)) return;
    f->has_default = const_as(t, f->def, cv, &f->def_i, &f->def_f);
    if (!f->has_default) diag(f->def->loc, "the default for %s.%s must be a constant %s", owner, f->name, type_str(t));
}

/* what in a table names no memory of the program: numbers, and structs and arrays of them */
static int plain(Type *t) {
    if (t->kind == TY_ARRAY) return plain(t->elem);
    if (t->kind != TY_STRUCT) return one_value(t) || t->kind == TY_BAD;
    for (int i = 0; i < t->sd->nfields; i++)
        if (!plain(t->sd->fields[i]->type)) return 0;
    return 1;
}

/* one value or list of a constant table, for a place of type t */
static void check_init(ConstDecl *cd, Type *t, Init *in) {
    if (t->kind == TY_BAD) return;
    if (one_value(t)) {
        CV cv;
        if (!in->e) { diag(in->loc, "%s wants a %s here, not a list", cd->name, type_str(t)); return; }
        if (in->e->kind == EX_STR) diag(in->loc, "%s wants a %s here, not text", cd->name, type_str(t));
        else if (const_eval(in->e, &cv, 0) && !const_as(t, in->e, cv, &in->i, &in->f)) diag(in->loc, "%s wants a constant %s here", cd->name, type_str(t));
        return;
    }
    if (in->e) {
        if (in->e->kind == EX_STR && t->kind == TY_ARRAY && t->elem->kind == TY_BYTE) {
            if (t->count < 0) t->count = in->e->ival ? (int)in->e->ival : 1;
            if (in->e->ival > t->count) diag(in->loc, "this text has %d bytes, and there is room for %d", (int)in->e->ival, t->count);
        } else diag(in->loc, "%s wants a list in braces here, for %s", cd->name, type_str(t));
        return;
    }
    int next = 0;
    for (int i = 0; i < in->n; i++) {
        Init *item = in->items[i];
        if (t->kind == TY_STRUCT) {
            if (!t->sd->nfields) { diag(item->loc, "%s has no fields to initialise", t->sd->name); return; }
            if (item->at) { diag(item->loc, "%s is a struct: name a field, as in .%s =", type_str(t), t->sd->fields[0]->name); return; }
            if (item->field) {
                for (next = 0; next < t->sd->nfields && strcmp(t->sd->fields[next]->name, item->field); next++) { }
                if (next == t->sd->nfields) { diag(item->loc, "%s has no field '%s'", t->sd->name, item->field); return; }
            }
            if (next >= t->sd->nfields) { diag(item->loc, "%s has only %d fields", t->sd->name, t->sd->nfields); return; }
            item->field = t->sd->fields[next]->name;
            for (int k = 0; k < i; k++)
                if (!strcmp(in->items[k]->field, item->field)) { diag(item->loc, "%s is given twice", item->field); return; }
            check_init(cd, t->sd->fields[next++]->type, item);
            continue;
        }
        if (item->field) { diag(item->loc, "%s is an array: name an element, as in [2] =", type_str(t)); return; }
        if (item->at) {
            CV cv;
            if (!const_eval(item->at, &cv, 0)) return;
            if (cv.kind != TY_INT && cv.kind != TY_ENUM) { diag(item->at->loc, "which element it is must be an int or a member of an enum"); return; }
            if (cv.i < next) { diag(item->at->loc, cv.i < 0 ? "there is no element %d" : "element %d comes after a later one: give them in order, each once", (int)cv.i); return; }
            if (cv.i >= MAX_ARRAY) { diag(item->at->loc, "an array can have at most %d elements", MAX_ARRAY); return; }
            next = (int)cv.i;
        }
        if (t->count >= 0 && next >= t->count) { diag(item->loc, "%s has only %d elements", type_str(t), t->count); return; }
        item->place = next++;
        check_init(cd, t->elem, item);
    }
    if (t->kind == TY_ARRAY && t->count < 0) {
        if (!next) diag(in->loc, "%s is empty", cd->name);
        t->count = next ? next : 1;
    }
}

static void check_table(Program *p, ConstDecl *cd) {
    int errors = cb_nerrors;
    resolve_type(p, cd->type, 0);
    if (cb_nerrors != errors) return;
    if (!plain(cd->type)) { diag(cd->loc, "constant %s: a table holds numbers, bools, enums, Errors, and structs and arrays of them", cd->name); return; }
    check_init(cd, cd->type, cd->table);
    if (cb_nerrors == errors && cb_type_layout(cd->type, &(int64_t){ 0 }) < 0) diag(cd->loc, "constant %s is larger than %lld MB", cd->name, (long long)(CB_MAX_TYPE_BYTES >> 20));
}

#define MAX_TYPE_BYTES CB_MAX_TYPE_BYTES

static int64_t cb_type_bytes(Type *t) {
    int64_t a;
    return cb_type_layout(t, &a);
}

static void check_value_cycle(StructDecl *sd) {
    if (sd->visiting == 2) return;
    if (sd->visiting == 1) { diag(sd->loc, "struct %s contains itself by value; use %s@ for a reference", sd->name, sd->name); return; }
    sd->visiting = 1;
    for (int i = 0; i < sd->nfields; i++) {
        Type *t = sd->fields[i]->type;
        while (t->kind == TY_ARRAY) t = t->elem;
        if (t->kind == TY_STRUCT) check_value_cycle(t->sd);
    }
    sd->visiting = 2;
}

/* A fixed row is a single-field value in the existing schema format.
 * Its name includes the rank and leaf type, but deliberately not the
 * lengths, so the holder migrates the overlapping part on every axis.
 * Each vector gets a private dense pool named for its global. */
static void storage_types(Program *p, StructDecl *sd, Field *f) {
    Type *t = f->type;
    if (t->kind != TY_ARRAY && t->kind != TY_VECTOR) return;
    if (t->kind == TY_VECTOR && cb_type_bytes(t->elem) < 0)
        diag(f->loc, "a growable array element exceeds the type size limit");
    Type *base = t->elem;
    int rank = 0;
    while (base->kind == TY_ARRAY) { rank++; base = base->elem; }
    const char *leaf = base->kind == TY_HANDLE ? base->sd->name : type_str(base);
    for (Type *d = t; d->kind == TY_ARRAY || d->kind == TY_VECTOR; d = d->elem) {
        if (d == t && d->kind == TY_ARRAY) continue;
        d->storage = p->nstructs + 1 + p->nstorage;
        d->storage_name = d->kind == TY_VECTOR ? xfmt("!vec_%s", f->name)
            : xfmt("!row%d_%d_%zu_%s_%zu_%s_%s", rank--, base->kind, strlen(leaf), leaf, strlen(sd->name), sd->name, f->name);
        PUSH(p->storage, p->nstorage, d);
    }
}

/* C!'s memory has a layout that changes with the program, and C's has one that stays: they do not mix. */
static void not_c(Field *f) {
    Type *t = f->type;
    while (t->kind == TY_ARRAY || t->kind == TY_VECTOR) t = t->elem;
    if (t->kind == TY_STRUCT && t->sd->c_key) diag(f->loc, "%s is C's: C! keeps a pointer to one, `%s* %s`", t->sd->name, t->sd->name, f->name);
    else if (t->kind == TY_CFUNC) diag(f->loc, "C! keeps no functions in memory, not even C's: '%s' can be local", f->name);
}

static void declare_types(Program *p) {
    P = p;
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i];
        if (!strcmp(sd->name, "state")) diag(sd->loc, "'state' is reserved: it names the program's globals");
        for (int j = 0; j < i; j++)
            if (!strcmp(p->structs[j]->name, sd->name)) diag(sd->loc, "struct %s is defined twice", sd->name);
        if (find_enum(p, sd->name)) diag(sd->loc, "'%s' is both a struct and an enum", sd->name);
    }
    for (int i = 0; i < p->nenums; i++) {
        EnumDecl *ed = p->enums[i];
        for (int j = 0; j < i; j++)
            if (!strcmp(p->enums[j]->name, ed->name)) diag(ed->loc, "enum %s is defined twice", ed->name);
        if (ed->n == 0) diag(ed->loc, "enum %s has no members", ed->name);
        for (int a = 0; a < ed->n; a++) {
            EnumDecl *other;
            int v;
            if (find_enum_member(member_of(ed, a), &other, &v) && (other != ed || v != a))
                diag(ed->loc, "enum member '%s' is defined twice", ed->members[a]);
        }
    }
    if (p->nstructs > 1) qsort(p->structs, (size_t)p->nstructs, sizeof *p->structs, cmp_struct);
    if (p->nenums > 1) qsort(p->enums, (size_t)p->nenums, sizeof *p->enums, cmp_enum);
    if (p->nglobals > 1) qsort(p->globals, (size_t)p->nglobals, sizeof *p->globals, cmp_field);
    idx_reset();
    for (int i = 0; i < p->nstructs; i++) p->structs[i]->index = i;
    for (int i = 0; i < p->nenums; i++) p->enums[i]->index = i;
    /* Make global names visible to constant folding even in earlier declarations. */
    StructDecl *st = xalloc(sizeof *st);
    st->name = "state";
    st->is_old = p->is_old;
    st->fields = p->globals;
    st->nfields = p->nglobals;
    st->index = p->nstructs;
    p->state = st;

    /* A stable code derived from the name, so stored Errors survive swaps; constant tables and defaults hold them. */
    for (int i = 0; i < p->nerrors; i++)
        p->errors[i]->code = CB_E_USER + (int)(fnv1a(p->errors[i]->name, strlen(p->errors[i]->name), FNV_SEED) % 2000000000u);

    for (int i = 0; i < p->nconsts; i++) {
        ConstDecl *cd = p->consts[i];
        if (find_const(cd->name, cd->loc) != cd) diag(cd->loc, "constant %s is defined twice", cd->name);
        if (!cd->table) resolve_const(p, cd);       /* tables: once the structs are known */
    }

    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i];
        int before = cb_nerrors;
        for (int k = 0; k < sd->nfields; k++) {
            Field *f = sd->fields[k];
            for (int j = 0; j < k; j++)
                if (!strcmp(sd->fields[j]->name, f->name)) diag(f->loc, "%s.%s is defined twice", sd->name, f->name);
            resolve_type(p, f->type, 0);
            p->pointers |= holds_pointer(f->type);
            not_c(f);
        }
        diag_instance(sd->instance, before);
    }
    for (int k = 0; k < st->nfields; k++) {
        Field *f = st->fields[k];
        /* Globals are sorted by name. Only the adjacent run can match. */
        for (int j = k - 1; j >= 0 && !strcmp(st->fields[j]->name, f->name); j--)
            diag(f->loc, "global '%s' is defined twice", f->name);
        resolve_type(p, f->type, 0);
        p->pointers |= holds_pointer(f->type);
        not_c(f);
    }
    if (p->pointers) p->uses_unsafe = 1;
    if (p->is_old && p->pointers) {
        st->laid = 1;
        st->align = 16;
        st->used = p->state_used;
        st->size = (p->state_used + 15) / 16 * 16;
        if (!st->size) st->size = 16;
    }
    for (int i = 0; i < p->nstructs; i++) check_value_cycle(p->structs[i]);
    check_value_cycle(st);
    if (cb_nerrors) return;
    for (int i = 0; i <= p->nstructs; i++) {
        StructDecl *sd = i < p->nstructs ? p->structs[i] : st;
        for (int k = 0; k < sd->nfields; k++) storage_types(p, sd, sd->fields[k]);
        for (int k = 0; k < sd->nfields; k++) {
            Type *t = sd->fields[k]->type;
            while (t->kind == TY_ARRAY || t->kind == TY_VECTOR) t = t->elem;
            if (unsign(t->kind) || (small(t->kind) && t->kind != TY_BYTE)) {
                p->more_kinds = 1;
                if (p->floor_needed < CB_KINDS_LEVEL) {
                    p->floor_needed = CB_KINDS_LEVEL;
                    p->floor_needed_by = xfmt("%s in memory", type_str(t));
                }
            }
            if (t->kind == TY_LONG || t->kind == TY_DOUBLE || t->kind == TY_ULONG) {
                p->wide_schema = 1;
                if (p->floor_needed < CB_WIDE_LEVEL) {
                    p->floor_needed = CB_WIDE_LEVEL;
                    p->floor_needed_by = "64-bit memory";
                }
            }
        }
        Type whole = { TY_STRUCT };
        whole.sd = sd;
        if (cb_type_bytes(&whole) < 0) {
            if (sd == st) diag(sd->nfields ? sd->fields[0]->loc : sd->loc, "the globals add up to more than %lld MB", (long long)(MAX_TYPE_BYTES >> 20));
            else diag(sd->loc, "struct %s is larger than %lld MB", sd->name, (long long)(MAX_TYPE_BYTES >> 20));
        }
    }
    if (p->nstructs + p->nstorage > INT16_MAX || p->nenums > INT16_MAX)
        diag((Loc){ 0 }, "too many types for the schema");
    if (cb_nerrors) return;
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i];
        int before = cb_nerrors;
        for (int k = 0; k < sd->nfields; k++) check_default(sd->fields[k], sd->name);
        diag_instance(sd->instance, before);
    }
    for (int k = 0; k < st->nfields; k++) check_default(st->fields[k], "state");
    for (int i = 0; i < p->nconsts; i++)
        if (p->consts[i]->table) check_table(p, p->consts[i]);
}

/* What several files say of one function of C's is one function, and has to be the same. */
static void check_externs(Program *p) {
    NameMap said = { 0 };
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (!f->is_extern) continue;
        const char *c = f->c_name ? f->c_name : cinc_short(f->name);
        Func *o = find_func(f->name);
        if (o == f) o = cb_extern_known(f) ? NULL : nmap_get(&said, c);      /* under other names, in modules: what compilers know has no declaration to clash */
        nmap_put(&said, c, f);
        if (!o || o == f) continue;
        int same = !strcmp(c, o->c_name ? o->c_name : cinc_short(o->name)) && f->nparams == o->nparams && f->variadic == o->variadic && type_eq(f->ret, o->ret);
        for (int k = 0; same && k < f->nparams; k++) same = type_eq(f->params[k]->type, o->params[k]->type);
        if (!same) diag(f->loc, "extern %s is something else in %s, line %d: C has only one", c, short_path(o->loc.file), o->loc.line);
    }
}

/* ---------- recursion ---------- */
static Func **tstack;
static int ntstack, tcounter;

static void tarjan(Func *f) {
    f->t_index = f->t_low = ++tcounter;
    PUSH(tstack, ntstack, f);
    f->t_on = 1;
    for (int i = 0; i < f->ncallees; i++) {
        Func *g = f->callees[i];
        if (!g->t_index) { tarjan(g); if (g->t_low < f->t_low) f->t_low = g->t_low; }
        else if (g->t_on && g->t_index < f->t_low) f->t_low = g->t_index;
    }
    if (f->t_low == f->t_index) {
        int id = P->nscc++, size = 0;
        Func *g, *first = NULL;
        do {
            g = tstack[--ntstack];
            g->t_on = 0;
            g->scc = id;
            size++;
            if (!first) first = g;
        } while (g != f);
        int self = 0;
        for (int i = 0; i < f->ncallees; i++)
            if (f->callees[i] == f) self = 1;
        if (size > 1 || self) {
            for (int i = 0; i < P->nfuncs; i++)
                if (P->funcs[i]->scc == id) P->funcs[i]->recursive = 1;
        }
    }
}

/* ---------- compatibility with the running version ---------- */
static int compat(Type *o, Type *n) {
    if (o->kind == TY_ARRAY || n->kind == TY_ARRAY || o->kind == TY_VECTOR || n->kind == TY_VECTOR) {
        if (o->kind != n->kind) return 0;
        return compat(o->elem, n->elem);
    }
    if (o->kind != n->kind) return 0;
    switch (o->kind) {
    case TY_PTR: return o->elem->kind == TY_VOID || n->elem->kind == TY_VOID || o->elem->kind == TY_BYTE || n->elem->kind == TY_BYTE || compat(o->elem, n->elem);
    case TY_STRUCT: case TY_HANDLE: return !strcmp(o->sd->name, old_name(n->sd));
    case TY_ENUM: return !strcmp(o->ed->name, n->ed->name);
    default: return 1;
    }
}

/* Renaming pairs a removed name with an added name. Neither may already
 * have a partner, even implicitly: a pool must never be transferred twice.
 * Resolve types first so field checks also see renamed handle targets. */
static void check_renames(Program *p) {
    if (!p->nrenames) return;
    if (!p->old) { diag(p->renames[0]->loc, "renames require a running program"); return; }
    p->migration_v2 = 1;
    for (int i = 0; i < p->nrenames; i++) {
        Rename *r = p->renames[i];
        if (r->owner) continue;
        StructDecl *od = find_struct(p->old, r->from), *sd = find_struct(p, r->to);
        if (!od || !sd || find_struct(p, r->from) || find_struct(p->old, r->to)) {
            diag(r->loc, "rename needs a removed struct '%s' and an added struct '%s'", r->from, r->to);
            continue;
        }
        for (int j = 0; j < i; j++) {
            Rename *prev = p->renames[j];
            if (!prev->owner && (!strcmp(r->from, prev->from) || !strcmp(r->to, prev->to)))
                diag(r->loc, "a struct can only be renamed once");
        }
        sd->renamed_from = od;
        r->type_index = sd->index;
        r->field_index = -1;
    }
    for (int i = 0; i < p->nrenames; i++) {
        Rename *r = p->renames[i];
        if (!r->owner) continue;
        StructDecl *sd = find_struct(p, r->owner);
        StructDecl *od = sd ? find_struct(p->old, old_name(sd)) : NULL;
        if (!od) { diag(r->loc, "no matching struct for rename in '%s'", r->owner); continue; }
        Field *of = find_field(od, r->from), *nf = find_field(sd, r->to);
        if (!of || !nf || find_field(sd, r->from) || find_field(od, r->to)) {
            diag(r->loc, "rename in %s needs a removed field '%s' and an added field '%s'", r->owner, r->from, r->to);
            continue;
        }
        if (!compat(of->type, nf->type))
            diag(r->loc, "rename from %s to %s changes type: use a migrate body", r->from, r->to);
        for (int j = 0; j < i; j++) {
            Rename *prev = p->renames[j];
            if (prev->owner && !strcmp(prev->owner, r->owner) &&
                (!strcmp(r->from, prev->from) || !strcmp(r->to, prev->to)))
                diag(r->loc, "a field can only be renamed once in %s", r->owner);
        }
        r->type_index = sd->index;
        for (int k = 0; k < sd->nfields; k++)
            if (sd->fields[k] == nf) r->field_index = k;
    }
    if (cb_nerrors) return;
    /* Backing pools and row types also carry names derived from their
     * owner, field and element. Follow each physical rename exactly once. */
    int explicit_count = p->nrenames;
    for (int i = 0; i <= p->nstructs; i++) {
        StructDecl *sd = i == p->nstructs ? p->state : p->structs[i];
        StructDecl *od = find_struct(p->old, old_name(sd));
        if (!od) continue;
        for (int k = 0; k < sd->nfields; k++) {
            Type *n = sd->fields[k]->type;
            if (n->kind != TY_VECTOR && n->kind != TY_ARRAY) continue;
            const char *key = sd->fields[k]->name;
            for (int j = 0; j < explicit_count; j++) {
                Rename *r = p->renames[j];
                if (r->type_index == i && r->field_index == k) key = r->from;
            }
            Field *before = find_field(od, key);
            if (!before || !compat(before->type, n)) continue;
            Type *o = before->type;
            for (; n->kind == TY_VECTOR || n->kind == TY_ARRAY; n = n->elem, o = o->elem) {
                if (!n->storage_name || !strcmp(n->storage_name, o->storage_name)) continue;
                Rename *r = xalloc(sizeof *r);
                r->from = o->storage_name;
                r->to = n->storage_name;
                r->type_index = n->storage;
                r->field_index = -1;
                PUSH(p->renames, p->nrenames, r);
            }
        }
    }
}

static void check_against_old(Program *p) {
    Program *old = p->old;
    for (int i = 0; i <= p->nstructs; i++) {
        StructDecl *sd = i < p->nstructs ? p->structs[i] : p->state;
        StructDecl *od = find_struct(old, old_name(sd));
        if (!od) continue;
        for (int k = 0; k < sd->nfields; k++) {
            Field *f = sd->fields[k];
            Field *of = find_field(od, f->name);
            if (!of || compat(of->type, f->type)) continue;
            if (of->type->kind == TY_VECTOR || f->type->kind == TY_VECTOR) {
                diag(f->loc, "growable array '%s' changed type; migrate the element struct or use a new global name", f->name);
                continue;
            }
            if (sd->migrate) continue;
            if (sd == p->state)
                diag(f->loc, "global '%s' changed type from %s to %s while the program is running: add `migrate state(old, new) { ... }` to migrate.cbang to say how to convert it",
                     f->name, type_str(of->type), type_str(f->type));
            else
                diag(f->loc, "%s.%s changed type from %s to %s while the program is running: add `migrate %s(old, new) { ... }` to migrate.cbang to say how to convert it",
                     sd->name, f->name, type_str(of->type), type_str(f->type), sd->name);
        }
    }
}

static void check_func(Func *f) {
    if (f->is_extern) return;
    F = f;
    unsafe_level = f->is_unsafe;
    nscope = 0;
    enclosing_loop = NULL;
    par_level = 0;
    for (int i = 0; i < f->nparams; i++) {
        if (f->params[i]->type->kind == TY_SLICE && !f->params[i]->type->readonly) impure("a mutable view parameter");
        f->params[i]->is_param = i + 1;
        declare_local(f->params[i], f->params[i]->loc);
    }
    if (f->is_unsafe) { impure("unsafe code"); warm_forbid("unsafe code"); }
    if (f->otherwise) {
        CV cv;
        cx(f->otherwise, 0);
        if (!coerce(&f->otherwise, f->ret)) diag(f->otherwise->loc, "%s returns %s, not %s", f->name, type_str(f->ret), type_str(f->otherwise->type));
        else if (f->otherwise->kind != EX_NULL && !const_eval(f->otherwise, &cv, 1)) diag(f->otherwise->loc, "what stands in for an Error is a constant");
    }
    for (int i = 0; i < f->nparams; i++) whole(f->params[i]->type, f->params[i]->loc);
    whole(f->ret, f->loc);
    cs(f->body);
    if (f->ret->kind != TY_VOID && !always_returns(f->body))
        diag(f->loc, "%s must return %s on every path", f->name, type_str(f->ret));
    unsafe_level = 0;
    F = NULL;
}

void cb_check(Program *p, const char *entry_file) {
    cb_specialize(p);
    cb_modules(p);
    if (cb_nerrors) return;
    idx_reset();
    if (p->running) {
        declare_types(p->running);
        if (cb_nerrors) return;
    }
    declare_types(p);
    p->pointers |= p->running && p->running->pointers;
    /* Validate even type arguments unused by the body. */
    for (int i = 0; i < p->ninstances; i++) {
        Instance *in = p->instances[i];
        for (int k = 0; k < in->nargs; k++) resolve_type(p, in->args[k], 0);
    }
    if (cb_nerrors) return;
    P = p;

    for (int i = 0; i < p->nerrors; i++) {
        ErrorDecl *ed = p->errors[i];
        int dummy;
        for (int j = 0; builtin_errors[j].name; j++)
            if (!strcmp(builtin_errors[j].name, cinc_short(ed->name))) diag(ed->loc, "'%s' is a built-in Error", ed->name);
        for (int j = 0; j < i; j++)
            if (!strcmp(p->errors[j]->name, ed->name)) diag(ed->loc, "error %s is defined twice", ed->name);
        for (int j = 0; j < i; j++)
            if (p->errors[j]->code == ed->code && strcmp(p->errors[j]->name, ed->name))
                diag(ed->loc, "errors %s and %s collide; rename one", ed->name, p->errors[j]->name);
        (void)dummy;
    }

    /* signatures first, so calls can be checked in any order */
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        int before = cb_nerrors;
        f->index = i;
        const Func *other = find_func(f->name);
        if (other != f && f->is_extern != other->is_extern && (f->is_export || other->is_export)) diag(f->is_extern ? f->loc : other->loc, "%s is written in C! now, in %s: take this extern away, it is called like any function", f->name, short_path(f->is_extern ? other->loc.file : f->loc.file));
        else if (other != f && !(f->is_extern && other->is_extern)) diag(f->loc, "function %s is defined twice", f->name);
        if (!strcmp(f->name, "print") || !strcmp(f->name, "alive") || !strcmp(f->name, "count") || !strcmp(f->name, "len"))
            diag(f->loc, "'%s' is built in", f->name);
        resolve_type(p, f->ret, 1);
        if (f->is_extern && (f->ret->kind == TY_HANDLE || f->ret->kind == TY_ERR)) diag(f->loc, "C has no %s to return", type_str(f->ret));
        if (f->ret->kind == TY_ARRAY) diag(f->loc, "functions cannot return arrays");
        views_ok = 1;
        for (int k = 0; k < f->nparams; k++) {
            resolve_type(p, f->params[k]->type, 0);
            if (f->params[k]->type->kind == TY_SLICE) f->params[k]->readonly = 1;
            if (f->is_extern && f->params[k]->type->kind == TY_SLICE) diag(f->params[k]->loc, "C takes a pointer and a length, not a view: `%s%s* %s`", f->params[k]->type->readonly ? "const " : "", type_str(f->params[k]->type->elem), f->params[k]->name);
        }
        views_ok = 0;
        if (f->ret->kind == TY_SLICE) diag(f->loc, "functions cannot return views");
        f->depth_limit = DEFAULT_DEPTH;
        if (f->has_depth) {
            CV cv;
            if (const_eval(f->depth_expr, &cv, 0)) {
                if (cv.kind != TY_INT || cv.i < 1 || cv.i > 100000000) diag(f->loc, "depth must be an int between 1 and 100000000");
                else f->depth_limit = (int)cv.i;
            }
        }
        diag_instance(f->instance, before);
    }
    if (cb_nerrors) return;
    check_externs(p);
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (!f->is_export) continue;
        cinc_export(p, f);
        if (f->budget_expr) {
            CV cv;
            if (const_eval(f->budget_expr, &cv, 0) && ((cv.kind != TY_INT && cv.kind != TY_LONG) || cv.i < 1)) diag(f->loc, "budget takes a whole number of steps");
            else f->budget = cv.i;
        }
        for (int k = 0; k < i; k++)
            if (p->funcs[k]->is_export && !strcmp(cinc_short(p->funcs[k]->name), cinc_short(f->name)) && ((p->funcs[k]->c && f->c) || !strcmp(p->funcs[k]->loc.file, f->loc.file)))
                diag(f->loc, "C knows one %s: %s is another", cinc_short(f->name), p->funcs[k]->name);
        if (p->floor_needed < CB_EXPORT_LEVEL) {
            p->floor_needed = CB_EXPORT_LEVEL;
            p->floor_needed_by = "a function for C";
        }
    }
    if (cb_nerrors) return;

    /* No implicit conversions across a registry contract. Parameter 0
     * on the dispatcher is its extra member index. */
    for (int i = 0; i < p->nfuncs; i++) {
        Func *impl = p->funcs[i], *f = impl->contract;
        if (!f) continue;
        int match = impl->nparams + 1 == f->nparams && type_eq(f->ret, impl->ret);
        for (int a = 0; match && a < impl->nparams; a++)
            match = type_eq(f->params[a + 1]->type, impl->params[a]->type);
        if (!match) diag(impl->loc, "signature of %s must match %s exactly", impl->name, f->name);
    }
    if (cb_nerrors) return;

    check_renames(p);
    /* migrate functions */
    for (int i = 0; i < p->nmigrates; i++) {
        Func *f = p->migrates[i];
        StructDecl *sd = find_struct(p, f->mig_type);
        StructDecl *od = p->old && sd ? find_struct(p->old, old_name(sd)) : NULL;
        if (!sd) { diag(f->loc, "migrate %s: there is no struct %s in the new program", f->mig_type, f->mig_type); continue; }
        if (!od) { diag(f->loc, "migrate %s: the running program has no %s to migrate from", f->mig_type, f->mig_type); continue; }
        if (sd->migrate) { diag(f->loc, "migrate %s is defined twice", f->mig_type); continue; }
        if (!strcmp(f->mig_old, f->mig_new)) { diag(f->loc, "migrate needs two different names"); continue; }
        sd->migrate = f;
        f->mig_sd = sd;
        f->mig_old_sd = od;
    }
    if (cb_nerrors) return;

    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        int before = cb_nerrors;
        check_func(f);
        diag_instance(f->instance, before);
    }
    for (int i = 0; i < p->nmigrates; i++) {
        Func *f = p->migrates[i];
        if (!f->mig_sd) continue;
        F = f;
        nscope = 0;
        enclosing_loop = NULL;
        Type *ot = xalloc(sizeof *ot), *nt = xalloc(sizeof *nt);
        ot->kind = TY_STRUCT; ot->sd = f->mig_old_sd;
        nt->kind = TY_STRUCT; nt->sd = f->mig_sd;
        Var *vo = xalloc(sizeof *vo), *vn = xalloc(sizeof *vn);
        vo->name = f->mig_old; vo->type = ot; vo->is_ref = 1; vo->readonly = 1;
        vn->name = f->mig_new; vn->type = nt; vn->is_ref = 1;
        push_var(vo);
        push_var(vn);
        PUSH(f->params, f->nparams, vo);
        PUSH(f->params, f->nparams, vn);
        cs(f->body);
        F = NULL;
    }

    Func *warm = find_func("cbang_prewarm");
    if (warm && !warm->nparams && warm->ret->kind == TY_VOID) check_warm(warm);
    Func *init = find_func("init"), *tick = find_func("tick");
    Func *entry[2] = { init, tick };
    const char *names[2] = { "init", "tick" };
    for (int i = 0; i < 2; i++) {
        Loc none = { entry_file, 1, 1 };
        if (!entry[i]) { diag(none, "main.cbang must define `void %s()`", names[i]); continue; }
        if (entry[i]->ret->kind != TY_VOID || entry[i]->nparams) diag(entry[i]->loc, "%s must be `void %s()`", names[i], names[i]);
        if (entry_file && strcmp(entry[i]->loc.file, entry_file)) diag(entry[i]->loc, "%s must be defined in main.cbang", names[i]);
    }
    if (cb_nerrors) return;

    for (int i = 0; i < p->nfuncs; i++) {       /* what the holder calls has to be able to give it an Error */
        Func *f = p->funcs[i];
        if (f->is_unsafe && (f == init || f == tick || f->island_entry || !strcmp(f->name, "cbang_prewarm") || !strcmp(f->name, "cbang_restore")))
            diag(f->loc, "%s must be an ordinary function; it can hold an unsafe block", f->name);
    }
    for (int i = 0; i < p->nfuncs; i++)
        if (p->funcs[i]->island_entry) check_island(p->funcs[i]);
    if (p->pointers && p->floor_needed < CB_POINTERS_LEVEL) {
        p->floor_needed = CB_POINTERS_LEVEL;
        p->floor_needed_by = "a pointer in memory";
    }
    if (p->uses_unsafe && p->floor_needed < CB_UNSAFE_LEVEL) {
        p->floor_needed = CB_UNSAFE_LEVEL;
        p->floor_needed_by = "unsafe code";
    }
    if (cb_nerrors) return;
    /* A phase reports directly to the holder. Keep it on the game thread
     * even when a parallel job calls an ordinary helper indirectly. */
    if (tick->has_phase) {
        for (int i = 0; i < p->nfuncs + p->nmigrates; i++) {
            Func *caller = i < p->nfuncs ? p->funcs[i] : p->migrates[i - p->nfuncs];
            for (int j = 0; j < caller->ncallees; j++)
                if (caller->callees[j] == tick)
                    diag(caller->loc, "tick with phases can only be called by the holder");
        }
        if (cb_nerrors) return;
    }

    tcounter = 0;
    ntstack = 0;
    p->nscc = 0;
    for (int i = 0; i < p->nfuncs; i++) p->funcs[i]->scc = -1;
    for (int i = 0; i < p->nfuncs; i++)
        if (!p->funcs[i]->t_index) tarjan(p->funcs[i]);
    p->ndepth = 0;
    for (int i = 0; i < p->nfuncs; i++)
        if (p->funcs[i]->recursive) p->funcs[i]->depth_slot = p->ndepth++;
    for (int i = 0; i < p->nfuncs; i++) {
        Func *f = p->funcs[i];
        if (!f->is_inline) continue;
        if (f->recursive) diag(f->loc, "%s calls itself: `inline` cannot put a copy of it into every call", f->name);
        else if (f->island_entry || f == init || f == tick || !strcmp(f->name, "cbang_prewarm") || !strcmp(f->name, "cbang_restore")) diag(f->loc, "%s is not called by the program but by cbang: `inline` does nothing for it", f->name);
    }

    for (int i = 0; i < p->nmigrates; i++) check_helper(p->migrates[i]);
    if (p->old) check_against_old(p);
    if (!cb_nerrors && p->pointers) cb_layout(p);
    if (!cb_nerrors) cb_effects(p);
}

StructDecl *cb_find_struct(Program *p, const char *name) { return find_struct(p, name); }
Field *cb_find_field(StructDecl *sd, const char *name) { return find_field(sd, name); }

/* what a pointer to something of C's is, as memory */
static const char *stored(Type *t) {
    Type *b = t;
    int stars = 0;
    for (; b->kind == TY_PTR; b = b->elem) stars++;
    return stars && ((b->kind == TY_STRUCT && b->sd->c_key) || b->kind == TY_CFUNC || b->kind == TY_COTHER) ? "void*" : type_str(t);
}

/* ---------- schema text: the layout of all memory, as C! declarations ---------- */
char *cb_schema_text(Program *p) {
    Buf b = { 0 };
    buf_puts(&b, "");
    for (int i = 0; i < p->nenums; i++) {
        EnumDecl *ed = p->enums[i];
        buf_printf(&b, "enum %s {", ed->name);
        for (int k = 0; k < ed->n; k++) buf_printf(&b, "%s %s", k ? "," : "", ed->members[k]);
        buf_puts(&b, " }\n");
    }
    for (int i = 0; i <= p->nstructs; i++) {
        StructDecl *sd = i < p->nstructs ? p->structs[i] : p->state;
        if (i < p->nstructs && sd->laid) buf_printf(&b, "struct %s fixed %lld %lld %d%s {", sd->name, (long long)sd->size, (long long)sd->used, sd->align, sd->uncleared ? " !" : "");
        else if (i < p->nstructs) buf_printf(&b, "struct %s {", sd->name);
        else if (sd->laid) buf_printf(&b, "fixed %lld;\n", (long long)sd->used);
        for (int k = 0; k < sd->nfields; k++) {
            Field *f = sd->fields[k];
            Type *t = f->type;
            const char *sep = i < p->nstructs ? " " : "";
            if (t->kind == TY_ARRAY || t->kind == TY_VECTOR) {
                const char *suffix = array_suffix(&t);
                buf_printf(&b, "%s%s %s%s", sep, stored(t), f->name, suffix);
            }
            else buf_printf(&b, "%s%s %s", sep, stored(t), f->name);
            if (sd->laid) buf_printf(&b, " @%lld%s", (long long)f->at, f->pinned ? " !" : "");
            buf_puts(&b, ";");
            if (i == p->nstructs) buf_puts(&b, "\n");
        }
        if (i < p->nstructs) buf_puts(&b, " }\n");
    }
    return b.p;
}

/* ---------- worst-case stack, from the compiler's per-function frame sizes ---------- */
typedef struct {
    int first;
    long total;
} StackGroup;

static long scc_bound(Program *p, int id, const StackGroup *groups, const int *next) {
    int64_t self = 0, out = 0;
    for (int i = groups[id].first; i >= 0; i = next[i]) {
        Func *f = p->funcs[i];
        /* Some .su reports exclude by-value arguments placed on the
         * caller's stack. In recursion each live frame may require a
         * separate copy, even when the compiler optimized this test case. */
        int64_t frame = f->frame;
        if (f->recursive) {
            /* Each struct fits in a long even on Windows, their sum need not. */
            int64_t args = 0;
            for (int j = 0; j < f->nparams; j++) {
                Type *t = f->params[j]->type;
                if (t->kind == TY_STRUCT) args += cb_type_bytes(t);
            }
            if (args > frame) frame = args;
        }
        long depth = f->recursive ? f->depth_limit : 1;
        if (frame > (CB_THREAD_STACK - self) / depth) return CB_THREAD_STACK;
        self += frame * depth;
        for (int k = 0; k < f->ncallees; k++) {
            if (f->callees[k]->scc == id) continue;
            long b = groups[f->callees[k]->scc].total;
            if (b > out) out = b;
        }
    }
    return self + out > CB_THREAD_STACK ? CB_THREAD_STACK : self + out;
}

long cb_stack_bound(Program *p, const char *su_text) {
    long other = 0;
    NameMap by_name = { 0 };
    for (int i = 0; i < p->nfuncs; i++) {
        p->funcs[i]->frame = 0;
        nmap_put(&by_name, cb_cname(p->funcs[i]->name), p->funcs[i]);
    }
    const char *line = su_text;
    while (line && *line) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        char *row = xstrndup(line, len);
        char *tab = strchr(row, '\t');
        if (tab) {
            *tab = 0;
            long size = strtol(tab + 1, NULL, 10);
            char *name = strrchr(row, ':');
            name = name ? name + 1 : row;
            if (!strncmp(name, "fn_", 3)) {
                /* GCC may clone a function as fn_name.constprop.0 or .isra.0. */
                char *suffix = strchr(name, '.');
                if (suffix) *suffix = 0;
                Func *f = nmap_get(&by_name, name + 3);
                if (f && size > f->frame) f->frame = size;     /* a function copied into several pieces: its largest frame */
            } else if (size > other) other = size;
        }
        free(row);
        line = nl ? nl + 1 : NULL;
    }
    nmap_clear(&by_name);
    /* A very large frame may already have saturated strtol. Do not add to it. */
    if (!p->nscc || other >= (long)CB_THREAD_STACK) return other;
    /* Tarjan numbers each group when it finishes, so the groups called
     * from it already have smaller numbers. Visit each function just once. */
    StackGroup *groups = xalloc(sizeof *groups * (size_t)p->nscc);
    int *next = xalloc(sizeof *next * (size_t)p->nfuncs);
    for (int id = 0; id < p->nscc; id++) groups[id].first = -1;
    for (int i = p->nfuncs - 1; i >= 0; i--) {
        StackGroup *group = &groups[p->funcs[i]->scc];
        next[i] = group->first;
        group->first = i;
    }
    long worst = 0;
    for (int id = 0; id < p->nscc; id++) {
        groups[id].total = scc_bound(p, id, groups, next);
        if (groups[id].total > worst) worst = groups[id].total;
    }
    free(next);
    free(groups);
    return worst + other;
}
