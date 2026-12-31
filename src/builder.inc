/* Stable handles and append-only declarations. Freeze into a separate arena so a
   caller can extend a builder after sf_builder_build without retaining a graph. */
typedef struct sfz_UnitNode {
    struct sfz_UnitNode *next;
    SF_Unit unit;
} sfz_UnitNode;
typedef struct sfz_LinkNode {
    struct sfz_LinkNode *next;
    SF_Target *lib;
} sfz_LinkNode;
typedef struct sfz_TestNode {
    struct sfz_TestNode *next;
    SF_Test test;
} sfz_TestNode;
struct SF_Target {
    SF_Builder *owner;
    SF_Target *next;
    size_t index, unit_count;
    const char *name, *output;
    SF_TargetKind kind;
    SF_Cmd dirs, flags, link_flags;
    sfz_UnitNode *units, *last_unit;
    sfz_LinkNode *links, *last_link;
};
static void sfz_builder_error(SF_Builder *b, const char *message) {
    if (b && !b->error)
        b->error = message;
}
static SF_Target *sfz_target(SF_Builder *b, const char *name, SF_TargetKind kind) {
    if (!b)
        return NULL;
    if (!sfz_path(name) || strchr(name, '/') || strpbrk(name, "{}")) {
        sfz_builder_error(
            b, "expected a nonempty target name without directory components or braces");
        return NULL;
    }
    SF_Target *t = SF_ARRAY(&b->storage, SF_Target, 1);
    t->owner = b;
    t->name = sf_arena_strdup(&b->storage, name);
    t->kind = kind;
    t->index = b->count++;
    t->dirs.arena = t->flags.arena = t->link_flags.arena = &b->storage;
    if (b->last)
        b->last->next = t;
    else
        b->first = t;
    b->last = t;
    return t;
}
SF_Target *sf_executable(SF_Builder *b, const char *name) {
    return sfz_target(b, name, SF_EXECUTABLE);
}
SF_Target *sf_library(SF_Builder *b, const char *name) {
    return sfz_target(b, name, SF_ARCHIVE);
}
SF_Target *sf_shared_library(SF_Builder *b, const char *name) {
    return sfz_target(b, name, SF_SHARED_LIBRARY);
}
void sf_target_output(SF_Target *t, const char *path) {
    if (t) {
        if (!sfz_path(path))
            sfz_builder_error(t->owner, "expected a canonical relative output path");
        else
            t->output = sf_arena_strdup(&t->owner->storage, path);
    }
}
void sf_sources_add(SF_Target *t, const char *dir) {
    if (!t)
        return;
    if (!sfz_path(dir))
        sfz_builder_error(t->owner, "expected a canonical relative source directory");
    else
        sf_cmd_append(&t->dirs, sf_arena_strdup(&t->owner->storage, dir));
}
void sf_unit(SF_Target *t, SF_Unit unit) {
    if (!t)
        return;
    SF_Arena *a = &t->owner->storage;
    sfz_UnitNode *node = SF_ARRAY(a, sfz_UnitNode, 1);
    node->unit = (SF_Unit){.source = unit.source ? sf_arena_strdup(a, unit.source) : NULL,
                           .object = unit.object ? sf_arena_strdup(a, unit.object) : NULL,
                           .flags = unit.flags ? sf_arena_args(a, unit.flags) : NULL,
                           .inputs = unit.inputs ? sf_arena_args(a, unit.inputs) : NULL};
    if (t->last_unit)
        t->last_unit->next = node;
    else
        t->units = node;
    t->last_unit = node;
    t->unit_count++;
}
void sf_source(SF_Target *t, const char *path) {
    sf_unit(t, (SF_Unit){.source = path});
}
void sf_include(SF_Target *t, const char *dir) {
    if (!t)
        return;
    if (!sfz_nonempty(dir))
        sfz_builder_error(t->owner, "expected a nonempty include directory");
    else
        sf_flags(t, "-I", dir);
}
static void sfz_copy_flags(SF_Cmd *cmd, const char *const *flags) {
    for (size_t i = 0; flags && flags[i]; i++)
        sf_cmd_append(cmd, sf_arena_strdup(cmd->arena, flags[i]));
}
void sf_target_flags(SF_Target *t, const char *const *flags) {
    if (t)
        sfz_copy_flags(&t->flags, flags);
}
void sf_target_link_flags(SF_Target *t, const char *const *flags) {
    if (t)
        sfz_copy_flags(&t->link_flags, flags);
}
void sf_link(SF_Target *t, SF_Target *lib) {
    if (!t)
        return;
    if (!lib || lib->owner != t->owner || lib->kind == SF_EXECUTABLE) {
        sfz_builder_error(t->owner, "sf_link requires a library in the same builder");
        return;
    }
    sfz_LinkNode *edge = SF_ARRAY(&t->owner->storage, sfz_LinkNode, 1);
    edge->lib = lib;
    if (t->last_link)
        t->last_link->next = edge;
    else
        t->links = edge;
    t->last_link = edge;
}
void sf_test_args(SF_Builder *b, const char *name, SF_Target *app, const char *const *args) {
    if (!b)
        return;
    if (!sfz_nonempty(name) || !app || app->owner != b || app->kind != SF_EXECUTABLE) {
        sfz_builder_error(b, "sf_test requires a name and an executable from the same builder");
        return;
    }
    SF_Arena *a = &b->storage;
    sfz_TestNode *node = SF_ARRAY(a, sfz_TestNode, 1);
    SF_Cmd cmd = {.arena = a};
    sf_cmd_append(&cmd, sf_arena_fmt(a, "{app:%s}", app->name));
    sfz_copy_flags(&cmd, args);
    node->test = (SF_Test){sf_arena_strdup(a, name), cmd.argv};
    if (b->last_test)
        b->last_test->next = node;
    else
        b->tests = node;
    b->last_test = node;
    b->test_count++;
}
void sf_test(SF_Builder *b, const char *name, SF_Target *app) {
    sf_test_args(b, name, app, NULL);
}
void sf_builder_free(SF_Builder *b) {
    if (b) {
        sf_arena_free(&b->storage);
        *b = (SF_Builder){0};
    }
}
static const char *sfz_builder_output(SF_Arena *a, const SF_Target *t, SF_Driver driver) {
    if (t->output)
        return t->output;
    if (t->kind == SF_ARCHIVE)
        return sf_arena_fmt(a, driver == SF_DRIVER_GNU ? "bin/lib%s.a" : "bin/%s.lib", t->name);
    if (t->kind == SF_SHARED_LIBRARY) {
#ifdef __APPLE__
        return sf_arena_fmt(a, "bin/lib%s.dylib", t->name);
#elif defined(_WIN32)
        return sf_arena_fmt(a, "bin/%s.dll", t->name);
#else
        return sf_arena_fmt(a, "bin/lib%s.so", t->name);
#endif
    }
#ifdef _WIN32
    return sf_arena_fmt(a, "bin/%s.exe", t->name);
#else
    return sf_arena_fmt(a, "bin/%s", t->name);
#endif
}
/* Static libraries propagate their link requirements to the final linker.
   Order consumers before providers, emitting a diamond's shared library once. */
