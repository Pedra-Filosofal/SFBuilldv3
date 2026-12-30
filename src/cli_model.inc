/* Keep profile and tool overrides separate from the caller's declarations.
   All commands lower the same view, including queries and certificates. */
typedef struct {
    const SF_Native *native;
    sfz_Display *display;
    const char *prefix;
} sfz_Front;
static const char **sfz_flags(SF_Arena *a, const char *const *base, const char *const *extra) {
    SF_Cmd flags = {.arena = a};
    sf_cmd_extend(&flags, base);
    sf_cmd_extend(&flags, extra);
    return flags.argv;
}
static int sfz_profile_flags(SF_Arena *a, sfz_Display *d, const char *profile, SF_Driver driver,
                             const char *const **flags, const char *const **link_flags) {
    bool cl = driver != SF_DRIVER_GNU;
    if (!strcmp(profile, "debug"))
        *flags = sfz_flags(a, *flags, cl ? SF_ARGS("/Od", "/Z7") : SF_ARGS("-O0", "-g"));
    else if (!strcmp(profile, "release"))
        *flags = sfz_flags(a, *flags, cl ? SF_ARGS("/O2", "/DNDEBUG") : SF_ARGS("-O2", "-DNDEBUG"));
    else if (!strcmp(profile, "size"))
        *flags = sfz_flags(a, *flags, cl ? SF_ARGS("/O1", "/DNDEBUG") : SF_ARGS("-Os", "-DNDEBUG"));
    else if (!strcmp(profile, "sanitize")) {
        if (cl)
            return sfz_usage(d, "--profile=sanitize requires --driver=gnu", NULL);
        *flags = sfz_flags(
            a, *flags,
            SF_ARGS("-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"));
        if (link_flags)
            *link_flags = sfz_flags(a, *link_flags, SF_ARGS("-fsanitize=address,undefined"));
    } else if (strcmp(profile, "default"))
        return sfz_usage(d, "--profile expected default, debug, release, size or sanitize",
                         profile);
    return 0;
}
static bool sfz_named(const SF_NativeTarget *t, const char *s) {
    return (t->name && !strcmp(s, t->name)) || (t->output && !strcmp(s, t->output));
}
static bool sfz_known_name(const SF_Native *native, const SF_Builder *b, const char *name) {
    if (native && native->targets && native->count <= SFZ_MAX)
        for (size_t i = 0; i < native->count; i++)
            if (sfz_named(native->targets + i, name))
                return true;
    for (SF_Target *t = b ? b->first : NULL; t; t = t->next)
        if (!strcmp(t->name, name) || (t->output && !strcmp(t->output, name)))
            return true;
    return false;
}
static int sfz_native_options(sfz_Front *front, SF_Project *p, SF_Arena *a, sfz_Display *d,
                              const SF_Request *r, bool driver, const char *profile) {
    const SF_Native *pr = front->native;
    size_t n;
    if (!sfz_native_check(pr, r, &n))
        return 1;
    bool variant = strcmp(profile, "default") != 0;
    p->state = pr->state;
    if (!variant && !driver && !p->cc && !p->toolchain.linker && !p->toolchain.identity)
        return 0;
    if (variant) {
        const char *const *unused = NULL;
        if (sfz_profile_flags(a, d, profile, SF_DRIVER_GNU, &unused, NULL))
            return 2;
        p->state = sf_arena_fmt(a, "%s.%s", pr->state, profile);
        front->prefix = sfz_arena_string(a, p->state, ".out");
    }
    SF_Native *copy = SF_ARRAY(a, SF_Native, 1);
    *copy = *pr;
    SF_NativeTarget *targets = SF_ARRAY(a, SF_NativeTarget, pr->count);
    copy->targets = targets;
    for (size_t i = 0; i < pr->count; i++) {
        SF_NativeTarget *t = targets + i;
        *t = pr->targets[i];
        if (t->links) {
            size_t count = 0;
            while (t->links[count])
                count++;
            const SF_NativeTarget **refs = SF_ARRAY(a, const SF_NativeTarget *, count + 1);
            for (size_t j = 0; j < count; j++)
                refs[j] = targets + (t->links[j] - pr->targets);
            t->links = refs;
        }
        if (driver)
            t->toolchain.driver = p->toolchain.driver;
        if (p->cc)
            t->cc = p->cc;
        if (p->toolchain.linker && t->kind != SF_ARCHIVE)
            t->linker = p->toolchain.linker;
        if (p->toolchain.identity)
            t->toolchain.identity = p->toolchain.identity;
        if (sfz_profile_flags(a, d, profile, t->toolchain.driver, &t->flags,
                              t->kind == SF_ARCHIVE ? NULL : &t->link_flags))
            return 2;
    }
    front->native = copy;
    return 0;
}
/* Map actual declared products, never arbitrary strings embedded in flags.
   Generated C and headers stay in the same relative directory. */
