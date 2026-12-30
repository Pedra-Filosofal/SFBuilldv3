#include <stdarg.h>
char *sf_arena_fmt(SF_Arena *arena, const char *format, ...) {
    if (!arena || !format)
        return NULL;
    va_list ap, copy;
    va_start(ap, format);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char *out = NULL;
    if (n >= 0) {
        size_t size = (size_t)n + 1;
        out = sfz_alloc(arena, size, 1);
        if (vsnprintf(out, size, format, ap) != n)
            out = NULL;
    }
    va_end(ap);
    return out;
}
#define SFZ_MAX 1000000u
static bool sfz_nonempty(const char *s) {
    return s && *s;
}
static bool sfz_overlap(const char *a, const char *b) {
    return sfz_under(a, b) || sfz_under(b, a);
}
static bool sfz_path(const char *p) {
    return sfz_relative(p) && sfz_depname(p) && strlen(p) <= 65536;
}
static void sfz_emit(const SF_Request *r, SF_EventKind k, size_t i, const char *p, const char *m,
                     int code) {
    if (r->observer.emit) {
        const SF_Event e = {.kind = k, .task = i, .path = p, .message = m, .code = code};
        r->observer.emit(r->observer.user, &e);
    }
}
const char *sf_diagnostic(SF_Diagnostic diagnostic) {
    static const char *const labels[] = {"none",      "operation",   "declaration", "ownership",
                                         "order",     "checkpoint",  "process",     "observation",
                                         "discovery", "publication", "cache",       "acceptance",
                                         "remote",    "certificate", "cancelled"};
    return (unsigned)diagnostic < sizeof labels / sizeof *labels ? labels[diagnostic] : "invalid";
}
static bool sfz_error(const SF_Request *r, SF_Diagnostic diagnostic, size_t i, const char *p,
                      const char *m) {
    if (r->observer.emit) {
        const SF_Event e = {.kind = SF_EV_ERROR,
                            .task = i,
                            .path = p,
                            .message = m,
                            .code = -1,
                            .diagnostic = diagnostic};
        r->observer.emit(r->observer.user, &e);
    }
    return false;
}
/* Variable-length diagnostics for graph paths and ambiguous selections. */
typedef struct {
    char *text;
    size_t len, cap;
} sfz_Message;
static void sfz_message_append(sfz_Message *m, const char *s) {
    size_t n = strlen(s);
    if (n >= SIZE_MAX - m->len)
        sf_priv_oom();
    m->text = sf_priv_reserve(m->text, &m->cap, m->len + n + 1, 1, 128);
    memcpy(m->text + m->len, s, n + 1);
    m->len += n;
}
/* The observer borrows the diagnostic only for the duration of the callback. */
static bool sfz_declaration(const SF_Request *r, size_t task, const char *path, const char *fmt,
                            ...) {
    if (!r->observer.emit)
        return false;
    char detail[384];
    va_list args;
    va_start(args, fmt);
    vsnprintf(detail, sizeof detail, fmt, args);
    va_end(args);
    return sfz_error(r, SF_DIAG_DECLARATION, task, path, detail);
}
static const char *sfz_value_text(const char *s) {
    return !s ? "NULL" : !*s ? "empty string" : s;
}
static SF_Digest sfz_end(sf_priv_Hash *h) {
    SF_Digest d;
    sf_priv_hash_end(h, d.bytes);
    return d;
}
static void sfz_digest(sf_priv_Hash *h, SF_Digest d) {
    sf_priv_hash_add(h, d.bytes, sizeof d.bytes);
}
/* Open-addressing table. Keys are borrowed. Index zero is a valid result. */
typedef struct {
    const char *key;
    size_t value;
} sfz_Entry;
typedef struct {
    sfz_Entry *v;
    size_t n, cap;
} sfz_Map;
static size_t sfz_hashkey(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (; *s; s++)
        h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return (size_t)h;
}
static size_t sfz_slot(const sfz_Map *m, const char *key) {
    size_t i = sfz_hashkey(key) & (m->cap - 1);
    while (m->v[i].key && strcmp(key, m->v[i].key))
        i = (i + 1) & (m->cap - 1);
    return i;
}
static size_t sfz_lookup(const sfz_Map *m, const char *key) {
    if (!m->cap)
        return SIZE_MAX;
    const sfz_Entry *e = m->v + sfz_slot(m, key);
    return e->key ? e->value : SIZE_MAX;
}
static size_t sfz_map_limit(size_t capacity) {
    return SFZ_DENSE_MAP ? capacity - capacity / 4 : capacity / 2;
}
/* Only for empty tables with an exact, bounded product count. */
static void sfz_map_hint(sfz_Map *m, size_t count) {
    if (!SFZ_RESERVE_MAP || !count)
        return;
    m->cap = 32;
    while (sfz_map_limit(m->cap) < count)
        m->cap *= 2;
    m->v = sf_priv_zero(m->cap, sizeof *m->v);
}
static bool sfz_insert(sfz_Map *m, const char *key, size_t index) {
    if (m->n >= sfz_map_limit(m->cap)) {
        sfz_Entry *old = m->v;
        size_t cap = m->cap;
        m->cap = cap ? cap * 2 : 32;
        m->v = sf_priv_zero(m->cap, sizeof *m->v);
        for (size_t i = 0; i < cap; i++)
            if (old[i].key)
                m->v[sfz_slot(m, old[i].key)] = old[i];
        free(old);
    }
    size_t i = sfz_slot(m, key);
    if (m->v[i].key)
        return false;
    m->v[i] = (sfz_Entry){key, index};
    m->n++;
    return true;
}
static bool sfz_ancestor(const sfz_Map *m, const char *key) {
    if (!strchr(key, '/'))
        return false;
    char local[SFZ_LOCAL_PREFIX ? 512 : 1];
    char *p;
    if (SFZ_LOCAL_PREFIX && strlen(key) < sizeof local)
        p = strcpy(local, key);
    else
        p = sfz_dup(key);
    bool found = false;
    for (char *q = p; *q; q++)
        if (*q == '/') {
            *q = 0;
            found = sfz_lookup(m, p) != SIZE_MAX;
            *q = '/';
            if (found)
                break;
        }
    if (p != local)
        free(p);
    return found;
}
/* A NULL end denotes a NUL-terminated string. */
static unsigned sfz_utf8_width(const unsigned char *p, const unsigned char *end) {
    unsigned c = *p, n = c >= 0xc2 && c <= 0xdf   ? 2
                         : c >= 0xe0 && c <= 0xef ? 3
                         : c >= 0xf0 && c <= 0xf4 ? 4
                                                  : 0;
    if (!n || (end && (size_t)(end - p) < n))
        return 0;
    for (unsigned i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80)
            return 0;
    if ((c == 0xe0 && p[1] < 0xa0) || (c == 0xed && p[1] >= 0xa0) || (c == 0xf0 && p[1] < 0x90) ||
        (c == 0xf4 && p[1] >= 0x90))
        return 0;
    return n;
}
