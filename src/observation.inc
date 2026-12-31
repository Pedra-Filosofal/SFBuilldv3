/* Tools, names and external bytes are memoized for one observation only.
   The scheduler reads E0. Its generated values live in a separate overlay. */
typedef struct {
    bool present, hashed;
    SF_Digest value, content, stamp;
} sfz_Value;
typedef struct {
    sfz_Map index;
    sfz_Value *v;
    size_t n, cap;
} sfz_Values;
typedef struct {
    sfz_Values files, tools;
    sfz_Value *products;
    SF_Digest names, context, stability, portable, scope, base_context;
    const char *epoch;
    bool inject;
    unsigned creation_mask;
} SF_ObsEpoch;
static void sfz_values_free(sfz_Values *s) {
    free(s->index.v);
    free(s->v);
}
static void sfz_epoch_free(SF_ObsEpoch *e) {
    sfz_values_free(&e->files);
    sfz_values_free(&e->tools);
    free(e->products);
}
static const sfz_Value *sfz_value_at(const sfz_Values *m, const char *s) {
    size_t i = sfz_lookup(&m->index, s);
    return i == SIZE_MAX ? NULL : m->v + i;
}
static void sfz_add_value(sfz_Values *m, const char *path, sfz_Value v) {
    if (sfz_insert(&m->index, path, m->n))
        SFZ_PUSH(m, v);
}
/* One immutable directory inventory per logical tree. All leaf bytes use
   the same CAS as file outputs, including files shared by several trees. */
typedef struct {
    char *path;
    SF_Digest content;
    uint32_t mode, dir;
} sfz_Member;
typedef struct {
    sfz_Member *v;
    size_t n, cap, bytes;
    bool overflow;
} sfz_Inventory;
static void sfz_inventory_free(sfz_Inventory *a) {
    for (size_t j = 0; j < a->n; j++)
        free(a->v[j].path);
    free(a->v);
}
/* Reuse the post-installation digests for shared publication. E1 still
   walks the published tree independently. Inventory limits affect export only. */
static void sfz_capture_member(sfz_Inventory *a, const char *path, size_t depth, bool dir,
                               uint32_t mode, SF_Digest d) {
    size_t cost = 12 + strlen(path) + (dir ? 0 : 32);
    if (a->overflow || a->n >= SFZ_MAX || depth > 128 || !sfz_path(path) ||
        cost > SFZ_CHECKPOINT_LIMIT - a->bytes) {
        a->overflow = true;
        return;
    }
    a->bytes += cost;
    sfz_Member m = {.dir = dir, .mode = mode, .content = d, .path = sfz_dup(path)};
    SFZ_PUSH(a, m);
}
typedef struct {
    sf_priv_Hash logical, physical, content;
    bool bytes;
    sfz_Inventory *inventory;
    bool names_only;
} sfz_Tree;
static uint32_t sfz_permissions(const sf_priv_Stat *st) {
#ifdef _WIN32
    (void)st;
    return 0;
#else
    return st->st_mode & 0777;
#endif
}
static void sfz_mode_value(sf_priv_Hash *h, uint32_t mode) {
#ifdef _WIN32
    (void)h;
    (void)mode;
#else
    sfz_num(h, mode);
#endif
}
static void sfz_mode(sf_priv_Hash *h, const sf_priv_Stat *st) {
    sfz_mode_value(h, sfz_permissions(st));
}
/* Filesystem observations and shared tree inventories use the same ordered
   logical representation. Source search roots need names and types only. */
