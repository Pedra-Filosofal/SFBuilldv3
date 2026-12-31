#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

/* Compare Kahn's residual with independent transitive closure on every
   directed graph of four vertices, including loops and disconnected cycles. */
typedef struct {
    unsigned edges;
    const char *prefix;
    bool reported;
} CycleCase;
static void check_witness(void *user, const SF_Event *e) {
    CycleCase *c = user;
    assert(e->kind == SF_EV_ERROR && e->diagnostic == SF_DIAG_ORDER && !c->reported);
    c->reported = true;
    assert(e->message && !strncmp(e->message, c->prefix, strlen(c->prefix)));
    const char *p = e->message + strlen(c->prefix);
    char first = *p;
    unsigned seen = 0;
    assert(first >= 'a' && first <= 'd');
    while (p[1]) {
        assert(!strncmp(p + 1, " -> ", 4) && p[5] >= 'a' && p[5] <= 'd');
        unsigned from = p[0] - 'a', to = p[5] - 'a';
        assert(c->edges & (1u << (4 * from + to)));
        assert(!(seen & (1u << from)));
        seen |= 1u << from;
        p += 5;
    }
    assert(seen && *p == first);
}
static void check_cycles(void) {
    const char *names[] = {"a", "b", "c", "d"};
    const char *const *cmd = SF_ARGS("tool", "{out}");
    unsigned acyclic = 0;
    for (unsigned mask = 0; mask < 65536; mask++) {
        SF_Task tasks[4] = {0};
        const char *inputs[4][5] = {0};
        SF_Builder b = {0};
        SF_Target *libs[4];
        bool path[4][4] = {0};
        for (unsigned i = 0; i < 4; i++)
            libs[i] = sf_library(&b, names[i]);
        for (unsigned i = 0; i < 4; i++) {
            unsigned n = 0;
            for (unsigned j = 0; j < 4; j++) {
                if (mask & (1u << (4 * i + j))) {
                    inputs[i][n++] = names[j];
                    path[i][j] = true;
                    sf_link(libs[i], libs[j]);
                }
            }
            tasks[i] = (SF_Task){.output = names[i], .argv = cmd, .inputs = inputs[i]};
        }
        for (unsigned k = 0; k < 4; k++)
            for (unsigned i = 0; i < 4; i++)
                for (unsigned j = 0; j < 4; j++)
                    path[i][j] |= path[i][k] && path[k][j];
        bool cycle = path[0][0] || path[1][1] || path[2][2] || path[3][3];
        acyclic += !cycle;
        CycleCase c = {.edges = mask, .prefix = "dependency cycle: "};
        SF_Request r = {.observer = {check_witness, &c}};
        SF_Config cfg = {.state = "db", .tasks = tasks, .count = 4};
        sfz_Graph g = {0};
        assert(sfz_declare(&cfg, &r, &g) == !cycle);
        assert(c.reported == cycle);
        sfz_graph_free(&g);
        c = (CycleCase){.edges = mask, .prefix = "library dependency cycle: "};
        SF_NativeTarget out[4] = {0};
        assert(sfz_builder_links(&b, out, &b.storage, &r) == !cycle);
        assert(c.reported == cycle);
        sf_builder_free(&b);
    }
    assert(acyclic == 543);
    puts("Cycle witnesses: 65536 directed graphs in both task and library order OK");
}