static const char *const *sfz_rebase_list(SF_Arena *a, const char *const *items, const sfz_Graph *g,
                                          const char **paths, const SF_Config *cfg, size_t task) {
    if (!items)
        return NULL;
    const char **list = sfz_vector(a, sfz_len(items));
    const SF_Task *t = cfg ? cfg->tasks + task : NULL;
    const size_t *literal = t ? t->literal_args : NULL;
    for (size_t i = 0; items[i]; i++) {
        size_t j =
            t ? sfz_arg_product(g, task, t, i, &literal) : sfz_lookup(&g->producer, items[i]);
        list[i] = j == SIZE_MAX ? items[i] : paths[j];
    }
    return list;
}
static bool sfz_cli_load(sfz_Project *built, SF_Project p, sfz_Front front, const SF_Request *r) {
    front.display->project = built;
    if (!front.native)
        return sfz_project_init(built, p, r);
    if (!sfz_native_init(built, front.native, r))
        return false;
    if (front.native->count) {
        built->owners = SF_ARRAY(&built->storage, const SF_NativeTarget *, built->cfg.count);
        size_t k = 0;
        /* Each target emits its compile tasks followed by one link or archive. */
        for (size_t i = built->custom; i < built->cfg.count; i++) {
            built->owners[i] = front.native->targets + k;
            if (built->cfg.tasks[i].policy.discovery == SF_DEP_NONE)
                k++;
        }
    }
    if (!front.prefix && !built->custom)
        return true;
    SF_Config *cfg = &built->cfg;
    if (!cfg->count) {
        cfg->state = p.state;
        return true;
    }
    sfz_Graph g = {0};
    SF_Request check = *r;
    check.targets = NULL;
    bool ok = sfz_declare(cfg, &check, &g);
    if (ok && front.prefix) {
        SF_Arena *a = &built->storage;
        const char **paths = sfz_vector(a, g.products);
        for (size_t j = 0; j < g.products; j++)
            paths[j] = sf_arena_join(a, front.prefix, g.out[j].path);
        SF_Task *tasks = (SF_Task *)cfg->tasks; /* owned by the round arena */
        for (size_t i = 0; i < cfg->count; i++) {
            SF_Task *t = tasks + i;
            if (t->output)
                t->output = paths[g.first[i]];
            else {
                SF_Output *outputs = SF_ARRAY(a, SF_Output, t->output_count);
                for (size_t j = 0; j < t->output_count; j++)
                    outputs[j] = (SF_Output){paths[g.first[i] + j], t->outputs[j].kind};
                t->outputs = outputs;
            }
            t->argv = sfz_rebase_list(a, t->argv, &g, paths, cfg, i);
            t->inputs = sfz_rebase_list(a, t->inputs, &g, paths, NULL, i);
        }
        cfg->state = p.state;
    }
    sfz_graph_free(&g);
    return ok;
}
static void sfz_cli_unload(sfz_Project *built, sfz_Front front) {
    front.display->project = NULL;
    sfz_project_free(built);
}
static const char *sfz_cli_path(SF_Arena *a, sfz_Front front, const char *path) {
    return front.prefix ? sf_arena_join(a, front.prefix, path) : path;
}
static const char *sfz_program(SF_Arena *a, sfz_Front front, SF_Project p, const char *name) {
    if (!front.native)
        return !name || !strcmp(p.name, name) || !strcmp(p.output, name) ? p.output : NULL;
    const SF_NativeTarget *only = NULL;
    size_t n = 0;
    for (size_t i = 0; i < front.native->count; i++) {
        const SF_NativeTarget *t = front.native->targets + i;
        if (t->kind != SF_EXECUTABLE)
            continue;
        if (name && sfz_named(t, name))
            return sfz_cli_path(a, front, t->output);
        n++;
        only = t;
    }
    return !name && n == 1 ? sfz_cli_path(a, front, only->output) : NULL;
}
static int sfz_test_programs(SF_Arena *a, sfz_Front front, SF_Project *p, SF_Request *r,
                             sfz_Display *d) {
    SF_Test *tests = SF_ARRAY(a, SF_Test, p->test_count);
    SF_Cmd targets = {.arena = a};
    bool all = false;
    for (size_t i = 0; i < p->test_count; i++) {
        const SF_Test *t = p->tests + i;
        const char **args = sfz_vector(a, sfz_len(t->argv));
        bool bound = false;
        for (size_t j = 0; t->argv[j]; j++) {
            const char *arg = t->argv[j];
            size_t n = strlen(arg);
            bool named = n > 6 && !strncmp(arg, "{app:", 5) && arg[n - 1] == '}';
            if (named || !strcmp(arg, "{app}")) {
                const char *name = named ? sfz_slice_in(a, arg + 5, n - 6) : NULL;
                const char *program = sfz_program(a, front, *p, name);
                if (!program)
                    return sfz_usage(d, "test needs a unique executable, use {app:name}", t->name);
                sf_cmd_append(&targets, program);
                arg = sf_arena_join(a, ".", program);
                bound = true;
            }
            args[j] = arg;
        }
        tests[i] = (SF_Test){t->name, args};
        all |= !bound;
    }
    if (!all && front.native)
        r->targets = targets.argv;
    p->tests = tests;
    return 0;
}
