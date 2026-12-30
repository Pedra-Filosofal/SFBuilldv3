/* Canonical history. The sorted dictionary is finalized before any ID is
   assigned. Records use output paths as stable keys, never task numbers.
   The inventory retains undemanded and orphan products, including their type. */
typedef struct {
    SF_Digest part[SF_COORD_SEARCH]; /* indexed by coordinate minus one */
    SF_Digest *values;
    size_t n;
    SF_Origin origin;
    const char *worker;
} sfz_Detail;
typedef struct {
    const char *path;
    SF_Publication kind;
    SF_Evidence evidence;
    SF_Digest scope; /* zero until a scoped execution or import binds this product */
    const char *const *deps;
    size_t count;
    sfz_Detail *detail;
    bool provisional; /* No independent E1. Never use as accepted evidence. */
} sfz_Record;
typedef struct {
    SF_Paths names;
    sfz_Map index;
    sfz_Record *rows;
    size_t count;
    sfz_Arena details;
} sfz_History;
/* Transport is optional. If both sides identify a scope, they must agree. */
static bool sfz_scope_matches(const sfz_Record *old, SF_Digest scope) {
    const SF_Digest unbound = {0};
    return !old || sfz_equal(old->scope, unbound) || sfz_equal(scope, unbound) ||
           sfz_equal(scope, old->scope);
}
static const sfz_Record *sfz_previous(const sfz_History *h, const char *path) {
    size_t i = sfz_lookup(&h->index, path);
    return i == SIZE_MAX ? NULL : h->rows + i;
}
static void sfz_history_free(sfz_History *h) {
    for (size_t i = 0; i < h->count; i++)
        free((void *)h->rows[i].deps);
    free(h->rows);
    free(h->index.v);
    sf_paths_free(&h->names);
    sfz_release_arena(&h->details);
}
/* SF3H reserves up to one million bytes for auxiliary diagnostics. The
   optional details do not participate in sf_decide. */
