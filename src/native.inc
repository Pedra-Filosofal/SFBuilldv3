typedef struct {
    SF_Arena storage;
    SF_Paths sources;
    SF_Config cfg;
    char *cc;
    bool *unbounded;
    size_t custom;
    const SF_NativeTarget **owners; /* CLI target for each native task */
} sfz_Project;
static void sfz_project_free(sfz_Project *p) {
    sf_paths_free(&p->sources);
    free(p->cc);
    sf_arena_free(&p->storage);
}
static const char **sfz_vector(SF_Arena *a, size_t n) {
    if (n >= SIZE_MAX / sizeof(char *))
        sf_priv_oom();
    const char **v = sfz_alloc(a, (n + 1) * sizeof *v, _Alignof(const char *));
    v[n] = NULL;
    return v;
}
/* SF_Project and explicit native declarations share the same translation.
   Deduplicate search roots without reordering the compiler's arguments. */
typedef struct {
    const char **v;
    size_t n, cap;
    sfz_Map index;
    SF_Arena *storage;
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
        for (size_t j = 0; t->source_dirs && t->source_dirs[j]; j++)
            if (!sfz_add_root(&roots, t->source_dirs[j], r)) {
                ok = false;
                break;
            }
        if (!ok)
            break;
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
/* Also used to omit the transient dependency options from compdb. */
static const char *const *sfz_dependency_flags(SF_Driver driver) {
    static const char *const msvc[] = {"/sourceDependencies", "{dep}", NULL};
    static const char *const clang_cl[] = {"/clang:-MD", "/clang:-MF", "/clang:{dep}",
                                           "/clang:-MT", "/clang:sf",  NULL};
    static const char *const gnu[] = {"-MD", "-MF", "{dep}", "-MT", "sf", NULL};
    return driver == SF_DRIVER_MSVC ? msvc : driver == SF_DRIVER_CLANG_CL ? clang_cl : gnu;
}
static SF_Task sfz_compile_unit(SF_Arena *a, const SF_NativeTarget *t, const SF_Unit *u,
                                const char *cc, const char *const *includes) {
    SF_Cmd inputs = {.arena = a}, args = {.arena = a};
    sf_cmd_append(&inputs, u->source);
    sf_cmd_extend(&inputs, u->inputs);
    SF_Driver driver = t->toolchain.driver;
    bool cl = driver != SF_DRIVER_GNU;
    sf_cmd_append(&args, cc);
    if (t->kind == SF_SHARED_LIBRARY)
        sf_cmd_append(&args, "-fPIC");
    sf_cmd_extend(&args, t->toolchain.compile_flags);
    sf_cmd_extend(&args, t->flags);
    sf_cmd_extend(&args, u->flags);
    for (size_t j = 0; includes && includes[j]; j++)
        sf_cmd_append(&args, cl ? "/I" : "-I", includes[j]);
    if (cl)
        sf_cmd_append(&args, "/nologo", "/c", "/Fo{out}", u->source);
    else
        sf_cmd_append(&args, "-c", u->source, "-o", "{out}");
    sf_cmd_extend(&args, sfz_dependency_flags(driver));
    /* GNU -MT names a depfile rule, even when the project produces "sf". */
    size_t *literal = NULL;
    if (!cl) {
        literal = SF_ARRAY(a, size_t, 2);
        literal[0] = args.count - 1;
        literal[1] = SIZE_MAX;
    }
    return (SF_Task){.output = u->object,
                     .inputs = inputs.argv,
                     .argv = args.argv,
                     .literal_args = literal,
                     .policy = {.discovery = driver == SF_DRIVER_MSVC ? SF_DEP_MSVC : SF_DEP_GNU,
                                .toolchain = t->toolchain,
                                .execution = t->execution}};
}
static SF_Task sfz_link_target(SF_Arena *a, const SF_NativeTarget *t, const char *cc) {
    SF_Cmd inputs = {.arena = a}, cmd = {.arena = a};
    for (size_t i = 0; i < t->unit_count; i++)
        sf_cmd_append(&inputs, t->units[i].object);
    for (size_t i = 0; t->links && t->links[i]; i++)
        sf_cmd_append(&inputs, t->links[i]->output);
    sf_cmd_extend(&inputs, t->libraries);
    bool archive = t->kind == SF_ARCHIVE;
    static const size_t ar_mode[] = {1, SIZE_MAX}; /* rcs or rcsD */
    const SF_Toolchain *tools = &t->toolchain;
    const char *ar = t->archiver ? t->archiver : tools->archiver;
    const char *ld = t->linker ? t->linker : tools->linker;
    if (tools->driver != SF_DRIVER_GNU) {
        bool msvc = tools->driver == SF_DRIVER_MSVC;
        const char *tool = archive ? (ar ? ar : (msvc ? "lib" : "llvm-lib"))
                                   : (ld ? ld : (msvc ? "link" : "lld-link"));
        sf_cmd_append(&cmd, tool, "/NOLOGO", "/OUT:{out}");
        sf_cmd_extend(&cmd, inputs.argv);
        sf_cmd_extend(&cmd, t->link_flags);
    } else if (archive) {
        sf_cmd_append(&cmd, ar ? ar : "ar", t->archive_mode == SF_AR_DETERMINISTIC ? "rcsD" : "rcs",
                      "{out}");
        sf_cmd_extend(&cmd, inputs.argv);
    } else {
        sf_cmd_append(&cmd, ld ? ld : cc);
        if (t->kind == SF_SHARED_LIBRARY)
            sf_cmd_append(&cmd, "-shared");
        sf_cmd_extend(&cmd, inputs.argv);
        sf_cmd_extend(&cmd, t->link_flags);
        sf_cmd_append(&cmd, "-o", "{out}");
    }
    return (SF_Task){.output = t->output,
                     .inputs = inputs.argv,
                     .argv = cmd.argv,
                     .literal_args = archive && tools->driver == SF_DRIVER_GNU ? ar_mode : NULL,
                     .policy = {.publication = t->kind == SF_EXECUTABLE ? SF_PROGRAM : SF_FILE,
                                .toolchain = t->toolchain,
                                .execution = t->execution}};
}
static bool sfz_validate_target(const SF_Native *pr, size_t i, size_t remaining,
                                const SF_Request *r) {
    const SF_NativeTarget *t = pr->targets + i;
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
    for (size_t j = 0; t->links && t->links[j]; j++) {
        const SF_NativeTarget *lib = t->links[j];
        /* Do not subtract or dereference a foreign pointer. */
        uintptr_t slot = ((uintptr_t)lib - (uintptr_t)pr->targets) / sizeof *lib;
        if (slot >= pr->count || lib != &pr->targets[slot])
            return sfz_declaration(r, SIZE_MAX, path,
                                   "targets[%zu].links[%zu] must reference this project's targets",
                                   i, j);
        if (lib == t || t->kind == SF_ARCHIVE ||
            (lib->kind != SF_ARCHIVE && lib->kind != SF_SHARED_LIBRARY))
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].links[%zu] requires a different library and a non-archive consumer",
                i, j);
    }
    if (r->mode != SF_CLEAN && !t->unit_count && !(t->source_dirs && t->source_dirs[0]) &&
        !sfz_len(t->libraries) && !(t->links && t->links[0]))
        return sfz_declaration(r, SIZE_MAX, path, "targets[%zu] expected at least one %s, got none",
                               i, t->kind == SF_ARCHIVE ? "unit" : "unit or library");
    for (size_t j = 0; j < t->unit_count; j++) {
        const SF_Unit *u = t->units + j;
        if (!sfz_path(u->source))
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].units[%zu].source expected a canonical relative path, got %.120s", i,
                j, sfz_value_text(u->source));
        if (u->object && !sfz_path(u->object))
            return sfz_declaration(
                r, SIZE_MAX, path,
                "targets[%zu].units[%zu].object expected a canonical relative path, got %.120s", i,
                j, sfz_value_text(u->object));
    }
    return true;
}
static bool sfz_native_check(const SF_Native *pr, const SF_Request *r, size_t *count) {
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
        if (!sfz_validate_target(pr, i, SFZ_MAX - n, r))
            return false;
        n += t->unit_count + 1;
    }
    sfz_Map names = {0};
    for (size_t i = 0; i < pr->count; i++) {
        const char *name = pr->targets[i].name;
        if (name && (!sfz_nonempty(name) || !sfz_insert(&names, name, i))) {
            free(names.v);
            return sfz_declaration(r, SIZE_MAX, name, "target names must be nonempty and unique");
        }
    }
    for (size_t i = 0; i < pr->count; i++) {
        size_t j = sfz_lookup(&names, pr->targets[i].output);
        if (j != SIZE_MAX && j != i) {
            free(names.v);
            return sfz_declaration(r, SIZE_MAX, pr->targets[i].output,
                                   "target name conflicts with another output");
        }
    }
    free(names.v);
    *count = n;
    return true;
}
/* Discover into the round arena. The declaration remains immutable across watch,
   repeated API calls, and clean after a source directory has disappeared. */
