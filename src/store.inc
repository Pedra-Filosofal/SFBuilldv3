/* Shared filesystem protocol. Records have a versioned type, the key
   requested by the reader, bounded fields and a checksum. A CAS object
   contains only raw bytes. Mode belongs to the action, never to the blob. */
typedef struct {
    SF_Digest content, product;
    uint32_t mode;
} sfz_Artifact;
typedef struct {
    SF_Digest probe, action;
    bool executed, hit, ready;
} sfz_Receipt;
static bool sfz_absolute(const char *p) {
    if (!sfz_nonempty(p))
        return false;
#ifdef _WIN32
    if (p[0] == '/' && p[1] == '/')
        return sfz_path(p + 2) && strchr(p + 2, '/') != NULL;
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
           p[2] == '/' && sfz_path(p + 3);
#else
    return p[0] == '/' && sfz_path(p + 1);
#endif
}
static bool sfz_shared_config(const SF_Context *ctx) {
    const SF_SharedCache *s = &ctx->request->shared;
#ifdef _WIN32
    if (s->group_access)
        return false;
#endif
    if (!s->directory)
        return !s->scope && !s->read_only && !s->group_access;
    return sfz_nonempty(s->scope) && sfz_absolute(s->directory) && ctx->workspace &&
           !sfz_overlap(ctx->workspace, s->directory);
}
static char *sfz_store_path(const SF_Context *ctx, const char *kind, SF_Digest key) {
    char hex[65];
    sfz_hex(hex, key);
    char *base = sf_path_join(ctx->request->shared.directory, kind);
    char *p = sf_path_join(base, hex);
    free(base);
    return p;
}
static bool sfz_cache_parent(const SF_Context *ctx, const char *path) {
    const SF_SharedCache *s = &ctx->request->shared;
    char *parent = sf_path_parent(path);
    SF_Result r = sfz_dirs_mode(parent, true, s->group_access ? s->directory : NULL);
    free(parent);
    return r != SF_ERROR;
}
static bool sfz_cache_publish(const SF_Context *ctx, FILE *f, char *tmp, const char *path,
                              bool ok) {
#ifndef _WIN32
    if (ok && ctx->request->shared.group_access)
        ok = !fflush(f) && !fchmod(fileno(f), 0660);
#else
    (void)ctx;
#endif
    return sfz_publish(f, tmp, path, ok);
}
/* Each blob is checked while copying to a local staging path. */
static bool sfz_transfer(const SF_Context *ctx, const char *from, const char *to, SF_Digest content,
                         bool materialize, uint32_t mode) {
    sf_priv_Stat st;
    if (sfz_product(from, &st) != SF_REUSED ||
        (materialize ? sfz_parent(to, true) == SF_ERROR : !sfz_cache_parent(ctx, to)))
        return false;
    char *tmp;
    FILE *f = sfz_stage(to, &tmp);
    if (!f)
        return false;
    SF_Digest actual;
    bool ok = sfz_bytes(from, &st, f, actual.bytes) && sfz_equal(content, actual);
#ifndef _WIN32
    if (ok && materialize)
        ok = !fchmod(fileno(f), (mode_t)mode);
#else
    (void)mode;
#endif
    return materialize ? sfz_publish(f, tmp, to, ok) : sfz_cache_publish(ctx, f, tmp, to, ok);
}
static bool sfz_store_blob(const SF_Context *ctx, const char *path, SF_Digest content) {
    char *blob = sfz_store_path(ctx, "sf3-v1/cas", content);
    sf_priv_Stat st;
    SF_Digest actual;
    SF_Result state = sfz_product(blob, &st);
    bool ok = state == SF_REUSED && sfz_bytes(blob, &st, NULL, actual.bytes) &&
              sfz_equal(actual, content);
    if (!ok && state != SF_ERROR)
        ok = sfz_transfer(ctx, path, blob, content, false, 0);
    free(blob);
    return ok;
}
static bool sfz_fetch_blob(const SF_Context *ctx, const sfz_Artifact *a, const char *path) {
    char *blob = sfz_store_path(ctx, "sf3-v1/cas", a->content);
    bool ok = sfz_transfer(ctx, blob, path, a->content, true, a->mode);
    free(blob);
    return ok;
}
static bool sfz_cache_record(const SF_Context *ctx, size_t i, const char *path, const char *magic,
                             SF_Digest key, sfz_Wire *w, uint32_t *count) {
    sf_priv_Stat st;
    SF_Result state = sfz_product(path, &st);
    if (state == SF_PENDING)
        return false;
    /* A concurrent rename may have changed the size since the path probe. */
    FILE *f = state == SF_REUSED ? sf_priv_read_stream(path, &st) : NULL;
    if (f) {
        if (st.st_size >= 76 && (uint64_t)st.st_size <= SFZ_CHECKPOINT_LIMIT) {
            char hdr[8];
            SF_Digest saved;
            if (sfz_wire_begin(w, f, (size_t)st.st_size) && sfz_take(w, hdr, 8) &&
                !memcmp(magic, hdr, 8) && sfz_take(w, saved.bytes, 32) && sfz_equal(saved, key) &&
                sfz_get32(w, count) && *count && *count <= SFZ_MAX)
                return true;
        }
        fclose(f);
    }
    sfz_emit(ctx->request, SF_EV_WARNING, i, path, "unreadable shared cache record", 0);
    return false;
}
static bool sfz_cache_end(const SF_Context *ctx, size_t i, const char *path, sfz_Wire *w, bool ok) {
    if (sfz_wire_done(w, ok && w->at == w->n))
        return true;
    sfz_emit(ctx->request, SF_EV_WARNING, i, path, "invalid shared cache record", 0);
    return false;
}
/* A probe can contain several candidates, newest first.
   Validate the entire record, retaining only that list for local observation. */
