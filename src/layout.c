/* layout.c: where everything lies in memory.
 *
 * Most programs leave that to the C compiler. The holder knows every value
 * they have, so a change to the running program can move all of it. Memory
 * that holds pointers cannot be moved: nobody knows where all the pointers
 * are (C libraries keep some, others are half of a number). There the rule is
 * that nothing a pointer may point to ever moves or changes its size:
 *
 * - A struct that is pointed to anywhere in the program keeps its fields
 *   where they are, whatever their order in the source. One of 128 bytes and
 *   more starts with spare room at its end, zeros, for fields still to come.
 *   A field that is gone leaves a hole that is not used again.
 * - The globals lie in one block that stays where it is, too. New ones, and
 *   those that change their size and are not pointed to, go to its end.
 *
 * What does not fit is refused when it is compiled, before anything changes.
 * The running program's places are part of its schema text. */
#include "cbang.h"
#include "clayout.h"
#include "cinc.h"

#define SPARE_MIN 128       /* structs of this size and more get spare room: smaller ones would be slower */

static int64_t up(int64_t v, int64_t a) { return (v + a - 1) / a * a; }

/* An eighth, for structs of `min` bytes and more. C files give it to smaller ones too: they know which of
 * their structs lie in rows, where every byte counts (clayout.c). */
int64_t cb_roomy_size(int64_t end, int64_t align, int64_t min) {
    if (end < min) return end ? up(end, align) : 1;
    return up(end + (end / 8 > 16 ? end / 8 : 16), align);
}

/* A type's size and alignment as the generated C has it (emit.c); -1 once it
 * passes CB_MAX_TYPE_BYTES. */
int64_t cb_type_layout(Type *t, int64_t *align) {
    int64_t n, a, fa;
    switch (t->kind) {
    case TY_BOOL: case TY_BYTE: case TY_SBYTE: *align = 1; return 1;
    case TY_SHORT: case TY_USHORT: *align = 2; return 2;
    case TY_LONG: case TY_DOUBLE: case TY_ULONG: case TY_PTR: *align = 8; return 8;
    case TY_HANDLE: *align = 4; return 8;
    case TY_STRUCT:
        if (t->sd->laid) { *align = t->sd->align; return t->sd->size; }
        n = 0;
        a = 1;
        for (int i = 0; i < t->sd->nfields; i++) {
            int64_t f = cb_type_layout(t->sd->fields[i]->type, &fa);
            if (f < 0) return -1;
            if (fa > a) a = fa;
            n = up(n, fa) + f;
            if (n > CB_MAX_TYPE_BYTES) return -1;
        }
        if (!t->sd->nfields) n = 1;
        n = up(n, a);
        *align = a;
        return n > CB_MAX_TYPE_BYTES ? -1 : n;
    case TY_ARRAY:
        n = cb_type_layout(t->elem, align);
        if (n < 0 || n * t->count > CB_MAX_TYPE_BYTES) return -1;
        return n * t->count;
    default: *align = 4; return 4;
    }
}

int cb_has_default(Type *t) {
    while (t->kind == TY_ARRAY) t = t->elem;
    if (t->kind != TY_STRUCT) return 0;
    for (int i = 0; i < t->sd->nfields; i++)
        if (t->sd->fields[i]->has_default || cb_has_default(t->sd->fields[i]->type)) return 1;
    return 0;
}

static Type *base(Type *t) {
    while (t->kind == TY_ARRAY || t->kind == TY_VECTOR) t = t->elem;
    return t;
}

const char *cb_was_name(const StructDecl *sd) { return sd->renamed_from ? sd->renamed_from->name : sd->moved_from ? sd->moved_from : sd->name; }

static Field *old_field(Program *p, StructDecl *od, StructDecl *sd, int k) {
    const char *name = sd->fields[k]->name;
    for (int i = 0; i < p->nrenames; i++)
        if (p->renames[i]->owner && p->renames[i]->type_index == sd->index && p->renames[i]->field_index == k) name = p->renames[i]->from;
    return cb_find_field(od, name);
}