static void sfz_tree_node(sfz_Tree *t, const char *p, bool dir, uint32_t mode, SF_Digest d) {
    sfz_text(&t->logical, p);
    sfz_num(&t->logical, dir);
    if (t->bytes) {
        sfz_text(&t->content, p);
        sfz_num(&t->content, dir);
        sfz_mode_value(&t->logical, mode);
        if (!dir) {
            sfz_digest(&t->logical, d);
            sfz_digest(&t->content, d);
        }
    }
}
static bool sfz_visit_tree(void *user, const char *p, const sf_priv_Stat *st, size_t depth,
                           bool *dir) {
    sfz_Tree *t = user;
    if (!depth && !*dir)
        return false;
    SF_Digest d = {0};
    if (t->bytes && !*dir && (!sf_priv_regular_product(st) || !sfz_bytes(p, st, NULL, d.bytes)))
        return false;
    if (t->inventory)
        sfz_capture_member(t->inventory, p, depth, *dir, sfz_permissions(st), d);
    sfz_tree_node(t, p, *dir, sfz_permissions(st), d);
    if (!t->names_only) {
        sfz_text(&t->physical, p);
        sfz_stat_hash(&t->physical, st);
    }
    return true;
}
static bool sfz_file_value(const char *s, const sf_priv_Stat *st, sfz_Value *v, bool bytes) {
    if (!sf_priv_isreg(st->st_mode))
        return false;
    sfz_stamp(st, SF_REUSED, v->stamp.bytes);
    if (!bytes)
        return true;
    if (!sfz_bytes(s, st, NULL, v->content.bytes))
        return false;
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_mode(&h, st);
    sfz_digest(&h, v->content);
    v->value = sfz_end(&h);
    v->hashed = true;
    return true;
}
static bool sfz_observe_product(const char *path, SF_Publication kind, sfz_Value *v,
                                sfz_Inventory *inventory) {
    *v = (sfz_Value){0};
    sf_priv_Stat st;
    SF_Result k = sfz_parent(path, false);
    if (k == SF_REUSED)
        k = sf_priv_probe(path, &st, false);
    if (k == SF_PENDING)
        return true;
    if (k != SF_REUSED)
        return false;
    if (kind == SF_TREE) {
        sfz_Tree tree = {
            sf_priv_hash_init(), sf_priv_hash_init(), sf_priv_hash_init(), true, inventory, false};
        if (!sfz_walk(path, 0, &tree, sfz_visit_tree, NULL))
            return false;
        v->value = sfz_end(&tree.logical);
        v->content = sfz_end(&tree.content);
        v->stamp = sfz_end(&tree.physical);
        v->hashed = true;
    } else if (!sf_priv_regular_product(&st) || !sfz_file_value(path, &st, v, true))
        return false;
    v->present = true;
    return true;
}
static bool sfz_product_value(const char *path, SF_Publication kind, sfz_Value *v) {
    return sfz_observe_product(path, kind, v, NULL);
}
/* Promote a metadata-only observation if another consumer needs the bytes.
   Promotion must describe the same file as the earlier observation. */
static bool sfz_read_input(sfz_Values *m, const char *path, bool optional, bool bytes) {
    size_t index = sfz_lookup(&m->index, path);
    sfz_Value *known = index == SIZE_MAX ? NULL : m->v + index;
    if (known && (!known->present || !bytes || known->hashed))
        return optional || known->present;
    sf_priv_Stat st;
    SF_Result k = sf_priv_probe(path, &st, true);
    sfz_Value v = {0};
    if (k == SF_REUSED) {
        if (!sfz_file_value(path, &st, &v, bytes))
            return false;
        v.present = true;
    } else if (k != SF_PENDING || !optional)
        return false;
    if (known) {
        if (!v.present || !sfz_equal(known->stamp, v.stamp))
            return false;
        *known = v;
    } else
        sfz_add_value(m, path, v);
    return true;
}
static bool sfz_tool(sfz_Values *m, const char *name) {
    if (sfz_value_at(m, name))
        return true;
    char *resolved = sf_find_tool(name);
    sf_priv_Stat st;
    bool ok = resolved && !sf_priv_stat(resolved, &st) && sf_priv_isreg(st.st_mode);
    if (ok) {
        sf_priv_Hash h = sf_priv_hash_init();
        sfz_text(&h, name);
        sfz_text(&h, resolved);
        sfz_stat_hash(&h, &st);
        sfz_Value tool = {.present = true};
        tool.hashed = sfz_bytes(resolved, &st, NULL, tool.content.bytes);
        sfz_num(&h, tool.hashed);
        if (tool.hashed)
            sfz_digest(&h, tool.content);
        tool.value = sfz_end(&h);
        sfz_add_value(m, name, tool);
    }
    free(resolved);
    return ok;
}
static const char *sfz_ssh(const SF_Exec *x) {
    return x->ssh ? x->ssh : "ssh";
}
/* Portable keys never replace the local key. The scope is an explicit
   promise covering implicit tools, SDK, target and path independence. */