static bool sfz_hint_load(const SF_Context *ctx, size_t i, SF_Digest probe, SF_Paths *deps) {
    char *path = sfz_store_path(ctx, "sf3-v1/deps", probe);
    sfz_Wire w;
    uint32_t variants;
    bool ok = sfz_cache_record(ctx, i, path, "SF3D\002\0\0\0", probe, &w, &variants);
    if (ok) {
        size_t left = SFZ_MAX;
        ok = variants <= 4; /* upper bound of the v2 wire format */
        for (size_t k = 0; ok && k < variants; k++) {
            uint32_t count;
            ok = sfz_get32(&w, &count) && count && count <= left && count <= (w.n - w.at) / 5;
            if (!ok)
                break;
            left -= count;
            for (size_t j = 0; ok && j < count; j++) {
                char *s = sfz_getpath(&w);
                ok = sfz_depname(s);
                if (ok && !k)
                    SFZ_PUSH(deps, s);
                else
                    free(s);
            }
        }
        ok = sfz_cache_end(ctx, i, path, &w, ok);
    }
    free(path);
    return ok;
}
static bool sfz_manifest_load(const SF_Context *ctx, size_t i, SF_Digest key, sfz_Artifact *items) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i];
    char *path = sfz_store_path(ctx, "sf3-v1/actions", key);
    sfz_Wire w;
    uint32_t n;
    bool ok = sfz_cache_record(ctx, i, path, "SF3A\001\0\0\0", key, &w, &n);
    if (ok) {
        ok = n == g->first[i + 1] - base && n == (w.n - w.at) / 72;
        for (size_t j = 0; ok && j < n; j++) {
            sfz_Artifact *a = items + j;
            uint32_t kind;
            ok = sfz_get32(&w, &kind) && kind == (uint32_t)g->out[base + j].kind &&
                 sfz_get32(&w, &a->mode) && a->mode <= 0777 && sfz_take(&w, a->content.bytes, 32) &&
                 sfz_take(&w, a->product.bytes, 32);
            if (ok && kind == SF_TREE) {
                ok = a->mode == 0;
                continue;
            }
            if (ok) {
                sf_priv_Hash h = sf_priv_hash_init();
                sfz_mode_value(&h, a->mode);
#ifndef _WIN32
                if (kind == SF_PROGRAM && !(a->mode & 0100))
                    ok = false;
#else
                ok = a->mode == 0;
#endif
                sfz_digest(&h, a->content);
                ok = ok && sfz_equal(sfz_end(&h), a->product);
            }
        }
        ok = sfz_cache_end(ctx, i, path, &w, ok);
    }
    free(path);
    return ok;
}
static bool sfz_record_write(const SF_Context *ctx, size_t i, SF_Digest key,
                             const sfz_Artifact *items, const sfz_Record *first) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i];
    size_t n = items ? g->first[i + 1] - base : first->count;
    char *path = sfz_store_path(ctx, items ? "sf3-v1/actions" : "sf3-v1/deps", key);
    sf_priv_Stat st;
    char *tmp;
    bool ok = sfz_cache_parent(ctx, path) && sfz_product(path, &st) != SF_ERROR;
    FILE *f = ok ? sfz_stage(path, &tmp) : NULL;
    if (f) {
        sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
        sfz_write(&w, items ? "SF3A\001\0\0\0" : "SF3D\002\0\0\0", 8);
        sfz_write(&w, key.bytes, 32);
        if (!items)
            sfz_write32(&w, 1); /* SF3D v2, one dependency list */
        sfz_write32(&w, n);
        for (size_t j = 0; w.ok && j < n; j++) {
            if (items) {
                sfz_write32(&w, g->out[base + j].kind);
                sfz_write32(&w, items[j].mode);
                sfz_write(&w, items[j].content.bytes, 32);
                sfz_write(&w, items[j].product.bytes, 32);
            } else
                sfz_writepath(&w, first->deps[j]);
        }
        ok = sfz_cache_publish(ctx, f, tmp, path, sfz_writer_done(&w));
    } else
        ok = false;
    free(path);
    return ok;
}
/* A second valid result for an existing action indicates a non-deterministic
   recipe or an incomplete scope. Keep a persistent marker so a third workspace
   cannot silently select one of the two results. */