/* The bytes of an old value mean the same in the new type, element by element. */
static int same_bytes(Type *o, Type *n) {
    if (o->kind != n->kind) return 0;
    switch (o->kind) {
    case TY_ARRAY: return o->count == n->count && same_bytes(o->elem, n->elem);
    case TY_VECTOR: return same_bytes(o->elem, n->elem);
    case TY_PTR:
        if (o->elem->kind == TY_VOID || n->elem->kind == TY_VOID || o->elem->kind == TY_BYTE || n->elem->kind == TY_BYTE) return 1;
        return o->elem->kind == n->elem->kind && (o->elem->kind == TY_STRUCT ? !strcmp(o->elem->sd->name, cb_was_name(n->elem->sd)) : same_bytes(o->elem, n->elem));
    case TY_HANDLE: return !strcmp(o->sd->name, cb_was_name(n->sd));
    case TY_ENUM:
        if (strcmp(o->ed->name, n->ed->name) || o->ed->n > n->ed->n) return 0;
        for (int i = 0; i < o->ed->n; i++)
            if (strcmp(o->ed->members[i], n->ed->members[i])) return 0;
        return 1;
    case TY_STRUCT: {
        if (strcmp(o->sd->name, cb_was_name(n->sd))) return 0;
        if (o->sd->laid && n->sd->laid) return 1;       /* lay() has seen to it */
        if (o->sd->nfields != n->sd->nfields || o->sd->laid || n->sd->laid || n->sd->migrate) return 0;
        for (int i = 0; i < o->sd->nfields; i++)
            if (strcmp(o->sd->fields[i]->name, n->sd->fields[i]->name) || !same_bytes(o->sd->fields[i]->type, n->sd->fields[i]->type)) return 0;
        return 1;
    }
    default: return 1;
    }
}

/* Without p->old this is the look at a change before its migration is read (compile.c): what does not fit is said the second time. */
static int is_c(const StructDecl *sd) { return sd->c_key != NULL; }

/* What the C files know a type of this file by: `Node` in src/x.cbang is what src/x.c would call `Node@src/x.c`. */
static const char *key_for(NameMap *seen, const char *name, Loc loc) {
    const char *dir = loc.file ? strstr(loc.file, "/changeable/") : NULL;
    if (!dir) return NULL;
    const char *path = dir + strlen("/changeable/");
    int n = (int)strlen(path) - (int)strlen("bang");
    const char *key = xfmt("%s@%.*s", cinc_short(name), n, path);
    if (nmap_get(seen, key)) key = xfmt("%s@%.*s", name, n, path);
    nmap_put(seen, key, seen);
    return key;
}
static void name_keys(Program *p) {
    NameMap seen = { 0 };
    for (int i = 0; i < p->nstructs; i++) if (!is_c(p->structs[i])) p->structs[i]->key = p->structs[i]->c_name ? p->structs[i]->c_name : key_for(&seen, p->structs[i]->name, p->structs[i]->loc);
    for (int i = 0; i < p->nenums; i++) p->enums[i]->key = key_for(&seen, p->enums[i]->name, p->enums[i]->loc);
    nmap_clear(&seen);
}

/* A struct that is in another module now is known by its own name, if only one that is gone had it. */
static void find_moved(Program *p, Program *was) {
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i], *from = NULL;
        if (is_c(sd) || sd->renamed_from || !(sd->pointed || sd->c_name) || cb_find_struct(was, sd->name)) continue;
        int n = 0;
        for (int k = 0; k < was->nstructs; k++) {
            StructDecl *od = was->structs[k];
            if (od->laid && !strcmp(cinc_short(od->name), cinc_short(sd->name)) && !cb_find_struct(p, od->name)) { from = od; n++; }
        }
        for (int k = 0; k < p->nstructs && n == 1; k++)
            if (k != i && !strcmp(cinc_short(p->structs[k]->name), cinc_short(sd->name)) && !cb_find_struct(was, p->structs[k]->name)) n = 0;
        if (n == 1) sd->moved_from = from->name;
    }
}

/* Structs that were C's until now: those a header names, those that x.c had when x.cbang is there instead, and
 * what these point to, whatever it is called now. */
