#if defined(SF_BUILD_IMPLEMENTATION) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#if defined(SF_BUILD_IMPLEMENTATION) && defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#ifndef SF_BUILD_V3_H
#define SF_BUILD_V3_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SF_BUILD_VERSION "3.0.0-alpha.6"
/* Block-scoped C compound literal. Keep its enclosing block alive for the call. */
#define SF_ARGS(...) ((const char *const[]){__VA_ARGS__, NULL})
#define SF_LITERAL_ARGS(...) ((const size_t[]){__VA_ARGS__, SIZE_MAX})
/* Zero-initialize, never copy a live owner. Addresses remain stable until
   rewind or sf_arena_free. Zero-size requests return NULL.
   As elsewhere in this library, exhaustion or size overflow is fatal. */
typedef struct {
    union sfz_Block *head;
    size_t next_size;
    uint64_t serial, top;
} SF_Arena;
/* Single-threaded, strictly LIFO. A mark belongs to one arena and can be
   consumed once. Rewind invalidates every allocation since save. Never
   rewind across a live consumer, including a growing SF_Cmd or a callback. */
typedef struct {
    SF_Arena *owner;
    union sfz_Block *head, *next;
    size_t used, next_size;
    uint64_t id, previous;
} SF_ArenaMark;
SF_ArenaMark sf_arena_save(SF_Arena *arena);
bool sf_arena_rewind(SF_Arena *arena, SF_ArenaMark mark);
void *sf_arena_alloc(SF_Arena *arena, size_t bytes);
void *sf_arena_calloc(SF_Arena *arena, size_t count, size_t width);
char *sf_arena_strdup(SF_Arena *arena, const char *text);
char *sf_arena_join(SF_Arena *arena, const char *directory, const char *leaf);
/* printf formatting. Returns NULL on a formatting error. */
char *sf_arena_fmt(SF_Arena *arena, const char *format, ...);
char *sf_arena_parent(SF_Arena *arena, const char *path);
char *sf_arena_stem(SF_Arena *arena, const char *path);
/* Replace the last extension, e.g. ".obj". An empty string removes it. */
char *sf_arena_replace_ext(SF_Arena *arena, const char *path, const char *extension);
/* Copies both the vector and its strings. */
const char *const *sf_arena_args(SF_Arena *arena, const char *const *args);
void sf_arena_free(SF_Arena *arena);
#define SF_ARENA_ARGS(arena, ...) sf_arena_args((arena), SF_ARGS(__VA_ARGS__))
#define SF_ARRAY(arena, type, n) ((type *)sf_arena_calloc((arena), (n), sizeof(type)))
/* Growable NULL-terminated argv. Start with {0} and call sf_cmd_free, or
   initialize .arena for arena lifetime. Strings are borrowed. Do not copy
   a live builder. Take argv only after the last append (growth may move it). */
typedef struct {
    SF_Arena *arena;
    const char **argv;
    size_t count, capacity;
} SF_Cmd;
void sf_cmd_extend(SF_Cmd *cmd, const char *const *argv);
#define sf_cmd_append(cmd, ...) sf_cmd_extend((cmd), SF_ARGS(__VA_ARGS__))
void sf_cmd_free(SF_Cmd *cmd);
/* Designated initializer fragments. Pass arrays, never pointers. */
#define SF_COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))
#define SF_UNITS(a) .units = (a), .unit_count = SF_COUNT_OF(a)
#define SF_TARGETS(a) .targets = (a), .count = SF_COUNT_OF(a)
#define SF_CUSTOM_TASKS(a) .tasks = (a), .task_count = SF_COUNT_OF(a)
#define SF_OUTPUTS(a) .outputs = (a), .output_count = SF_COUNT_OF(a)
#define SF_PROJECTIONS(a) .projections = (a), .projection_count = SF_COUNT_OF(a)

/* Pure semantics. All values are borrowed. A missing previous value means cold.
   Only a validated accepted record may serve as previous evidence. */