static bool sfz_native_scan(SF_Arena *a, SF_Native *pr, size_t *count, const SF_Request *r) {
    SF_NativeTarget *copy = NULL;
    for (size_t i = 0; i < pr->count; i++) {
        const SF_NativeTarget *t = pr->targets + i;
        if (!t->source_dirs || !t->source_dirs[0])
            continue;
        SF_Cmd sources = {.arena = a};
        for (size_t j = 0; t->source_dirs[j]; j++) {
            const char *dir = t->source_dirs[j];
            if (!sfz_path(dir))
                return sfz_declaration(r, SIZE_MAX, dir, "expected a canonical source directory");
            if (r->mode == SF_CLEAN)
                continue;
            SF_Paths files = {0};
            if (!sf_sources(dir, ".c", true, &files))
                return sfz_declaration(r, SIZE_MAX, dir, "cannot read source directory for %s",
                                       t->output);
            if (files.n > SFZ_MAX - *count) {
                sf_paths_free(&files);
                return sfz_declaration(r, SIZE_MAX, dir, "too many source files");
            }
            *count += files.n;
            for (size_t k = 0; k < files.n; k++)
                sf_cmd_append(&sources, sf_arena_strdup(a, files.v[k]));
            sf_paths_free(&files);
        }
        if (r->mode == SF_CLEAN)
            continue;
        if (!sources.count && !t->unit_count && !sfz_len(t->libraries) &&
            !(t->links && t->links[0]))
            return sfz_declaration(r, SIZE_MAX, t->output, "sources expected at least one .c file");
        if (!copy) {
            copy = SF_ARRAY(a, SF_NativeTarget, pr->count);
            memcpy(copy, pr->targets, pr->count * sizeof *copy);
        }
        SF_Unit *units = SF_ARRAY(a, SF_Unit, t->unit_count + sources.count);
        if (t->unit_count)
            memcpy(units, t->units, t->unit_count * sizeof *units);
        for (size_t j = 0; j < sources.count; j++)
            units[t->unit_count + j].source = sources.argv[j];
        copy[i].unit_count += sources.count;
        copy[i].units = units;
    }
    if (copy)
        pr->targets = copy;
    return true;
}
static bool sfz_native_init(sfz_Project *p, const SF_Native *pr, const SF_Request *r) {
    size_t n = 0;
    if (!sfz_native_check(pr, r, &n))
        return false;
    SF_Native scanned = *pr;
    if (!sfz_native_scan(&p->storage, &scanned, &n, r))
        return false;
    pr = &scanned;
    p->custom = pr->task_count;
    p->cfg = (SF_Config){.state = pr->state, .environment = pr->environment};
    p->unbounded = sfz_alloc(&p->storage, (n + 1) * sizeof(bool), _Alignof(bool));
    if (!sfz_native_roots(p, pr, r))
        return false;
    if (r->mode == SF_CLEAN && !n)
        return true;
    if (!n)
        return sfz_declaration(r, SIZE_MAX, NULL,
                               "native project expected at least one target or task, got none");
    SF_Arena *a = &p->storage;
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
        SF_NativeTarget resolved = *t;
        SF_Unit *units = NULL;
        for (size_t j = 0; j < t->unit_count; j++) {
            if (!t->units[j].object) {
                if (!units) {
                    units = SF_ARRAY(a, SF_Unit, t->unit_count);
                    memcpy(units, t->units, t->unit_count * sizeof *units);
                    resolved.units = units;
                }
                units[j].object =
                    sf_arena_fmt(a, "%s.obj/%s/%s%s", pr->state, t->output, units[j].source,
                                 t->toolchain.driver == SF_DRIVER_GNU ? ".o" : ".obj");
                if (!units[j].object)
                    return sfz_declaration(r, SIZE_MAX, t->output,
                                           "cannot format object path for unit %zu", j);
            }
            tasks[at] = sfz_compile_unit(a, t, resolved.units + j, cc, pr->includes);
            tasks[at++].policy.always_run = p->unbounded[unit++];
        }
        tasks[at++] = sfz_link_target(a, &resolved, cc);
    }
    return true;
}
SF_Report sf_native_build(const SF_Native *project, SF_Request r) {
    sfz_Project p = {0};
    SF_Report report = {.result = SF_ERROR};
    if (sfz_native_init(&p, project, &r)) {
        if (r.targets) {
            sfz_Map names = {0};
            for (size_t i = 0; i < project->count; i++)
                if (project->targets[i].name)
                    sfz_insert(&names, project->targets[i].name, i);
            const char **paths = sfz_vector(&p.storage, sfz_len(r.targets));
            for (size_t i = 0; r.targets[i]; i++) {
                size_t j = sfz_lookup(&names, r.targets[i]);
                paths[i] = j == SIZE_MAX ? r.targets[i] : project->targets[j].output;
            }
            free(names.v);
            r.targets = paths;
        }
        report = sf_build(&p.cfg, r);
    }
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