static bool sfz_read_details(sfz_Wire *w, sfz_History *h) {
    char magic[4];
    if (!sfz_take(w, magic, 4) || memcmp(magic, "SFD1", 4))
        return false;
    size_t next = 0;
    while (w->at < w->n) {
        uint32_t id, origin, count;
        if (!sfz_get32(w, &id) || id < next || id >= h->count || !sfz_get32(w, &origin) ||
            origin > SF_ORIGIN_SHARED)
            return false;
        sfz_Detail *p = sfz_alloc(&h->details, sizeof *p, _Alignof(sfz_Detail));
        *p = (sfz_Detail){.origin = (SF_Origin)origin};
        h->rows[id].detail = p;
        next = (size_t)id + 1;
        if (origin == SF_ORIGIN_SSH) {
            char *host = sfz_getpath(w);
            if (!sfz_host(host)) {
                free(host);
                return false;
            }
            p->worker = sfz_arena_string(&h->details, host, "");
            free(host);
        }
        if (!sfz_take(w, p->part, sizeof p->part) || !sfz_get32(w, &count) ||
            count > (w->n - w->at) / sizeof(SF_Digest))
            return false;
        p->n = count;
        size_t bytes = count * sizeof(SF_Digest);
        p->values = sfz_alloc(&h->details, bytes, _Alignof(SF_Digest));
        if (!sfz_take(w, p->values, bytes))
            return false;
    }
    return true;
}
static void sfz_write_details(sfz_Writer *w, const sfz_Record *rows, size_t n) {
    if (!w->ok || w->total + 36 > SFZ_CHECKPOINT_LIMIT) {
        w->ok = false;
        return;
    }
    size_t space = SFZ_CHECKPOINT_LIMIT - w->total - 36;
    if (space > SFZ_MAX)
        space = SFZ_MAX;
    /* Reserve fixed fields first. Lose fine detail before dropping entire
       records. A full diagnostics budget must never cause a build failure. */
    size_t bytes = 4, end = 0;
    for (size_t i = 0; i < n; i++) {
        const sfz_Detail *d = rows[i].detail;
        if (!d)
            continue;
        size_t host = d->worker ? strlen(d->worker) : 0;
        if (host > 65536)
            continue;
        size_t size = 12 + sizeof d->part + (host ? 4 + host : 0);
        if (bytes + size > space)
            break;
        bytes += size;
        end = i + 1;
    }
    if (!end) {
        sfz_write32(w, 0);
        return;
    }
    size_t left = (space - bytes) / sizeof(SF_Digest), samples = 0;
    for (size_t i = 0; i < end; i++) {
        const sfz_Detail *d = rows[i].detail;
        if (d && (!d->worker || strlen(d->worker) <= 65536) && d->n <= left - samples)
            samples += d->n;
    }
    sfz_write32(w, bytes + samples * sizeof(SF_Digest));
    sfz_write(w, "SFD1", 4);
    for (size_t i = 0; i < end; i++) {
        const sfz_Detail *d = rows[i].detail;
        if (!d || (d->worker && strlen(d->worker) > 65536))
            continue;
        sfz_write32(w, i);
        sfz_write32(w, d->origin);
        if (d->worker)
            sfz_writepath(w, d->worker);
        sfz_write(w, d->part, sizeof d->part);
        size_t count = d->n <= left ? d->n : 0;
        left -= count;
        sfz_write32(w, count);
        if (count)
            sfz_write(w, d->values, count * sizeof(SF_Digest));
    }
}
static bool sfz_load_records(const char *path, sfz_History *h, SF_Digest *binding) {
    sf_priv_Stat st;
    SF_Result k = sfz_product(path, &st);
    if (k == SF_PENDING)
        return !binding;
    FILE *f = k == SF_REUSED ? sf_priv_read_stream(path, &st) : NULL;
    if (!f)
        return false;
    if (st.st_size < 52 || (uint64_t)st.st_size > SFZ_CHECKPOINT_LIMIT) {
        fclose(f);
        return false;
    }
    sfz_Wire w;
    char magic[8];
    uint32_t n = 0;
    bool ok =
        sfz_wire_begin(&w, f, (size_t)st.st_size) && sfz_take(&w, magic, 8) &&
        (binding ? (!memcmp(magic, "SF3C\001\0\0\0", 8) && sfz_take(&w, binding->bytes, 32))
                 : (!memcmp(magic, "SF3H\001\0\0\0", 8) || !memcmp(magic, "SF3H\002\0\0\0", 8) ||
                    !memcmp(magic, "SF3H\003\0\0\0", 8))) &&
        sfz_get32(&w, &n) && n <= SFZ_MAX && n <= (w.n - w.at) / 5;
    for (size_t i = 0; ok && i < n; i++) {
        char *s = sfz_getpath(&w);
        if (!s || !sfz_depname(s) || (i && strcmp(s, h->names.v[i - 1]) <= 0)) {
            free(s);
            ok = false;
            break;
        }
        SFZ_PUSH(&h->names, s);
    }
    bool scoped = binding || (ok && magic[4] >= 2);
    bool tagged = !binding && ok && magic[4] == 3;
    size_t minimum = tagged ? 112 : scoped ? 108 : 76;
    ok = ok && sfz_get32(&w, &n) && n <= SFZ_MAX && n <= (w.n - w.at) / minimum && (!binding || n);
    if (ok) {
        h->rows = sf_priv_zero(n, sizeof *h->rows);
        sfz_map_hint(&h->index, n);
    }
    for (size_t i = 0; ok && i < n; i++) {
        sfz_Record *r = h->rows + i;
        uint32_t id, kind, nrefs, provisional = 0;
        ok = sfz_get32(&w, &id) && id < h->names.n && sfz_get32(&w, &kind) && kind <= SF_TREE &&
             (!tagged || (sfz_get32(&w, &provisional) && provisional <= 1)) &&
             sfz_take(&w, r->evidence.action.bytes, 32) &&
             sfz_take(&w, r->evidence.product.bytes, 32) &&
             (!scoped || sfz_take(&w, r->scope.bytes, 32)) && sfz_get32(&w, &nrefs) &&
             nrefs <= SFZ_MAX && nrefs <= (w.n - w.at) / 4;
        if (!ok)
            break;
        r->path = h->names.v[id];
        if (!sfz_path(r->path) || (i && strcmp(h->rows[i - 1].path, r->path) >= 0) ||
            !sfz_insert(&h->index, r->path, i)) {
            ok = false;
            break;
        }
        r->kind = (SF_Publication)kind;
        r->provisional = provisional != 0;
        r->evidence.complete = r->evidence.present = true;
        const char **refs = sf_priv_zero(nrefs, sizeof *refs);
        r->deps = refs;
        r->count = nrefs;
        h->count++;
        for (size_t j = 0; ok && j < nrefs; j++) {
            ok = sfz_get32(&w, &id) && id < h->names.n;
            if (ok)
                refs[j] = h->names.v[id];
        }
    }
    uint32_t aux;
    ok = ok && sfz_get32(&w, &aux) && aux <= SFZ_MAX && aux == w.n - w.at &&
         (!aux || (!binding && sfz_read_details(&w, h))) && w.at == w.n;
    return sfz_wire_done(&w, ok);
}
static bool sfz_load(const char *path, sfz_History *h) {
    return sfz_load_records(path, h, NULL);
}
static int sfz_record_cmp(const void *a, const void *b) {
    return strcmp(((const sfz_Record *)a)->path, ((const sfz_Record *)b)->path);
}
static bool sfz_save_records(const char *path, const sfz_History *old, const sfz_Record *changes,
                             size_t n, const SF_Digest *binding) {
    size_t total = 0;
    sfz_Record *all = sf_priv_zero(old->count + n, sizeof *all);
    sfz_Map paths = {0};
    for (size_t i = 0; i < n; i++)
        if (changes[i].path) {
            all[total++] = changes[i];
            sfz_insert(&paths, changes[i].path, 0);
        }
    for (size_t i = 0; i < old->count; i++)
        if (sfz_insert(&paths, old->rows[i].path, 0))
            all[total++] = old->rows[i];
    qsort(all, total, sizeof *all, sfz_record_cmp);
    /* Trust belongs to the mandatory record, never the optional SFD1 section.
       Older readers must reject a mixed checkpoint instead of trusting it. */
    bool tagged = false;
    for (size_t i = 0; i < total; i++) {
        tagged |= all[i].provisional;
        for (size_t j = 0; j < all[i].count; j++)
            sfz_insert(&paths, all[i].deps[j], 0);
    }
    if (paths.n > SFZ_MAX || (binding && tagged)) {
        free(paths.v);
        free(all);
        return false;
    }
    const char **keys = sf_priv_zero(paths.n, sizeof *keys);
    size_t at = 0;
    for (size_t i = 0; i < paths.cap; i++)
        if (paths.v[i].key)
            keys[at++] = paths.v[i].key;
    qsort(keys, at, sizeof *keys, sfz_cmp);
    char *tmp = NULL;
    FILE *f = sfz_stage(path, &tmp);
    bool ok = false;
    if (f) {
        sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
        sfz_write(&w, binding ? "SF3C\001\0\0\0" : tagged ? "SF3H\003\0\0\0" : "SF3H\002\0\0\0", 8);
        if (binding)
            sfz_write(&w, binding->bytes, 32);
        sfz_write32(&w, at);
        for (size_t i = 0; i < at; i++) {
            paths.v[sfz_slot(&paths, keys[i])].value = i;
            sfz_writepath(&w, keys[i]);
        }
        sfz_write32(&w, total);
        for (size_t i = 0; i < total; i++) {
            const sfz_Record *r = all + i;
            sfz_write32(&w, sfz_lookup(&paths, r->path));
            sfz_write32(&w, r->kind);
            if (tagged)
                sfz_write32(&w, r->provisional);
            sfz_write(&w, r->evidence.action.bytes, 32);
            sfz_write(&w, r->evidence.product.bytes, 32);
            sfz_write(&w, r->scope.bytes, 32);
            sfz_write32(&w, r->count);
            for (size_t j = 0; j < r->count; j++)
                sfz_write32(&w, sfz_lookup(&paths, r->deps[j]));
        }
        if (binding)
            sfz_write32(&w, 0);
        else
            sfz_write_details(&w, all, total);
        ok = sfz_publish(f, tmp, path, sfz_writer_done(&w));
    }
    free(all);
    free(keys);
    free(paths.v);
    return ok;
}
