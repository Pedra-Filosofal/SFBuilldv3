/* Check the public observer independently of CLI formatting. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    const char *field, *cause;
    size_t task, total, plans, explanations, errors;
} Audit;

static void observe(void *user, const SF_Event *e) {
    Audit *a = user;
    assert(e->total == a->total);
    if (e->kind == SF_EV_ERROR) {
        assert(e->diagnostic == SF_DIAG_DECLARATION && e->task == a->task);
        assert(e->message && strstr(e->message, a->field) && strstr(e->message, a->cause));
        assert(e->path && !strcmp(e->path, "product"));
        a->errors++;
    } else if (e->kind == SF_EV_PLAN) {
        a->plans++;
    } else if (e->kind == SF_EV_EXPLAIN) {
        assert(e->explanation && e->explanation->task == e->task);
        a->explanations++;
    }
}

static void recipe(SF_Task task, const char *field, const char *cause) {
    Audit audit = {.field = field, .cause = cause};
    SF_Config cfg = {.tasks = &task, .count = 1, .state = "state"};
    SF_Request r = {.mode = SF_PLAN, .observer = {observe, &audit}};
    assert(sf_build(&cfg, r).result == SF_ERROR && audit.errors == 1);
}

static void target(SF_NativeTarget t, const char *field, const char *cause) {
    Audit audit = {.task = SIZE_MAX, .field = field, .cause = cause};
    SF_Native pr = {.targets = &t, .count = 1, .state = "state"};
    SF_Request r = {.mode = SF_PLAN, .observer = {observe, &audit}};
    assert(sf_native_build(&pr, r).result == SF_ERROR && audit.errors == 1);
}

int main(void) {
    SF_Task t = {.output = "product"};
    recipe(t, "argv[0]", "NULL");
    t.argv = SF_ARGS("gcc", "{out}", "{out:0}");
    recipe(t, "argv[2]", "duplicate");
    t.argv = SF_ARGS("gcc", "{out:1}");
    recipe(t, "index 0..0", "got 1");
    t.argv = SF_ARGS("gcc", "{out:01}");
    recipe(t, "argv[1]", "{out:01}");
    t.argv = SF_ARGS("gcc", "{out}", "{dep}");
    recipe(t, "expected 0", "got 1");
    t.argv = SF_ARGS("gcc", "{out}");
    t.policy.discovery = SF_DEP_GNU;
    recipe(t, "expected 1", "got 0");
    t.policy.discovery = SF_DEP_MSVC;
    recipe(t, "inputs[0]", "no inputs");
    t.policy.discovery = SF_DEP_NONE;
    t.policy.execution.host = "builder";
    recipe(t, "execution.identity", "NULL");
    t.policy.execution = (SF_Exec){0};
    t.inputs = SF_ARGS("input");
    SF_Projection invalid = (SF_Projection)42;
    t.projections = &invalid;
    recipe(t, "projection_count expected 1", "got 0");
    t.projection_count = 1;
    recipe(t, "projections[0]", "got 42");

    SF_NativeTarget n = {
        .kind = SF_SHARED_LIBRARY, .output = "product", .toolchain.driver = SF_DRIVER_CLANG_CL};
    target(n, "SF_SHARED_LIBRARY", "clang-cl");
    n.kind = SF_ARCHIVE;
    n.archive_mode = SF_AR_PORTABLE;
    target(n, "archive_mode", "SF_AR_PORTABLE");
    n.archive_mode = SF_AR_AUTO;
    n.libraries = SF_ARGS("lib.a");
    target(n, "libraries", "got 1");
    n.libraries = NULL;
    n.unit_count = 1;
    target(n, "units expected 1", "NULL");
    SF_Unit unit = {.source = "src/file.c", .object = "../obj"};
    n.units = &unit;
    target(n, "targets[0].units[0].object", "../obj");

    const SF_Output pair[] = {{"product", SF_FILE}, {"second", SF_FILE}};
    SF_Task tasks[] = {
        {.outputs = pair, .output_count = 2, .argv = SF_ARGS("gcc", "{out}")},
        {.output = "other", .argv = SF_ARGS("gcc", "{out}")},
        {.output = "final", .inputs = SF_ARGS("second"), .argv = SF_ARGS("gcc", "{out}")}};
    recipe(tasks[0], "missing", "{out:1}");
    tasks[0].argv = SF_ARGS("gcc", "{out}", "{out:1}");
    SF_Config cfg = {.tasks = tasks, .count = 3, .state = "state"};
    Audit audit = {.total = 2};
    SF_Request r = {.mode = SF_PLAN,
                    .targets = SF_ARGS("final"),
                    .observer = {observe, &audit},
                    .explain = true};
    assert(sf_build(&cfg, r).result == SF_PENDING);
    assert(audit.plans == 2 && audit.explanations == 2 && !audit.errors);
    puts("Diagnostics: fields, expected values and selected task count OK");
    return 0;
}