typedef enum { SF_ERROR = -1, SF_REUSED, SF_EXECUTED, SF_PENDING } SF_Result;
typedef enum {
    SF_MATCH,
    SF_COLD,
    SF_ACTION_CHANGED,
    SF_MISSING,
    SF_PRODUCT_CHANGED,
    SF_FORCED,
    SF_BLOCKED,
    SF_INCOMPLETE,
    SF_UNSTABLE,
    SF_UNCONFIRMED,
    SF_PROVISIONAL
} SF_Reason;
typedef struct {
    unsigned char bytes[32];
} SF_Digest;
typedef struct {
    SF_Digest action, product;
    bool complete, present;
} SF_Evidence;
typedef struct {
    SF_Result result;
    SF_Reason reason;
} SF_FpDiag;
typedef struct {
    SF_Digest context_before, context_after;
    const SF_Evidence *produced, *observed;
    size_t count;
    bool completed, fenced;
} SF_Acceptance;
SF_FpDiag sf_decide(const SF_Evidence *current, const SF_Evidence *previous);
SF_FpDiag sf_accept(const SF_Acceptance *check);
const char *sf_reason(SF_Reason reason);

/* All vectors of strings are NULL terminated, borrowed until return.
   Workspace paths use canonical relative names and / as separator.
   A search root may be a disjoint canonical absolute directory. External
   dependencies in compiler depfiles may be absolute. The source namespace
   and explicit include roots must include every mutable lookup directory. The caller owns and
   stabilizes the workspace, tools, environment and any implicit dependencies.
   Specify .output plus policy.publication, or .outputs plus output_count.
   Use one standalone token per output: {out:0}, {out:1}, ... ({out} aliases
   slot zero) and, with discovery, one {dep}. CL-style drivers also accept
   /Fo{out}, /OUT:{out} and /clang:{dep}. A task runs once for all slots.
   Recipes must write only those temporary paths, stop all work on exit and
   produce the same result regardless of the chosen temporary filename.
   Inputs of generated files are always explicit graph edges. */
/* MSVC JSON must name inputs[0] as Source. */
typedef enum { SF_DEP_NONE, SF_DEP_GNU, SF_DEP_MSVC } SF_Discovery;
typedef enum { SF_FILE, SF_PROGRAM, SF_TREE } SF_Publication;
typedef struct {
    const char *path;
    SF_Publication kind;
} SF_Output;
/* An explicit projection certifies independence of omitted properties.
   DEFAULT covers bytes and mode, CONTENT ignores mode, STAMP uses metadata,
   EXISTS allows a missing external file and only observes presence. */
typedef enum { SF_DEFAULT, SF_CONTENT, SF_STAMP, SF_EXISTS } SF_Projection;
typedef enum { SF_DRIVER_GNU, SF_DRIVER_MSVC, SF_DRIVER_CLANG_CL } SF_Driver;
typedef struct {
    const char *identity; /* SDK/ABI and other implicit inputs */
    SF_Driver driver;
    const char *compiler, *linker, *archiver;
    const char *const *compile_flags;
} SF_Toolchain;
/* Trusted coherent shared workspace. All workers must be interchangeable.
   Changing host names or slot counts does not change action identity. */
typedef struct {
    const char *host; /* NULL = local, otherwise OpenSSH host */
    size_t slots;
} SF_Worker;
typedef struct {
    const SF_Worker *workers;
    size_t n;
    const char *identity;         /* required, versions tools, environment and mounts */
    const char *ssh, *ssh_config; /* optional executable and OpenSSH -F file */
    const char *workspace;        /* optional absolute POSIX mount of this same workspace */
} SF_Distributed;
/* Authorize only when all current and future writes for this ticket have been
   fenced externally. Called under the session lock. NULL inspects only. */