static int still_c(StructDecl *sd) { const char *f = sd->loc.file; return !f || file_exists(xfmt("%.*s", (int)(strlen(f) - strlen("bang")), f)); }
static void find_c(Program *p, Program *was) {
    if (!p->from_state) return;
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i], *od = was ? cb_find_struct(was, cb_was_name(sd)) : NULL;
        if (is_c(sd) || (od && od->laid) || !sd->key) continue;
        sd->was_c = sd->c_name ? cl_held(p->from_state, sd->c_name) : still_c(sd) ? NULL : cl_type(p->from_state, sd->key);
    }
    for (int more = 1; more; ) {
        more = 0;
        for (int i = 0; i < p->nstructs; i++) {
            StructDecl *sd = p->structs[i];
            const LType *c = sd->was_c;
            for (int k = 0; c && k < sd->nfields; k++) {
                Type *t = sd->fields[k]->type;
                const char *s = NULL;
                for (int j = 0; j < c->nf; j++) if (!strcmp(c->f[j].name, sd->fields[k]->name)) s = c->f[j].sig;
                for (; s && ((t->kind == TY_PTR && *s == '*') || (t->kind == TY_ARRAY && *s == '[')); t = t->elem) s = *s == '*' ? s + 1 : strchr(s, ']') + 1;
                if (!s || *s != '{' || t->kind != TY_STRUCT || is_c(t->sd) || t->sd->was_c || (was && cb_find_struct(was, cb_was_name(t->sd)))) continue;
                if ((t->sd->was_c = cl_type(p->from_state, xstrndup(s + 1, strcspn(s + 1, "}"))))) more = 1;
            }
        }
    }
    for (int i = 0; i < p->nstructs; i++) if (p->structs[i]->was_c) p->structs[i]->pointed = 1;
}

#define REFUSE(p, ...) do { if ((p)->old) diag(__VA_ARGS__); (p)->own_layout = 1; } while (0)

/* the places the C compiler would give the fields; returns where the last ends */
static int64_t natural(StructDecl *sd, int64_t *align) {
    int64_t end = 0, a;
    *align = 1;
    for (int k = 0; k < sd->nfields; k++) {
        int64_t n = cb_type_layout(sd->fields[k]->type, &a);
        if (a > *align) *align = a;
        sd->fields[k]->at = up(end, a);
        end = sd->fields[k]->at + n;
    }
    return end;
}

static int same_shape(Type *a, Type *b) {
    for (; a->kind == b->kind && a->kind == TY_ARRAY; a = a->elem, b = b->elem) if (a->count != b->count) return 0;
    return a->kind == b->kind;
}

static void enum_moved(Program *p, EnumDecl *o, EnumDecl *n) {
    for (int i = 0; i < o->n && !n->said; i++)
        if (i >= n->n || strcmp(o->members[i], n->members[i])) {
            REFUSE(p, n->loc, "enum %s: %s would be another number than in the memory that is there, which something may point to: add new members at the end, or start the program again", n->name, o->members[i]);
            n->said = 1;
        }
}