static bool sfz_builder_links(const SF_Builder *b, SF_NativeTarget *out, SF_Arena *a,
                              const SF_Request *r) {
    size_t *degree = SF_ARRAY(a, size_t, b->count);
    SF_Target **queue = SF_ARRAY(a, SF_Target *, b->count);
    size_t tail = 0;
    for (SF_Target *t = b->first; t; t = t->next)
        for (sfz_LinkNode *e = t->links; e; e = e->next)
            degree[e->lib->index]++;
    for (SF_Target *t = b->first; t; t = t->next)
        if (!degree[t->index])
            queue[tail++] = t;
    for (size_t i = 0; i < tail; i++)
        for (sfz_LinkNode *e = queue[i]->links; e; e = e->next)
            if (!--degree[e->lib->index])
                queue[tail++] = e->lib;
    if (tail != b->count) {
        if (!r->observer.emit)
            return false;
        sfz_CycleNode *nodes = SF_ARRAY(a, sfz_CycleNode, b->count);
        size_t start = SIZE_MAX;
        for (SF_Target *t = b->first; t; t = t->next) {
            if (!degree[t->index])
                continue;
            if (start == SIZE_MAX)
                start = t->index;
            nodes[t->index].name = t->name;
            for (sfz_LinkNode *e = t->links; e; e = e->next)
                nodes[e->lib->index].prev = t->index;
        }
        return sfz_cycle(r, "library dependency cycle: ", nodes, b->count, start, true);
    }
    for (SF_Target *t = b->first; t; t = t->next) {
        if (t->kind == SF_ARCHIVE || !t->links)
            continue;
        queue[0] = t;
        tail = 1;
        for (size_t i = 0; i < tail; i++) {
            if (i && queue[i]->kind != SF_ARCHIVE)
                continue;
            for (sfz_LinkNode *e = queue[i]->links; e; e = e->next)
                if (!degree[e->lib->index]++)
                    queue[tail++] = e->lib;
        }
        const char **libs = sfz_vector(a, tail - 1);
        size_t n = 1;
        for (size_t i = 0; i < n; i++) {
            if (i && queue[i]->kind != SF_ARCHIVE)
                continue;
            for (sfz_LinkNode *e = queue[i]->links; e; e = e->next)
                if (!--degree[e->lib->index]) {
                    libs[n - 1] = out[e->lib->index].output;
                    queue[n++] = e->lib;
                }
        }
        out[t->index].libraries = libs;
    }
    return true;
}
static bool sfz_builder_native(const SF_Builder *b, SF_Native *native, SF_Arena *a,
                               const SF_Request *r, SF_Driver driver) {
    if (!b || b->error || b->count > SFZ_MAX || b->test_count > SFZ_MAX)
        return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, NULL,
                         b && b->error ? b->error : "invalid builder or too many targets or tests");
    SF_NativeTarget *out = SF_ARRAY(a, SF_NativeTarget, b->count);
    SF_Test *tests = SF_ARRAY(a, SF_Test, b->test_count);
    *native = (SF_Native){.state = b->state ? b->state : ".sf-v3/native",
                          .targets = out,
                          .count = b->count,
                          .roots = b->roots,
                          .environment = b->environment,
                          .tasks = b->tasks,
                          .task_count = b->task_count,
                          .recipe = b->recipe,
                          .tests = tests,
                          .test_count = b->test_count};
    size_t k = 0;
    for (sfz_TestNode *node = b->tests; node; node = node->next)
        tests[k++] = node->test;
    for (SF_Target *t = b->first; t; t = t->next) {
        SF_Unit *units = SF_ARRAY(a, SF_Unit, t->unit_count);
        k = 0;
        for (sfz_UnitNode *node = t->units; node; node = node->next)
            units[k++] = node->unit;
        out[t->index] = (SF_NativeTarget){.name = t->name,
                                          .kind = t->kind,
                                          .output = sfz_builder_output(a, t, driver),
                                          .toolchain = b->toolchain,
                                          .source_dirs = t->dirs.argv,
                                          .units = units,
                                          .unit_count = t->unit_count,
                                          .flags = t->flags.argv,
                                          .link_flags = t->link_flags.argv};
    }
    return sfz_builder_links(b, out, a, r);
}
SF_Report sf_builder_build(SF_Builder *b, SF_Request r) {
    SF_Arena a = {0};
    SF_Native native;
    SF_Report report = {.result = SF_ERROR};
    if (sfz_builder_native(b, &native, &a, &r, b ? b->toolchain.driver : SF_DRIVER_GNU))
        report = sf_native_build(&native, r);
    sf_arena_free(&a);
    return report;
}