typedef bool (*SF_ConfirmStopped)(void *user, const char *ticket);
SF_Result sf_recover_remote(const char *state, SF_ConfirmStopped confirm, void *user);
typedef struct {
    const char *host;     /* NULL for local. Remote requires a shared POSIX workspace. */
    const char *identity; /* remote environment equivalence is a caller contract */
    const char *ssh;      /* single executable, optional */
} SF_Exec;
typedef struct {
    SF_Discovery discovery;
    SF_Toolchain toolchain;
    SF_Publication publication;
    SF_Exec execution;
    bool always_run; /* Force execution, bypass reuse and shared publication. */
} SF_Policy;
typedef struct {
    const char *output;
    const char *const *inputs;
    const char *const *argv;
    SF_Policy policy;
    const SF_Output *outputs;
    size_t output_count;
    const SF_Projection *projections; /* one per input, or NULL for all DEFAULT */
    size_t projection_count;
    /* Exact argv matches to other tasks' products require inputs. For data
       collisions only, list increasing zero-based indices ending in SIZE_MAX.
       Reserved output and discovery placeholders cannot be marked literal. */
    const size_t *literal_args;
} SF_Task;
typedef struct {
    const char *state; /* private state directory, disjoint from all products and inputs */
    const SF_Task *tasks;
    size_t count;
    const char *const *roots;       /* immutable search trees for lookup and stability */
    const char *const *environment; /* NULL observes all. Omitted names must be irrelevant. */
} SF_Config;
typedef enum {
    SF_BUILD,
    SF_PLAN,
    SF_REBUILD,
    SF_VERIFY,
    SF_CLEAN,
    SF_GRAPH,
    SF_IMPACT,
    SF_CONSUMERS
} SF_Mode;
typedef enum {
    SF_EV_PLAN,
    SF_EV_START,
    SF_EV_FINISH,
    SF_EV_REUSE,
    SF_EV_RESTORE,
    SF_EV_ACCEPT,
    SF_EV_COMMIT,
    SF_EV_REMOVE,
    SF_EV_ERROR,
    SF_EV_PRODUCT,
    SF_EV_INPUT,
    SF_EV_DISCOVERED,
    SF_EV_AFFECTED,
    SF_EV_POSSIBLE,
    SF_EV_WARNING,
    SF_EV_DISPATCH,
    SF_EV_TICKET,
    SF_EV_EXPLAIN
} SF_EventKind;
/* Auxiliary evidence never authorizes reuse. Digest values are meaningful
   only when the corresponding has_* flag is set. SIZE_MAX means no producer. */
typedef enum {
    SF_COORD_NONE,
    SF_COORD_CONTEXT,
    SF_COORD_ENVIRONMENT,
    SF_COORD_DECLARATION,
    SF_COORD_TOOLCHAIN,
    SF_COORD_TOOL,
    SF_COORD_EXECUTOR,
    SF_COORD_ARGV,
    SF_COORD_SEARCH,
    SF_COORD_INPUT,
    SF_COORD_DISCOVERY,
    SF_COORD_OUTPUT,
    SF_COORD_SCOPE,
    SF_COORD_PRODUCER,
    SF_COORD_ACTION
} SF_Coordinate;
const char *sf_coordinate(SF_Coordinate coordinate);
typedef struct {
    SF_Reason reason;
    SF_Coordinate coordinate, root_coordinate;
    size_t task, producer, root_task;
    const char *path, *root_path;
    SF_Projection projection;
    bool has_old, has_new;
    SF_Digest old_digest, new_digest;
} SF_Explanation;
typedef enum { SF_ORIGIN_UNKNOWN, SF_ORIGIN_LOCAL, SF_ORIGIN_SSH, SF_ORIGIN_SHARED } SF_Origin;
typedef enum { SF_UNKNOWN, SF_FALSE, SF_TRUE } SF_Truth;
/* One row per requested product, in dependency order. All pointers are
   borrowed during the callback. Historical discovery is scoped to the task. */
typedef struct {
    size_t task, slot;
    const SF_Task *declaration;
    const char *path;
    SF_Publication kind;
    const SF_Evidence *historical, *observed;
    const char *const *discovered;
    size_t discovered_count;
    SF_Truth action_equal, result_equal;
    bool predicted_current, incidences_current;
    bool provisional; /* Historical product was built without E1. */
    SF_Origin origin; /* last accepted production or import */
    const char *worker;
    const SF_Explanation *explanation;
    SF_Digest argv_digest, tool_digest;
} SF_Provenance;
typedef bool (*SF_ProvenanceVisitor)(void *user, const SF_Provenance *product);
typedef enum {
    SF_DIAG_NONE,
    SF_DIAG_OPERATION,
    SF_DIAG_DECLARATION,
    SF_DIAG_OWNERSHIP,
    SF_DIAG_ORDER,
    SF_DIAG_CHECKPOINT,
    SF_DIAG_PROCESS,
    SF_DIAG_OBSERVATION,
    SF_DIAG_DISCOVERY,
    SF_DIAG_PUBLICATION,
    SF_DIAG_CACHE,
    SF_DIAG_ACCEPTANCE,
    SF_DIAG_REMOTE,
    SF_DIAG_CERTIFICATE,
    SF_DIAG_CANCELLED
} SF_Diagnostic;
const char *sf_diagnostic(SF_Diagnostic diagnostic);
typedef struct {
    SF_EventKind kind;
    size_t task;                /* SIZE_MAX outside a task */
    const char *path, *message; /* borrowed during callback */
    int code;
    const SF_Explanation *explanation; /* SF_EV_EXPLAIN only */
    SF_Diagnostic diagnostic;          /* category of SF_EV_ERROR */
    size_t total; /* requested tasks per pass, 0 before graph selection or during clean */
} SF_Event;
typedef struct {
    void (*emit)(void *user, const SF_Event *event);
    void *user;
} SF_Observer;
/* Optional trusted shared filesystem. Supplying directory and scope asserts
   location-independent recipes, equivalent SDK/ABI and stable implicit tools.
   Never accept shared objects from untrusted writers. */