static bool sfz_uncontested(const SF_Context *ctx, size_t i, SF_Digest key) {
    char *path = sfz_store_path(ctx, "sf3-v1/conflicts", key);
    sf_priv_Stat st;
    SF_Result k = sfz_product(path, &st);
    if (k != SF_PENDING)
        sfz_emit(ctx->request, SF_EV_WARNING, i, path,
                 k == SF_REUSED ? "conflicting shared action, use a corrected scope"
                                : "cannot check shared action status",
                 0);
    free(path);
    return k == SF_PENDING;
}
static void sfz_quarantine(const SF_Context *ctx, size_t i, SF_Digest key) {
    char *path = sfz_store_path(ctx, "sf3-v1/conflicts", key), *tmp;
    FILE *f = !sfz_cache_parent(ctx, path) ? NULL : sfz_stage(path, &tmp);
    bool blocked = f && sfz_cache_publish(ctx, f, tmp, path, true);
    if (!blocked) {
        /* If the marker directory is unavailable, retire this record. */
        char *action = sfz_store_path(ctx, "sf3-v1/actions", key);
        sf_priv_Stat st;
        if (sfz_product(action, &st) == SF_REUSED)
            sfz_remove(action);
        free(action);
    }
    sfz_emit(ctx->request, SF_EV_WARNING, i, path,
             blocked ? "different products for one shared action, key quarantined"
                     : "different products for one shared action, could not record conflict",
             0);
    free(path);
}
static int sfz_store_lock(const SF_Context *ctx, SF_Digest key) {
    char name[32];
    snprintf(name, sizeof name, "sf3-v1/locks/%02x", (unsigned)key.bytes[0]);
    char *lock = sf_path_join(ctx->request->shared.directory, name);
    sf_priv_Stat st;
    int fd = (sfz_cache_parent(ctx, lock) && sfz_product(lock, &st) != SF_ERROR)
                 ? sf_priv_lock(lock, true, ctx->request->shared.group_access)
                 : -1;
    free(lock);
    return fd;
}
/* A hint is an atomic replacement, independent of the action lock. */
static bool sfz_publish_hint(const SF_Context *ctx, size_t i, SF_Digest key,
                             const sfz_Record *row) {
    int fd = sfz_store_lock(ctx, key);
    if (fd < 0)
        return false;
    SF_Paths old = {0};
    bool same = sfz_hint_load(ctx, i, key, &old) && old.n == row->count;
    for (size_t j = 0; same && j < old.n; j++)
        same = !strcmp(old.v[j], row->deps[j]);
    sf_paths_free(&old);
    bool ok = same || sfz_record_write(ctx, i, key, NULL, row);
    sf_priv_close(fd);
    return ok;
}
/* Only the small compare/publish operation takes a writer lock. CAS copies,
   independent key stripes, and readers do not wait for it. */
typedef enum {
    SFZ_MANIFEST_WRITE,
    SFZ_MANIFEST_KEEP,
    SFZ_MANIFEST_BLOCKED,
    SFZ_MANIFEST_QUARANTINE
} sfz_ManifestAction;
static sfz_ManifestAction sfz_manifest_action(bool contested, bool old, bool same) {
    if (contested)
        return SFZ_MANIFEST_BLOCKED;
    if (!old)
        return SFZ_MANIFEST_WRITE;
    return same ? SFZ_MANIFEST_KEEP : SFZ_MANIFEST_QUARANTINE;
}
static bool sfz_publish_manifest(const SF_Context *ctx, size_t i, SF_Digest key,
                                 const sfz_Artifact *items) {
    int fd = sfz_store_lock(ctx, key);
    if (fd < 0)
        return false;
    size_t n = ctx->graph->first[i + 1] - ctx->graph->first[i];
    bool contested = !sfz_uncontested(ctx, i, key), have = false, same = false;
    sfz_Artifact *old = NULL;
    if (!contested) {
        old = sf_priv_zero(n, sizeof *old);
        have = sfz_manifest_load(ctx, i, key, old);
        same = have;
        for (size_t j = 0; same && j < n; j++)
            if (!sfz_equal(old[j].product, items[j].product) ||
                !sfz_equal(old[j].content, items[j].content) || old[j].mode != items[j].mode)
                same = false;
    }
    bool ok = false;
    switch (sfz_manifest_action(contested, have, same)) {
    case SFZ_MANIFEST_WRITE:
        ok = sfz_record_write(ctx, i, key, items, NULL);
        break;
    case SFZ_MANIFEST_KEEP:
        ok = true;
        break;
    case SFZ_MANIFEST_QUARANTINE:
        sfz_quarantine(ctx, i, key);
        break;
    case SFZ_MANIFEST_BLOCKED:
        break;
    }
    free(old);
    sf_priv_close(fd);
    return ok;
}
