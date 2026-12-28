/* No extraction until both the record checksum and the path-bound product
   digest agree. Directory permissions must allow staging and rollback. */
static bool sfz_inventory_valid(const sfz_Inventory *a, const char *root,
                                const sfz_Artifact *item) {
    if (!a->n || !a->v[0].dir || strcmp(a->v[0].path, root))
        return false;
    sfz_Tree t = {.logical = sf_priv_hash_init(), .content = sf_priv_hash_init(), .bytes = true};
    size_t n = strlen(root);
    for (size_t j = 0; j < a->n; j++) {
        const sfz_Member *m = a->v + j;
        if (m->dir > 1 || m->mode > 0777 || !sfz_path(m->path) ||
            (j && (strncmp(m->path, root, n) || m->path[n] != '/')))
            return false;
#ifdef _WIN32
        if (m->mode)
            return false;
#else
        if (m->dir && (m->mode & 0700) != 0700)
            return false;
#endif
        size_t depth = 0;
        for (const char *s = m->path + n; *s; s++) {
            if (*s == '/' && ++depth > 128)
                return false;
#ifdef _WIN32
            if ((*s == '.' || *s == ' ') && (!s[1] || s[1] == '/'))
                return false;
#endif
        }
        sfz_tree_node(&t, m->path, m->dir != 0, m->mode, m->content);
    }
    return sfz_equal(sfz_end(&t.logical), item->product) &&
           sfz_equal(sfz_end(&t.content), item->content);
}
static bool sfz_read_inventory(const SF_Context *ctx, size_t i, const char *path, const char *root,
                               const sfz_Artifact *item, sfz_Inventory *a) {
    sfz_Wire w;
    uint32_t count;
    bool ok = sfz_cache_record(ctx, i, path, "SF3T\001\0\0\0", item->product, &w, &count);
    if (ok) {
        ok = count <= (w.n - w.at) / 13;
        for (size_t j = 0; ok && j < count; j++) {
            sfz_Member m = {.path = sfz_getpath(&w)};
            ok = m.path && sfz_get32(&w, &m.dir) && m.dir <= 1 && sfz_get32(&w, &m.mode) &&
                 (m.dir || sfz_take(&w, m.content.bytes, 32));
            SFZ_PUSH(a, m);
        }
        ok = sfz_cache_end(ctx, i, path, &w, ok) && sfz_inventory_valid(a, root, item);
    }
    return ok;
}
static bool sfz_store_tree(const SF_Context *ctx, size_t i, const char *root,
                           const sfz_Artifact *item, const sfz_Inventory *a) {
    if (!a || a->overflow || !sfz_inventory_valid(a, root, item))
        return false;
    /* A valid index can still reference a missing or damaged leaf. */
    for (size_t j = 0; j < a->n; j++) {
        const sfz_Member *m = &a->v[j];
        if (!m->dir && !sfz_store_blob(ctx, m->path, m->content))
            return false;
    }
    char *path = sfz_store_path(ctx, "sf3-v1/trees", item->product);
    sfz_Inventory previous = {0};
    bool present = sfz_read_inventory(ctx, i, path, root, item, &previous);
    sfz_inventory_free(&previous);
    if (present) {
        free(path);
        return true;
    }
    sf_priv_Stat st;
    bool ok = sfz_cache_parent(ctx, path) && sfz_product(path, &st) != SF_ERROR;
    char *tmp;
    FILE *f = ok ? sfz_stage(path, &tmp) : NULL;
    if (f) {
        sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
        sfz_write(&w, "SF3T\001\0\0\0", 8);
        sfz_write(&w, item->product.bytes, 32);
        sfz_write32(&w, a->n);
        for (size_t j = 0; w.ok && j < a->n; j++) {
            sfz_Member *m = a->v + j;
            sfz_writepath(&w, m->path);
            sfz_write32(&w, m->dir);
            sfz_write32(&w, m->mode);
            if (!m->dir)
                sfz_write(&w, m->content.bytes, 32);
        }
        ok = sfz_cache_publish(ctx, f, tmp, path, sfz_writer_done(&w));
    } else
        ok = false;
    free(path);
    return ok;
}
static bool sfz_extract_member(const SF_Context *ctx, const sfz_Member *m, const char *path) {
    sf_priv_Stat st;
    if (sfz_parent(path, false) != SF_REUSED || sf_priv_probe(path, &st, false) != SF_PENDING)
        return false;
    if (!m->dir) {
        sfz_Artifact file = {.content = m->content, .mode = m->mode};
        return sfz_fetch_blob(ctx, &file, path);
    }
    if (sf_priv_mkdir(path))
        return false;
#ifndef _WIN32
    if (chmod(path, (mode_t)m->mode))
        return false;
#endif
    return true;
}
static bool sfz_fetch_tree(const SF_Context *ctx, size_t i, const char *root,
                           const sfz_Artifact *item, const char *stage) {
    char *path = sfz_store_path(ctx, "sf3-v1/trees", item->product);
    sfz_Inventory a = {0};
    bool ok = sfz_read_inventory(ctx, i, path, root, item, &a);
    size_t n = strlen(root);
    for (size_t j = 0; ok && j < a.n; j++) {
        char *dest = sfz_cat(stage, a.v[j].path + n, false);
        ok = sfz_extract_member(ctx, a.v + j, dest);
        free(dest);
    }
    sfz_inventory_free(&a);
    free(path);
    return ok;
}