typedef struct {
    const char *directory; /* canonical absolute path outside the workspace */
    const char *scope;     /* explicit project/toolchain/platform compatibility ID */
    bool read_only;
    bool group_access; /* POSIX only. Opt in on a fresh, trusted setgid cache root. */
} SF_SharedCache;
typedef struct {
    SF_Mode mode;
    size_t jobs; /* 0 uses pool capacity or local CPU count */
    const char *const *targets;
    const char *query; /* SF_IMPACT or SF_CONSUMERS */
    bool cache, keep_going;
    SF_Observer observer;
    bool (*cancelled)(void *user);
    void *user;
    SF_SharedCache shared;
    const SF_Distributed *distributed; /* exclusive with pinned SF_Exec.host */
    bool explain;
    SF_ProvenanceVisitor provenance; /* SF_PLAN only. False aborts the query. */
    void *provenance_user;
    bool fast; /* Development only. Skip E1 and allow provisional reuse in build/rebuild/plan. */
    /* Expanded task arguments, borrowed before dispatch. May contain secrets. */
    void (*command)(void *user, size_t task, const char *const *argv);
} SF_Request;
typedef struct {
    SF_Result result;
    size_t started, reused, restored, failed, pending, commits;
    /* restored includes shared_hits. A hit counts one task, even for multiple outputs. */
    size_t shared_hits, shared_misses, shared_stores, shared_skipped;
    size_t local_dispatches, remote_dispatches, remote_uncertain;
} SF_Report;
/* No mutable library globals. Concurrent sessions need disjoint workspaces,
   outputs and state. Observer callbacks must not re-enter a session. */
SF_Report sf_build(const SF_Config *config, SF_Request request);
/* Full-graph reuse claims for a stable, trusted workspace. Check ignores
   local history. SF_REUSED means valid, SF_PENDING means stale or incomplete.
   The checksum detects corruption and does not authenticate the producer. */
typedef struct SF_Certificate SF_Certificate;
SF_Result sf_certify(const SF_Config *, SF_Request, SF_Certificate **out);
SF_Result sf_check_certificate(const SF_Config *, SF_Request, const SF_Certificate *);
bool sf_certificate_save(const SF_Certificate *, const char *path);
bool sf_certificate_load(const char *path, SF_Certificate **out);
void sf_certificate_free(SF_Certificate *);

/* Optional CLI features. A recipe source opts into rebuilding the local
   driver. Recipe flags are independent of application flags. */
typedef struct {
    const char *source, *compiler;
    const char *const *flags, *const *inputs;
    SF_Driver driver;
} SF_Recipe;
typedef struct {
    const char *name;
    const char *const *argv; /* {app} or {app:name} expands to an executable */
} SF_Test;
#define SF_TESTS(a) .tests = (a), .test_count = SF_COUNT_OF(a)
/* Native targets. Declare mutable source namespaces in roots,
   include search paths in includes, and generated headers in unit.inputs.
   NULL-terminated libraries are ordered file paths, including other targets. */
