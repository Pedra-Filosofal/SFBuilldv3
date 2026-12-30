typedef struct {
    sfz_Arena storage;
    SF_Paths sources;
    SF_Config cfg;
    char *cc;
    bool *unbounded;
} sfz_Project;
static void sfz_project_free(sfz_Project *p) {
    sf_paths_free(&p->sources);
    free(p->cc);
    sfz_release_arena(&p->storage);
}
static const char **sfz_vector(sfz_Arena *a, size_t n) {
    if (n >= SIZE_MAX / sizeof(char *))
        sf_priv_oom();
    const char **v = sfz_alloc(a, (n + 1) * sizeof *v, _Alignof(const char *));
    v[n] = NULL;
    return v;
}
static void sfz_append(const char **v, size_t *at, const char *const *s) {
    for (size_t i = 0; s && s[i]; i++)
        v[(*at)++] = s[i];
}
/* SF_Project and explicit native declarations share the same translation.
   Deduplicate search roots without reordering the compiler's arguments. */
typedef struct {
    const char **v;
    size_t n, cap;
    sfz_Map index;
    sfz_Arena *storage;
    bool unbounded;
} sfz_Roots;
static bool sfz_add_root(sfz_Roots *roots, const char *dir, const SF_Request *r) {
    size_t n = dir ? strlen(dir) : 0;
    if (n > 1 && dir[n - 1] == '/') {
        char *clean = sfz_arena_string(roots->storage, dir, "");
        while (n > 1 && clean[n - 1] == '/')
            clean[--n] = 0;
        dir = clean;
    }
    if (!sfz_nonempty(dir))
        return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, dir, "expected search path");
    while (!strncmp(dir, "./", 2) && dir[2])
        dir += 2;
    if (!strcmp(dir, ".") || !strcmp(dir, "..") || !strcmp(dir, "/")) {
        roots->unbounded = true;
        return true;
    }
    if (!strncmp(dir, "../", 3) || sfz_absolute(dir)) {
        char *cwd = sf_cwd();
        if (!cwd)
            return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, dir, "cannot resolve search root");
        if (*dir == '.') {
            char *path = sfz_dup(cwd);
            while (!strncmp(dir, "../", 3)) {
                char *parent = sf_path_parent(path);
                free(path);
                path = parent;
                dir += 3;
            }
            if (!strcmp(dir, "..") || !strcmp(dir, ".")) {
                free(path);
                free(cwd);
                roots->unbounded = true;
                return true;
            }
            char *absolute = sf_path_join(path, dir);
            dir = sfz_arena_string(roots->storage, absolute, "");
            free(absolute);
            free(path);
        }
        if (sfz_under(cwd, dir)) {
            /* The workspace or one of its ancestors also contains products
               and private state. Never recursively scan these as inputs. */
            roots->unbounded = true;
            free(cwd);
            return true;
        }
        if (sfz_under(dir, cwd))
            dir += strlen(cwd) + 1;
        free(cwd);
    }
    if (!sfz_path(dir) && !sfz_absolute(dir))
        return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, dir, "expected canonical search path");
    if (sfz_insert(&roots->index, dir, roots->n))
        SFZ_PUSH(roots, dir);
    return true;
}
static bool sfz_flag_roots(sfz_Roots *roots, const char *const *flags, bool cl,
                           const SF_Request *r) {
    for (size_t i = 0; flags && flags[i]; i++) {
        const char *f = flags[i];
        size_t prefix = cl && !strncmp(f, "/external:I", 11) ? 11
                        : cl && !strncmp(f, "/I", 2)         ? 2
                        : !strncmp(f, "-I", 2)               ? 2
                        : !strncmp(f, "-iquote", 7)          ? 7
                        : !strncmp(f, "-isystem", 8)         ? 8
                                                             : 0;
        if (!prefix || !strcmp(f, "-I-"))
            continue;
        const char *dir = f[prefix] ? f + prefix : flags[++i];
        if (!sfz_add_root(roots, dir, r))
            return false;
    }
    return true;
}
static bool sfz_native_roots(sfz_Project *p, const SF_Native *pr, const SF_Request *r) {
    sfz_Roots roots = {.storage = &p->storage};
    bool ok = true;
    for (size_t i = 0; ok && pr->roots && pr->roots[i]; i++)
        ok = sfz_add_root(&roots, pr->roots[i], r);
    for (size_t i = 0; ok && pr->includes && pr->includes[i]; i++)
        ok = sfz_add_root(&roots, pr->includes[i], r);
    bool common = roots.unbounded;
    size_t unit = 0;
    for (size_t i = 0; ok && i < pr->count; i++) {
        const SF_NativeTarget *t = pr->targets + i;
        roots.unbounded = common;
        bool cl = t->toolchain.driver != SF_DRIVER_GNU;
        ok = sfz_flag_roots(&roots, t->toolchain.compile_flags, cl, r) &&
             sfz_flag_roots(&roots, t->flags, cl, r);
        bool target = roots.unbounded;
        for (size_t j = 0; ok && j < t->unit_count; j++) {
            roots.unbounded = target;
            ok = sfz_flag_roots(&roots, t->units[j].flags, cl, r);
            p->unbounded[unit++] = roots.unbounded;
        }
    }
    if (ok && roots.n) {
        const char **dirs = sfz_vector(&p->storage, roots.n);
        memcpy(dirs, roots.v, roots.n * sizeof *dirs);
        p->cfg.roots = dirs;
    }
    free(roots.index.v);
    free(roots.v);
    return ok;
}
static SF_Task sfz_compile_unit(sfz_Arena *a, const SF_NativeTarget *t, const SF_Unit *u,
                                const char *cc, const char *const *includes) {
    const char **inputs = sfz_vector(a, 1 + sfz_len(u->inputs));
    size_t m = 0;
    inputs[m++] = u->source;
    sfz_append(inputs, &m, u->inputs);
    size_t ni = sfz_len(includes);
    bool pic = t->kind == SF_SHARED_LIBRARY;
    SF_Driver driver = t->toolchain.driver;
    bool cl = driver != SF_DRIVER_GNU;
    size_t tail = driver == SF_DRIVER_MSVC ? 6 : 9;
    const char **args = sfz_vector(a, 1 + pic + sfz_len(t->toolchain.compile_flags) +
                                          sfz_len(t->flags) + sfz_len(u->flags) + 2 * ni + tail);
    size_t k = 0;
    args[k++] = cc;
    if (pic)
        args[k++] = "-fPIC";
    sfz_append(args, &k, t->toolchain.compile_flags);
    sfz_append(args, &k, t->flags);
    sfz_append(args, &k, u->flags);
    for (size_t j = 0; j < ni; j++) {
        args[k++] = cl ? "/I" : "-I";
        args[k++] = includes[j];
    }
    /* Keep the dependency switches last so compdb can omit them. */
    if (driver == SF_DRIVER_MSVC)
        sfz_append(args, &k,
                   SF_ARGS("/nologo", "/c", "/Fo{out}", u->source, "/sourceDependencies", "{dep}"));
    else if (driver == SF_DRIVER_CLANG_CL)
        sfz_append(args, &k,
                   SF_ARGS("/nologo", "/c", "/Fo{out}", u->source, "/clang:-MD", "/clang:-MF",
                           "/clang:{dep}", "/clang:-MT", "/clang:sf"));
    else
        sfz_append(args, &k,
                   SF_ARGS("-c", u->source, "-o", "{out}", "-MD", "-MF", "{dep}", "-MT", "sf"));
    return (SF_Task){.output = u->object,
                     .inputs = inputs,
                     .argv = args,
                     .policy = {.discovery = driver == SF_DRIVER_MSVC ? SF_DEP_MSVC : SF_DEP_GNU,
                                .toolchain = t->toolchain,
                                .execution = t->execution}};
}
static SF_Task sfz_link_target(sfz_Arena *a, const SF_NativeTarget *t, const char *cc) {
    size_t n = t->unit_count + sfz_len(t->libraries), m = 0;
    const char **inputs = sfz_vector(a, n);
    while (m < t->unit_count) {
        inputs[m] = t->units[m].object;
        m++;
    }
    sfz_append(inputs, &m, t->libraries);
    bool archive = t->kind == SF_ARCHIVE;
    bool shared = t->kind == SF_SHARED_LIBRARY;
    const char **cmd = sfz_vector(a, 3 + shared + n + sfz_len(t->link_flags));
    size_t k = 0;
    const SF_Toolchain *tools = &t->toolchain;
    const char *ar = t->archiver ? t->archiver : tools->archiver;
    const char *ld = t->linker ? t->linker : tools->linker;
    if (tools->driver != SF_DRIVER_GNU) {
        bool msvc = tools->driver == SF_DRIVER_MSVC;
        cmd[k++] = archive ? (ar ? ar : (msvc ? "lib" : "llvm-lib"))
                           : (ld ? ld : (msvc ? "link" : "lld-link"));
        cmd[k++] = "/NOLOGO";
        cmd[k++] = "/OUT:{out}";
        sfz_append(cmd, &k, inputs);
        sfz_append(cmd, &k, t->link_flags);
    } else if (archive) {
        cmd[k++] = ar ? ar : "ar";
        /* Archiver capabilities are a property of the toolchain, not the host OS. */
        cmd[k++] = t->archive_mode == SF_AR_DETERMINISTIC ? "rcsD" : "rcs";
        cmd[k++] = "{out}";
        sfz_append(cmd, &k, inputs);
    } else {
        cmd[k++] = ld ? ld : cc;
        if (shared)
            cmd[k++] = "-shared";
        sfz_append(cmd, &k, inputs);
        sfz_append(cmd, &k, t->link_flags);
        cmd[k++] = "-o";
        cmd[k++] = "{out}";
    }
    return (SF_Task){.output = t->output,
                     .inputs = inputs,
                     .argv = cmd,
                     .policy = {.publication = t->kind == SF_EXECUTABLE ? SF_PROGRAM : SF_FILE,
                                .toolchain = t->toolchain,
                                .execution = t->execution}};
}
static bool sfz_validate_target(const SF_NativeTarget *t, size_t i, size_t remaining,
                                const SF_Request *r) {
    const char *path = t->output;
    if ((unsigned)t->kind > SF_SHARED_LIBRARY)
        return sfz_declaration(
            r, SIZE_MAX, path,
            "targets[%zu].kind expected SF_EXECUTABLE, SF_ARCHIVE or SF_SHARED_LIBRARY, got %u", i,
            (unsigned)t->kind);
    if (!sfz_path(path))
        return sfz_declaration(r, SIZE_MAX, path,
                               "targets[%zu].output expected a canonical relative path, got %.120s",
                               i, sfz_value_text(path));
    SF_Driver driver = t->toolchain.driver;
    if ((unsigned)driver > SF_DRIVER_CLANG_CL)
        return sfz_declaration(
            r, SIZE_MAX, path,
            "targets[%zu].toolchain.driver expected GNU, MSVC or clang-cl, got %u", i,
            (unsigned)driver);
    const char *cl = driver == SF_DRIVER_MSVC ? "MSVC" : "clang-cl";
    if (driver != SF_DRIVER_GNU && t->kind == SF_SHARED_LIBRARY)
        return sfz_declaration(r, SIZE_MAX, path,
                               "targets[%zu] SF_SHARED_LIBRARY expected a GNU driver, got %s", i,
                               cl);
    if ((unsigned)t->archive_mode > SF_AR_PORTABLE)
        return sfz_declaration(r, SIZE_MAX, path,
                               "targets[%zu].archive_mode expected SF_AR_AUTO, SF_AR_DETERMINISTIC "
                               "or SF_AR_PORTABLE, got %u",
                               i, (unsigned)t->archive_mode);
    if (driver != SF_DRIVER_GNU && t->archive_mode != SF_AR_AUTO)
        return sfz_declaration(
            r, SIZE_MAX, path, "targets[%zu].archive_mode expected SF_AR_AUTO for %s, got %s", i,
            cl, t->archive_mode == SF_AR_PORTABLE ? "SF_AR_PORTABLE" : "SF_AR_DETERMINISTIC");
    if (t->unit_count && !t->units)
        return sfz_declaration(r, SIZE_MAX, path,
                               "targets[%zu].units expected %zu entries, got NULL", i,
                               t->unit_count);
    if (t->unit_count >= remaining)
        return sfz_declaration(
            r, SIZE_MAX, path,
            "targets[%zu] expected at most %zu remaining tasks, got %zu units plus one link task",
            i, remaining, t->unit_count);
    if (t->kind == SF_ARCHIVE) {
        if (sfz_len(t->libraries))
            return sfz_declaration(r, SIZE_MAX, path,
                                   "targets[%zu].libraries expected 0 for SF_ARCHIVE, got %zu", i,
                                   sfz_len(t->libraries));
        if (sfz_len(t->link_flags))
            return sfz_declaration(r, SIZE_MAX, path,
                                   "targets[%zu].link_flags expected 0 for SF_ARCHIVE, got %zu", i,
                                   sfz_len(t->link_flags));
        if (t->linker)
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].linker expected NULL for SF_ARCHIVE, got %.96s (use archiver)", i,
                sfz_value_text(t->linker));
    } else if (t->archiver || t->archive_mode != SF_AR_AUTO) {
        return sfz_declaration(r, SIZE_MAX, path, "targets[%zu].%s expected SF_ARCHIVE, got %s", i,
                               t->archiver ? "archiver" : "archive_mode",
                               t->kind == SF_EXECUTABLE ? "SF_EXECUTABLE" : "SF_SHARED_LIBRARY");
    }
    if (r->mode != SF_CLEAN && !t->unit_count && !sfz_len(t->libraries))
        return sfz_declaration(r, SIZE_MAX, path, "targets[%zu] expected at least one %s, got none",
                               i, t->kind == SF_ARCHIVE ? "unit" : "unit or library");
    for (size_t j = 0; j < t->unit_count; j++) {
        const SF_Unit *u = t->units + j;
        if (!sfz_path(u->source))
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].units[%zu].source expected a canonical relative path, got %.120s", i,
                j, sfz_value_text(u->source));
        if (!sfz_path(u->object))
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].units[%zu].object expected a canonical relative path, got %.120s", i,
                j, sfz_value_text(u->object));
    }
    return true;
}
static bool sfz_native_init(sfz_Project *p, const SF_Native *pr, const SF_Request *r) {
    if (!pr)
        return sfz_declaration(r, SIZE_MAX, NULL, "expected an SF_Native project, got NULL");
    if (!sfz_path(pr->state))
        return sfz_declaration(r, SIZE_MAX, pr->state,
                               "state expected a canonical relative path, got %.120s",
                               sfz_value_text(pr->state));
    if (pr->count > SFZ_MAX)
        return sfz_declaration(r, SIZE_MAX, NULL, "count expected at most %u targets, got %zu",
                               SFZ_MAX, pr->count);
    if (pr->count && !pr->targets)
        return sfz_declaration(r, SIZE_MAX, NULL, "targets expected %zu entries, got NULL",
                               pr->count);
    if (pr->task_count > SFZ_MAX)
        return sfz_declaration(r, SIZE_MAX, NULL, "task_count expected at most %u tasks, got %zu",
                               SFZ_MAX, pr->task_count);
    if (pr->task_count && !pr->tasks)
        return sfz_declaration(r, SIZE_MAX, NULL, "tasks expected %zu entries, got NULL",
                               pr->task_count);
    size_t n = pr->task_count;
    for (size_t i = 0; i < pr->count; i++) {
        const SF_NativeTarget *t = pr->targets + i;
        if (!sfz_validate_target(t, i, SFZ_MAX - n, r))
            return false;
        n += t->unit_count + 1;
    }
    p->cfg = (SF_Config){.state = pr->state, .environment = pr->environment};
    p->unbounded = sfz_alloc(&p->storage, (n + 1) * sizeof(bool), _Alignof(bool));
    if (!sfz_native_roots(p, pr, r))
        return false;
    if (r->mode == SF_CLEAN && !n)
        return true;
    if (!n)
        return sfz_declaration(r, SIZE_MAX, NULL,
                               "native project expected at least one target or task, got none");
    sfz_Arena *a = &p->storage;
    SF_Task *tasks = sfz_alloc(a, n * sizeof *tasks, _Alignof(SF_Task));
    p->cfg.tasks = tasks;
    p->cfg.count = n;
    size_t at = pr->task_count, unit = 0;
    if (at)
        memcpy(tasks, pr->tasks, at * sizeof *tasks);
    for (size_t i = 0; i < pr->count; i++) {
        const SF_NativeTarget *t = pr->targets + i;
        /* Cleaning still validates ownership against the declared inputs.
           It never runs tools and also works without an installed compiler. */
        const char *cc = t->cc ? t->cc : t->toolchain.compiler;
        if (!cc && t->toolchain.driver != SF_DRIVER_GNU)
            cc = t->toolchain.driver == SF_DRIVER_MSVC ? "cl" : "clang-cl";
        if (!cc && r->mode == SF_CLEAN)
            cc = "cc";
        if (!cc && (t->unit_count || (!t->linker && !t->toolchain.linker))) {
            if (!p->cc)
                p->cc = sf_find_cc();
            if (!(cc = p->cc))
                return sfz_error(r, SF_DIAG_OBSERVATION, SIZE_MAX, t->output,
                                 "C compiler not found");
        }
        for (size_t j = 0; j < t->unit_count; j++) {
            tasks[at] = sfz_compile_unit(a, t, t->units + j, cc, pr->includes);
            tasks[at++].policy.always_run = p->unbounded[unit++];
        }
        tasks[at++] = sfz_link_target(a, t, cc);
    }
    return true;
}
SF_Report sf_native_build(const SF_Native *project, SF_Request r) {
    sfz_Project p = {0};
    SF_Report report = {.result = SF_ERROR};
    if (sfz_native_init(&p, project, &r))
        report = sf_build(&p.cfg, r);
    sfz_project_free(&p);
    return report;
}
SF_Result sf_native_visit(const SF_Native *project, SF_ConfigVisitor visitor, void *user) {
    sfz_Project p = {0};
    SF_Result result = SF_ERROR;
    if (visitor && sfz_native_init(&p, project, &(SF_Request){0}))
        result = visitor(&p.cfg, user);
    sfz_project_free(&p);
    return result;
}
