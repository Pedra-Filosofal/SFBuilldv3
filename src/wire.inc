typedef struct {
    size_t n, at;
    FILE *f;
    sf_priv_Hash hash;
    unsigned char block[4096];
    size_t pos, end;

} sfz_Wire;
static bool sfz_take(sfz_Wire *w, void *out, size_t n) {
    if (n > w->n - w->at)
        return false;
    unsigned char *p = out;
    while (n) {
        if (w->pos == w->end) {
            size_t remain = w->n - w->at, len = remain < sizeof w->block ? remain : sizeof w->block;
            if (fread(w->block, 1, len, w->f) != len)
                return false;
            sf_priv_hash_add(&w->hash, w->block, len);
            w->pos = 0;
            w->end = len;
        }
        size_t k = w->end - w->pos;
        if (k > n)
            k = n;
        if (p) {
            memcpy(p, w->block + w->pos, k);
            p += k;
        }
        w->pos += k;
        w->at += k;
        n -= k;
    }

    return true;
}
/* The caller checks the outer size before starting the stream. */
static bool sfz_wire_begin(sfz_Wire *w, FILE *f, size_t n) {
    *w = (sfz_Wire){.n = n - 32};
    w->f = f;
    w->hash = sf_priv_hash_init();
    return true;
}
static bool sfz_wire_done(sfz_Wire *w, bool ok) {
    if (ok) {
        sfz_Digest expected, actual;
        ok = sfz_take(w, NULL, w->n - w->at) && fread(expected, 1, 32, w->f) == 32 &&
             fgetc(w->f) == EOF && !ferror(w->f);
        if (ok) {
            sf_priv_hash_end(&w->hash, actual);
            ok = sfz_same(expected, actual);
        }
    }
    fclose(w->f);

    return ok;
}
#ifndef SFZ_CHECKPOINT_LIMIT
#define SFZ_CHECKPOINT_LIMIT (64u * 1024u * 1024u)
#endif
/* Batch serialized fields before hashing and writing. The wire bytes and
   checksum are unchanged; failed batches never reach publication. */
typedef struct {
    FILE *f;
    sf_priv_Hash h;
    bool ok;
    size_t used, total;
    unsigned char block[4096];
} sfz_Writer;
static void sfz_flush(sfz_Writer *w) {
    if (!w->ok || !w->used)
        return;
    w->ok = fwrite(w->block, 1, w->used, w->f) == w->used;
    if (w->ok)
        sf_priv_hash_add(&w->h, w->block, w->used);
    w->used = 0;
}
static void sfz_write(sfz_Writer *w, const void *p, size_t n) {
    if (!w->ok)
        return;
    if (n > SFZ_CHECKPOINT_LIMIT - 32u - w->total) {
        w->ok = false;
        return;
    }
    w->total += n;
    const unsigned char *src = p;
    while (n && w->ok) {
        if (!w->used && n >= sizeof w->block) {
            size_t k = n - n % sizeof w->block;
            w->ok = fwrite(src, 1, k, w->f) == k;
            if (w->ok)
                sf_priv_hash_add(&w->h, src, k);
            src += k;
            n -= k;
        } else {
            size_t k = sizeof w->block - w->used;
            if (k > n)
                k = n;
            memcpy(w->block + w->used, src, k);
            w->used += k;
            src += k;
            n -= k;
            if (w->used == sizeof w->block)
                sfz_flush(w);
        }
    }
}
static bool sfz_writer_done(sfz_Writer *w) {
    sfz_flush(w);
    if (!w->ok)
        return false;
    sfz_Digest d;
    sf_priv_hash_end(&w->h, d);
    return fwrite(d, 1, 32, w->f) == 32;
}

/* === 2.8c — Domain persistence field encoding (boundary) === */
/* History and artifact field limits belong to the existing wire format,
   not to the underlying stream or hashing primitives. */
static bool sfz_get32(sfz_Wire *w, uint32_t *v) {
    unsigned char bytes[4];
    if (!sfz_take(w, bytes, sizeof bytes))
        return false;
    *v = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
         (uint32_t)bytes[3] << 24;
    return true;
}
static char *sfz_getpath(sfz_Wire *w) {
    uint32_t n;
    if (!sfz_get32(w, &n) || !n || n > 65536 || n > w->n - w->at)
        return NULL;
    char *p = sf_priv_mem(NULL, (size_t)n + 1);
    if (!sfz_take(w, p, n) || memchr(p, 0, n)) {
        free(p);
        return NULL;
    }
    p[n] = 0;
    return p;
}
static void sfz_write32(sfz_Writer *w, size_t v) {
    if (v > 1000000) {
        w->ok = false;
        return;
    }
    unsigned char bytes[4];
    for (unsigned j = 0; j < sizeof bytes; j++)
        bytes[j] = (unsigned char)(v >> (8 * j));
    sfz_write(w, bytes, sizeof bytes);
}
static void sfz_writepath(sfz_Writer *w, const char *p) {
    size_t n = strlen(p);
    if (!n || n > 65536) {
        w->ok = false;
        return;
    }
    sfz_write32(w, n);
    sfz_write(w, p, n);
}