static void expect_error(void *user, const SF_Event *e) {
    const char **expected = user;
    if (e->kind == SF_EV_ERROR) {
        assert(*expected && e->message && strstr(e->message, *expected));
        assert(e->diagnostic == (strstr(*expected, "cycle") ? SF_DIAG_ORDER : SF_DIAG_DECLARATION));
        *expected = NULL;
    }
}
static void check_graph(const char *tool) {
    const char *expected = "dependency cycle: one -> three -> two -> one";
    SF_Request plan = {.mode = SF_PLAN, .observer = {expect_error, &expected}};
    const char *const *cmd = SF_ARGS(tool, "{out}");
    SF_Task tasks[] = {{.output = "tail", .inputs = SF_ARGS("one"), .argv = cmd},
                       {.output = "one", .inputs = SF_ARGS("three"), .argv = cmd},
                       {.output = "two", .inputs = SF_ARGS("one"), .argv = cmd},
                       {.output = "three", .inputs = SF_ARGS("two"), .argv = cmd}};
    SF_Config cfg = {.state = "graph", .count = 4, .tasks = tasks};
    assert(sf_build(&cfg, plan).result == SF_ERROR && !expected);
    tasks[1].inputs = NULL;
    tasks[1].argv = SF_ARGS(tool, "two", "{out}");
    expected = "argv[1] references product 'two'";
    assert(sf_build(&cfg, plan).result == SF_ERROR && !expected);
    tasks[1].literal_args = SF_LITERAL_ARGS(1);
    assert(sf_build(&cfg, plan).pending == 4);
    tasks[1].literal_args = SF_LITERAL_ARGS(1, 2);
    expected = "invalid literal_args index 2";
    assert(sf_build(&cfg, plan).result == SF_ERROR && !expected);
    tasks[1].literal_args = SF_LITERAL_ARGS(1, 1);
    expected = "invalid literal_args index 1";
    assert(sf_build(&cfg, plan).result == SF_ERROR && !expected);
}
static void source(const char *path) {
    FILE *f = fopen(path, "w");
    assert(f && fputs("int f(void) { return 1; }\n", f) >= 0 && !fclose(f));
}
int main(int argc, char **argv) {
    (void)argc;
    char *compiler = sf_executable_path(argv[0]);
    assert(compiler && sf_mkdirs("src"));
    check_cycles();
    check_graph(compiler);
    source("src/one.c");
    SF_Builder b = {.toolchain.compiler = compiler};
    SF_Target *app = sf_executable(&b, "demo");
    sf_sources_add(app, "src");
    SF_Request plan = {.mode = SF_PLAN, .targets = SF_ARGS("demo")};
    SF_Report r = sf_builder_build(&b, plan);
    assert(r.result == SF_PENDING && r.pending == 2);
    source("src/two.c");
    assert(sf_builder_build(&b, plan).pending == 3);
    sf_target_output(app, "sf"); /* also the -MT argument in every GNU compile */
    assert(sf_builder_build(&b, plan).pending == 3);
    for (int i = 0; i < 64; i++) {
        char name[32];
        snprintf(name, sizeof name, "other%d", i);
        SF_Target *other = sf_executable(&b, name);
        sf_source(other, "src/one.c");
    }
    sf_target_output(app, "out/custom");
    sf_flags(app, "-Wall");
    assert(sf_builder_build(&b, plan).pending == 3);
    assert(sf_builder_build(&b, (SF_Request){.mode = SF_PLAN}).pending == 131);
    sf_builder_free(&b);
    sf_builder_free(&b);
    SF_Target *tail = sf_library(&b, "tail");
    SF_Target *a = sf_library(&b, "a");
    SF_Target *c = sf_library(&b, "c");
    SF_Target *d = sf_library(&b, "d");
    sf_link(a, tail);
    sf_link(a, c);
    sf_link(c, d);
    sf_link(d, a);
    const char *expected = "library dependency cycle: a -> c -> d -> a";
    plan.observer = (SF_Observer){expect_error, &expected};
    assert(sf_builder_build(&b, plan).result == SF_ERROR && !expected);
    sf_builder_free(&b);
    a = sf_library(&b, "self");
    sf_link(a, a);
    expected = "library dependency cycle: self -> self";
    assert(sf_builder_build(&b, plan).result == SF_ERROR && !expected);
    sf_builder_free(&b);
    plan.observer = (SF_Observer){0};
    SF_Builder foreign = {0};
    sf_link(sf_executable(&b, "demo"), sf_library(&foreign, "lib"));
    assert(sf_builder_build(&b, plan).result == SF_ERROR);
    sf_builder_free(&b);
    sf_builder_free(&foreign);
    SF_Builder errors = {0};
    SF_Target *bad = sf_executable(&errors, "bad");
    sf_link(bad, NULL);
    assert(errors.error && strstr(errors.error, "sf_link requires a library") != NULL);
    sf_target_output(bad, "../bad");
    assert(errors.error && strstr(errors.error, "sf_link requires a library") != NULL);
    sf_builder_free(&errors);
    SF_Builder shared = {.toolchain.compiler = compiler};
    SF_Target *library = sf_shared_library(&shared, "shared");
    SF_Target *consumer = sf_executable(&shared, "consumer");
    assert(library && consumer);
    source("src/shared.c");
    sf_source(library, "src/shared.c");
    sf_source(consumer, "src/one.c");
    sf_link(consumer, library);
    SF_Arena names = {0};
#ifdef _WIN32
    const char *library_name = "bin/shared.dll";
#elif defined(__APPLE__)
    const char *library_name = "bin/libshared.dylib";
#else
    const char *library_name = "bin/libshared.so";
#endif
    assert(!strcmp(sfz_builder_output(&names, library, SF_DRIVER_GNU), library_name));
    sf_arena_free(&names);
    SF_Request all = {.mode = SF_PLAN};
    assert(sf_builder_build(&shared, all).pending == 4);
    sf_builder_free(&shared);
    free(compiler);
    puts("Builder: repeated translation, rescanning, stable handles and invalid links OK");
    return 0;
}