static void lay(Program *p, StructDecl *sd) {
    if (sd->laid) return;
    for (int k = 0; k < sd->nfields; k++) {
        Type *b = base(sd->fields[k]->type);
        if (b->kind == TY_STRUCT) lay(p, b->sd);
    }
    if (!sd->pointed) return;
    int64_t align, end = natural(sd, &align);
    /* what C can hold has what C's have (clayout.c), unless they lie in rows */
    int min = sd->c_name || (p->has_c && sd->made && !sd->row && !sd->uncleared) ? 32 : SPARE_MIN;
    if (end >= min && align < 8 && !sd->c_name) align = 8;
    sd->size = cb_roomy_size(end, align, min);
    sd->used = end;
    sd->align = (int)align;
    sd->laid = 1;

    StructDecl *od = p->running && p->running->pointers ? cb_find_struct(p->running, cb_was_name(sd)) : NULL;
    if (sd->was_c) {                /* as C had it (what its fields are is compared in clayout.c) */
        const LType *c = sd->was_c;
        od = xalloc(sizeof *od);
        od->size = c->size;
        od->align = c->align;
        od->used = c->spare_at;
        od->uncleared = cl_dirty(c);
        for (int i = 0; i < c->nf; i++) {
            Field *f = xalloc(sizeof *f);
            f->name = c->f[i].name;
            f->at = c->f[i].bit / 8;
            for (int k = 0; k < sd->nfields; k++) if (!strcmp(sd->fields[k]->name, f->name)) f->type = sd->fields[k]->type;
            PUSH(od->fields, od->nfields, f);
        }
    } else if (!od || !od->laid) return;
    if (sd->migrate) REFUSE(p, sd->migrate->loc, "migrate %s: something may point to a %s, so those that exist stay as they are and cannot be visited", sd->name, sd->name);
    if (sd->size != od->size || sd->align != od->align || sd->used != od->used) p->own_layout = 1;
    sd->size = od->size;
    sd->align = od->align;
    sd->used = od->used;
    for (int k = 0; k < sd->nfields; k++) {
        Field *f = sd->fields[k], *of = old_field(p, od, sd, k);
        int64_t at = f->at;
        if (!of) { f->at = -1; continue; }
        if (of->type != f->type && !same_bytes(of->type, f->type))
        {
            Type *a = base(of->type), *b = base(f->type);
            if (a->kind == TY_ENUM && b->kind == TY_ENUM && !strcmp(a->ed->name, b->ed->name) && same_shape(of->type, f->type)) enum_moved(p, a->ed, b->ed);
            else REFUSE(p, f->loc, CB_SAY_FIELD_TYPE,
                   sd->name, f->name, type_str(of->type), type_str(f->type), sd->name);
        }
        f->at = of->at;
        if (f->at != at) p->own_layout = 1;
    }
    for (int k = 0; k < sd->nfields; k++) {
        Field *f = sd->fields[k];
        if (f->at >= 0) continue;
        int64_t a, n = cb_type_layout(f->type, &a), at = up(sd->used, a);
        p->own_layout = 1;
        if (a > sd->align || at + n > sd->size) {
            REFUSE(p, f->loc, CB_SAY_FIELD_ROOM,
                   sd->name, f->name, sd->name, (long long)(sd->size - sd->used), (long long)n);
            at = 0;
        } else if (sd->uncleared || od->uncleared)
            REFUSE(p, f->loc, "%s.%s cannot be added while the program runs: memory that did not come from `new` is used as %s structs (%s:%d), and there the new field could start as anything",
                   sd->name, f->name, sd->name, sd->uncleared_at.file ? sd->uncleared_at.file : "in the running program", sd->uncleared_at.line);
        else if (f->has_default || cb_has_default(f->type))
            REFUSE(p, f->loc, "%s.%s starts as zero in the %s structs that exist: it cannot have a default when it is added while the program runs", sd->name, f->name, sd->name);
        if (!sd->added) sd->added = f;
        f->at = at;
        if (at + n > sd->used) sd->used = at + n;
    }
    sd->uncleared |= od->uncleared;
    if (!sd->added || !p->old) return;
    const Field *gone = NULL;
    int n = 0;
    for (int i = 0; i < od->nfields; i++) {
        int k = 0;
        while (k < sd->nfields && old_field(p, od, sd, k) != od->fields[i]) k++;
        if (k == sd->nfields && od->fields[i]->type && od->fields[i]->type->kind == sd->added->type->kind && same_bytes(od->fields[i]->type, sd->added->type)) { gone = od->fields[i]; n++; }
    }
    if (n == 1) p->notes = xfmt("%s" CB_SAY_RENAMED, p->notes ? p->notes : "", sd->name, gone->name, sd->name, sd->added->name, xfmt(" (then say `rename %s.%s to %s;` in migrate.cbang)", sd->name, gone->name, sd->added->name));
}