static void sfz_platform_id(sf_priv_Hash *h) {
#if defined(_WIN32)
    sfz_text(h, "windows");
#elif defined(__APPLE__)
    sfz_text(h, "apple");
#elif defined(__FreeBSD__)
    sfz_text(h, "freebsd");
#elif defined(__NetBSD__)
    sfz_text(h, "netbsd");
#elif defined(__OpenBSD__)
    sfz_text(h, "openbsd");
#elif defined(__DragonFly__)
    sfz_text(h, "dragonfly");
#elif defined(__ANDROID__)
    sfz_text(h, "android");
#elif defined(__linux__)
    sfz_text(h, "linux");
#if defined(__GLIBC__)
    sfz_text(h, "glibc");
    sfz_num(h, __GLIBC__);
    sfz_num(h, __GLIBC_MINOR__);
#elif defined(__UCLIBC__)
    sfz_text(h, "uclibc");
#else
    sfz_text(h, "non-glibc");
#endif
#else
    sfz_text(h, "other");
#endif
#if defined(__x86_64__) || defined(_M_X64)
    sfz_text(h, "x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
    sfz_text(h, "aarch64");
#elif defined(__i386__) || defined(_M_IX86)
    sfz_text(h, "x86");
#elif defined(__arm__) || defined(_M_ARM)
    sfz_text(h, "arm");
#else
    sfz_text(h, "other");
#endif
    uint16_t v = 1;
    sfz_num(h, sizeof(void *));
    sfz_num(h, *(const unsigned char *)&v);
}
static bool sfz_context_key(const SF_Config *cfg, SF_ObsEpoch *e, sf_priv_Hash h, SF_Digest *out) {
    sfz_text(&h, e->epoch);
    sfz_num(&h, cfg->environment != NULL);
    if (cfg->environment) {
        for (size_t j = 0; cfg->environment[j]; j++) {
            const char *key = cfg->environment[j];
            if (!*key || strchr(key, '='))
                return false;
            const char *value = getenv(key);
            sfz_text(&h, key);
            sfz_num(&h, value != NULL);
            if (value)
                sfz_text(&h, value);
        }
    } else if (!sfz_hash_environment(&h, e->inject ? e->epoch : NULL))
        return false;
    sfz_num(&h, 0);
    *out = sfz_end(&h);
    return true;
}
/* Reading umask by changing it in the host would race other threads.
   Linux exposes the calling thread's value. Elsewhere isolate the query
   in a child that uses only async-signal-safe calls. */
#ifndef _WIN32
static bool sfz_creation_mask(unsigned *out) {
#if defined(__linux__) && !defined(SF_BUILD_NO_PROCFS)
    FILE *f = fopen("/proc/thread-self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "Umask: %o", out) == 1) {
                fclose(f);
                return *out <= 0777;
            }
        fclose(f);
    }
#endif
    int p[2];
    if (pipe(p))
        return false;
    pid_t pid = fork();
    if (!pid) {
        unsigned mask = (unsigned)umask(0);
        ssize_t n;
        do {
            n = write(p[1], &mask, sizeof mask);
        } while (n < 0 && errno == EINTR);
        _exit(n == (ssize_t)sizeof mask ? 0 : 1);
    }
    close(p[1]);
    int status = 0;
    pid_t result = -1;
    if (pid > 0) {
        do {
            result = waitpid(pid, &status, 0);
        } while (result < 0 && errno == EINTR);
    }
    ssize_t n = -1;
    if (result > 0 && WIFEXITED(status) && !WEXITSTATUS(status)) {
        do {
            n = read(p[0], out, sizeof *out);
        } while (n < 0 && errno == EINTR);
    }
    close(p[0]);
    return n == (ssize_t)sizeof *out && *out <= 0777;
}
#endif
static bool sfz_common_context(const SF_Context *ctx, SF_ObsEpoch *e) {
    const SF_Config *cfg = ctx->cfg;
    const SF_SharedCache *shared = &ctx->request->shared;
    e->epoch = getenv("SOURCE_DATE_EPOCH");
    e->inject = !e->epoch;
    if (e->inject)
        e->epoch = "946684800";
    if (!*e->epoch || strspn(e->epoch, "0123456789") != strlen(e->epoch))
        return false;
    char *cwd = sf_cwd();
    if (!cwd)
        return false;
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_text(&h, "SF3 action v3");
    sfz_text(&h, cwd);
    free(cwd);
    unsigned mask = 0;
#ifndef _WIN32
    if (!sfz_creation_mask(&mask))
        return false;
#endif
    e->creation_mask = mask;
    sfz_num(&h, mask);
    sfz_platform_id(&h);
    sf_priv_Hash base = h;
    e->base_context = sfz_end(&base);
    if (!sfz_context_key(cfg, e, h, &e->context))
        return false;
    if (shared->directory) {
        sf_priv_Hash portable = sf_priv_hash_init();
        sfz_text(&portable, "SF3 shared action v2");
        sfz_num(&portable, mask);
        sfz_platform_id(&portable);
        sfz_text(&portable, shared->scope);
        if (!sfz_context_key(cfg, e, portable, &e->portable))
            return false;
        sf_priv_Hash scope = sf_priv_hash_init();
        sfz_text(&scope, shared->scope);
        e->scope = sfz_end(&scope);
    }
    /* Search names affect action identity. Physical stability is only compared in E1. */
    sfz_Tree tree = {.logical = sf_priv_hash_init(), .names_only = ctx->request->fast};
    if (!tree.names_only) {
        tree.physical = sf_priv_hash_init();
        sfz_digest(&tree.physical, e->context);
    }
    for (size_t i = 0; cfg->roots && cfg->roots[i]; i++) {
        const char *p = cfg->roots[i];
        sf_priv_Stat st;
        SF_Result k = sfz_parent(p, false);
        if (k == SF_REUSED)
            k = sf_priv_probe(p, &st, false);
        sfz_text(&tree.logical, p);
        sfz_num(&tree.logical, k);
        if (!tree.names_only) {
            sfz_text(&tree.physical, p);
            sfz_num(&tree.physical, k);
        }
        if (k == SF_ERROR || (k == SF_REUSED && !sfz_walk(p, 0, &tree, sfz_visit_tree, NULL)))
            return false;
    }
    e->names = sfz_end(&tree.logical);
    if (!tree.names_only)
        e->stability = sfz_end(&tree.physical);
    return true;
}
static bool sfz_observe(const SF_Context *c, SF_ObsEpoch *e, const sfz_Record *results) {
    const SF_Config *cfg = c->cfg;
    const char *epoch = getenv("SOURCE_DATE_EPOCH");
    if (epoch && (!*epoch || strspn(epoch, "0123456789") != strlen(epoch)))
        return sfz_error(c->request, SF_DIAG_OBSERVATION, SIZE_MAX, "SOURCE_DATE_EPOCH",
                         "SOURCE_DATE_EPOCH expected non-negative decimal seconds");
    if (!sfz_common_context(c, e))
        return sfz_error(c->request, SF_DIAG_OBSERVATION, SIZE_MAX, NULL,
                         "cannot observe source roots or environment");
    const sfz_Graph *g = c->graph;
    e->products = sf_priv_zero(g->products, sizeof *e->products);
    for (size_t i = 0; i < cfg->count; i++)
        if (c->graph->wanted[i]) {
            const SF_Task *t = cfg->tasks + i;
            const SF_Exec *x = &t->policy.execution;
            size_t base = g->first[i];
            const sfz_Record *used =
                results ? results + base : sfz_previous(c->history, g->out[base].path);
            if (!sfz_tool(&e->tools, t->argv[0]))
                return sfz_error(c->request, SF_DIAG_OBSERVATION, i, t->argv[0],
                                 "cannot identify tool");
            if (x->host && !sfz_tool(&e->tools, sfz_ssh(x)))
                return sfz_error(c->request, SF_DIAG_REMOTE, i, sfz_ssh(x),
                                 "cannot identify SSH client");
            for (size_t u = base; u < g->first[i + 1]; u++) {
                const sfz_Product *o = g->out + u;
                if (!sfz_product_value(o->path, o->kind, e->products + u))
                    return sfz_error(c->request, SF_DIAG_OBSERVATION, i, o->path,
                                     "invalid product type or path");
                if (!results && !c->certifying && !c->request->provenance &&
                    e->products[u].present && !sfz_previous(c->history, o->path) &&
                    !(c->claims && sfz_lookup(c->claims, o->path) != SIZE_MAX))
                    return sfz_error(c->request, SF_DIAG_OWNERSHIP, i, o->path,
                                     "unowned output already exists");
            }
            for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
                const char *s = t->inputs[j];
                SF_Projection proj = sfz_projection(t, j);
                if (sfz_lookup(&g->producer, s) == SIZE_MAX &&
                    !sfz_read_input(&e->files, s,
                                    proj == SF_EXISTS ||
                                        (!results && (c->certifying || c->request->provenance)),
                                    proj == SF_DEFAULT || proj == SF_CONTENT))
                    return sfz_error(c->request, SF_DIAG_OBSERVATION, i, s,
                                     "missing or invalid input");
            }
            if (used && (!used->provisional || c->request->fast) &&
                t->policy.discovery != SF_DEP_NONE)
                for (size_t j = 0; j < used->count; j++) {
                    const char *s = used->deps[j];
                    if (sfz_declared(c, i, s) ||
                        (!sfz_value_at(&e->files, s) && !sfz_external_dependency(c, s)))
                        continue;
                    if (!sfz_read_input(&e->files, s, !results, true))
                        return sfz_error(c->request, SF_DIAG_OBSERVATION, i, s,
                                         "invalid discovery");
                }
        }
    return true;
}
/* Resolve an action against the sealed base plus a sparse overlay. External
   dependencies first reported by the compiler are stored separately. */