typedef enum { SF_EXECUTABLE, SF_ARCHIVE, SF_SHARED_LIBRARY } SF_TargetKind;
typedef struct {
    const char *source, *object; /* NULL object derives a path from state, target and source */
    const char *const *flags, *const *inputs;
} SF_Unit;
typedef enum { SF_AR_AUTO, SF_AR_DETERMINISTIC, SF_AR_PORTABLE } SF_ArchiveMode;
typedef struct SF_NativeTarget {
    SF_TargetKind kind;
    const char *output;
    const SF_Unit *units;
    size_t unit_count;
    const char *cc, *linker, *archiver;
    const char *const *flags, *const *libraries, *const *link_flags;
    SF_Toolchain toolchain;
    SF_Exec execution;
    SF_ArchiveMode archive_mode; /* SF_ARCHIVE only. D requires a compatible archiver. */
    /* Direct library references in link order, before external libraries.
       Each pointer must address an element of this project's targets array. */
    const struct SF_NativeTarget *const *links;
    const char *name;               /* optional CLI alias */
    const char *const *source_dirs; /* recursively discover .c files on each build */
} SF_NativeTarget;
#define SF_LINKS(...) ((const SF_NativeTarget *const[]){__VA_ARGS__, NULL})
typedef struct {
    const char *state;
    const SF_NativeTarget *targets;
    size_t count;
    const char *const *roots, *const *includes, *const *environment;
    const SF_Task *tasks; /* optional custom tasks in the same graph */
    size_t task_count;
    SF_Recipe recipe;
    const SF_Test *tests;
    size_t test_count;
} SF_Native;
SF_Report sf_native_build(const SF_Native *project, SF_Request request);
/* Inspect translated declarations before execution. All pointers into the
   generated configuration expire when the visitor returns. */
typedef SF_Result (*SF_ConfigVisitor)(const SF_Config *config, void *user);
SF_Result sf_native_visit(const SF_Native *project, SF_ConfigVisitor visitor, void *user);

/* Incremental declaration API. Zero-initialize and keep the builder at a stable
   address. Helpers copy their strings. The fields supplied directly by the caller
   (including tasks and toolchain) are borrowed until the last build. */
typedef struct SF_Target SF_Target;
typedef struct {
    const char *state; /* default .sf-v3/native */
    SF_Toolchain toolchain;
    SF_Recipe recipe;
    const char *const *roots, *const *environment;
    const SF_Task *tasks;
    size_t task_count;
    SF_Arena storage;
    SF_Target *first, *last;
    size_t count, test_count;
    struct sfz_TestNode *tests, *last_test;
    const char *error;
} SF_Builder;
SF_Target *sf_executable(SF_Builder *builder, const char *name);
SF_Target *sf_library(SF_Builder *builder, const char *name);
SF_Target *sf_shared_library(SF_Builder *builder, const char *name);
void sf_target_output(SF_Target *target, const char *path);
void sf_sources_add(SF_Target *target, const char *directory);
void sf_source(SF_Target *target, const char *file);
void sf_unit(SF_Target *target, SF_Unit unit);
void sf_include(SF_Target *target, const char *directory);
void sf_target_flags(SF_Target *target, const char *const *flags);
void sf_target_link_flags(SF_Target *target, const char *const *flags);
#define sf_flags(target, ...) sf_target_flags((target), SF_ARGS(__VA_ARGS__))
#define sf_link_flags(target, ...) sf_target_link_flags((target), SF_ARGS(__VA_ARGS__))
void sf_link(SF_Target *consumer, SF_Target *library);
void sf_test(SF_Builder *builder, const char *name, SF_Target *app);
void sf_test_args(SF_Builder *builder, const char *name, SF_Target *app, const char *const *args);
SF_Report sf_builder_build(SF_Builder *builder, SF_Request request);
void sf_builder_free(SF_Builder *builder);

/* C project adapter. GNU, MSVC and clang-cl drivers. All libraries affecting the link
   belong in libraries, all extra include roots in includes. */
typedef struct {
    const char *sources, *output, *state, *cc;
    const char *const *flags, *const *link_flags, *const *includes, *const *libraries;
    const char *const *environment;
    SF_Toolchain toolchain;
    SF_Exec execution;
    const char *name; /* CLI alias for the final output, including profile variants */
    SF_Recipe recipe;
    const SF_Test *tests;
    size_t test_count;
} SF_Project;
SF_Report sf_project(SF_Project project, SF_Request request);
#ifdef SF_BUILD_CLI
int sf_project_main(int argc, char **argv, SF_Project project);
int sf_native_main(int argc, char **argv, const SF_Native *project);
/* Consumes and releases the builder on return, including usage errors. */
int sf_builder_main(int argc, char **argv, SF_Builder *builder);
#endif