static void lay_globals(Program *p) {
    StructDecl *st = p->state, *os = p->running && p->running->pointers ? p->running->state : NULL;
    int64_t align, end = natural(st, &align);
    st->laid = 1;
    st->align = 16;
    if (os) {
        if (p->running->state_used != end) p->own_layout = 1;
        end = p->running->state_used;
        for (int k = 0; k < st->nfields; k++) {
            Field *f = st->fields[k], *of = old_field(p, os, st, k);
            int64_t a, n = cb_type_layout(f->type, &a), at = f->at;
            int64_t on = of ? cb_type_layout(of->type, &a) : 0;
            cb_type_layout(f->type, &a);
            if (of && on == n && of->at % a == 0 && same_bytes(of->type, f->type)) f->at = of->at;
            else {
                if (of && of->pinned)
                    REFUSE(p, f->loc, CB_SAY_GLOBAL_TYPE,
                           f->name, type_str(of->type), type_str(f->type));
                f->at = up(end, a);
                end = f->at + n;
            }
            if (f->at != at) p->own_layout = 1;
        }
    }
    st->used = p->state_used = end;
    st->size = up(end ? end : 1, 16);
    if (st->size > CB_MAX_TYPE_BYTES) REFUSE(p, st->nfields ? st->fields[0]->loc : st->loc, "the globals this program had since it started take more than %lld MB: start it again", (long long)(CB_MAX_TYPE_BYTES >> 20));
}

/* what goes for a struct goes for those that lie in it */
static int inside(StructDecl *sd, StructDecl *in, int row) {
    int more = !in->pointed || (sd->made && !in->made) || ((row || sd->row) && !in->row) || (sd->uncleared && !in->uncleared);
    in->pointed = 1;
    in->made |= sd->made;
    in->row |= row || sd->row;
    if (sd->uncleared && !in->uncleared) { in->uncleared = 1; in->uncleared_at = sd->uncleared_at; }
    for (int i = 0; i < sd->nfrom; i++) {
        int k = 0;
        while (k < in->nfrom && strcmp(in->from[k], sd->from[i])) k++;
        if (k < in->nfrom) continue;
        if (!in->nfrom) in->from_at = sd->from_at;
        PUSH(in->from, in->nfrom, sd->from[i]);
        more = 1;
    }
    return more;
}

void cb_layout(Program *p) {
    Program *was = p->running && p->running->pointers ? p->running : NULL;
    if (!p->has_c)              /* only C files say which functions clear what they return */
        for (int i = 0; i < p->nstructs; i++)
            for (int k = 0; k < p->structs[i]->nfrom; k++)
                if (strcmp(p->structs[i]->from[k], "calloc") && !p->structs[i]->uncleared) { p->structs[i]->uncleared = 1; p->structs[i]->uncleared_at = p->structs[i]->from_at; }
    if (p->has_c) name_keys(p);
    if (was) find_moved(p, was);
    find_c(p, was);
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *sd = p->structs[i], *od = was ? cb_find_struct(was, cb_was_name(sd)) : NULL;
        if ((sd->viewed && p->view_pointers) || (od && od->laid)) sd->pointed = 1;
    }
    for (int k = 0; k < p->state->nfields; k++) {
        Field *f = p->state->fields[k], *of = was ? old_field(p, was->state, p->state, k) : NULL;
        if ((f->viewed && p->view_pointers) || (of && of->pinned)) f->pinned = 1;
        Type *b = base(f->type);
        if (f->pinned && b->kind == TY_STRUCT) b->sd->pointed = 1;
    }
    for (int more = 1; more; ) {        /* what lies in a struct that stays, stays */
        more = 0;
        for (int i = 0; i < p->nstructs; i++)
            for (int k = 0; p->structs[i]->pointed && k < p->structs[i]->nfields; k++) {
                Type *b = base(p->structs[i]->fields[k]->type);
                if (b->kind == TY_STRUCT && !is_c(b->sd)) more |= inside(p->structs[i], b->sd, b != p->structs[i]->fields[k]->type);
                if (b->kind == TY_ENUM) b->ed->pointed = 1;
            }
    }
    for (int i = 0; was && i < p->nenums; i++)
        for (int k = 0; p->enums[i]->pointed && k < was->nenums; k++)
            if (!strcmp(was->enums[k]->name, p->enums[i]->name)) enum_moved(p, was->enums[k], p->enums[i]);
    for (int i = 0; i < p->nstructs; i++) lay(p, p->structs[i]);
    lay_globals(p);
}