typedef enum { SFZ_LOCAL, SFZ_COMPARE, SFZ_SHARED } sfz_KeyMode;
static void sfz_executor_key(sf_priv_Hash *h, const SF_Context *c, const SF_ObsEpoch *e,
                             const SF_Task *t) {
    const SF_Exec *x = &t->policy.execution;
    const SF_Distributed *pool = c->request->distributed;
    sfz_num(h, pool ? 2 : x->host != NULL);
    if (pool) {
        sfz_text(h, pool->identity);
        sfz_text(h, pool->workspace ? pool->workspace : "");
    }
    if (x->host) {
        sfz_text(h, x->host);
        sfz_text(h, x->identity);
        sfz_digest(h, sfz_value_at(&e->tools, sfz_ssh(x))->value);
    }
}
static void sfz_argv_key(sf_priv_Hash *h, const SF_Task *t) {
    sfz_num(h, sfz_len(t->argv));
    for (size_t j = 0; t->argv[j]; j++)
        sfz_text(h, t->argv[j]);
}
static bool sfz_action(const SF_Context *c, size_t i, const SF_ObsEpoch *e,
                       const sfz_Value *overlay, const sfz_Values *extra, sfz_Record *r,
                       sfz_KeyMode mode) {
    const SF_Task *t = c->cfg->tasks + i;
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_digest(&h, mode == SFZ_SHARED ? e->portable : e->context);
    const sfz_Graph *g = c->graph;
    sfz_num(&h, g->first[i + 1] - g->first[i]);
    for (size_t u = g->first[i]; u < g->first[i + 1]; u++) {
        sfz_text(&h, g->out[u].path);
        sfz_num(&h, g->out[u].kind);
    }
    sfz_num(&h, t->policy.discovery);
    sfz_num(&h, t->policy.always_run);
    if (t->policy.toolchain.driver != SF_DRIVER_GNU) {
        sfz_text(&h, "SF3 CL driver v1");
        sfz_num(&h, t->policy.toolchain.driver);
    }
    sfz_text(&h, t->policy.toolchain.identity ? t->policy.toolchain.identity : "");
    const sfz_Value *tool = sfz_value_at(&e->tools, t->argv[0]);
    sfz_digest(&h, mode == SFZ_SHARED ? tool->content : tool->value);
    sfz_executor_key(&h, c, e, t);
    if (t->policy.discovery != SF_DEP_NONE)
        sfz_digest(&h, e->names);
    sfz_argv_key(&h, t);
    bool complete = true;
    for (unsigned k = 0; k < 2; k++) {
        const char *const *in = k ? r->deps : t->inputs;
        size_t n = k ? r->count : sfz_len(t->inputs);
        sfz_num(&h, n);
        for (size_t j = 0; j < n; j++) {
            const char *p = in[j];
            sfz_text(&h, p);
            /* A depfile may repeat an explicit input. Its declared projection
               already contributed and must not be widened to DEFAULT. */
            if (k && sfz_declared(c, i, p))
                continue;
            size_t from = sfz_lookup(&g->producer, p);
            SF_Projection proj = k ? SF_DEFAULT : sfz_projection(t, j);
            sfz_num(&h, from != SIZE_MAX);
            sfz_num(&h, proj);
            const sfz_Value *v;
            if (from != SIZE_MAX) {
                if (k) {
                    complete = false;
                    continue;
                }
                v = (overlay ? overlay : e->products) + from;
                if (!v->present)
                    return false;
            } else {
                v = sfz_value_at(&e->files, p);
                if (k && extra && (!v || !v->hashed))
                    v = sfz_value_at(extra, p);
            }
            if (!v || (!v->present && proj != SF_EXISTS)) {
                complete = false;
                continue;
            }
            sfz_num(&h, v->present);
            if (proj == SF_EXISTS)
                continue;
            /* A forced second build assigns fresh file identities. Only the
               cross-run comparison normalizes a generated STAMP to its value. */
            if (proj == SF_STAMP && !(mode == SFZ_COMPARE && from != SIZE_MAX))
                sfz_digest(&h, v->stamp);
            else if (v->hashed)
                sfz_digest(&h, proj == SF_CONTENT ? v->content : v->value);
            else
                complete = false;
        }
    }
    r->evidence.action = sfz_end(&h);
    r->evidence.complete = complete;
    return true;
}
