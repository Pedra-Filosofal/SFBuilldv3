/* Optional presentation layer. No command-line state escapes this call. */
static void sfz_print_target(const sfz_Display *d, size_t i) {
    const char *name = sfz_target_name(d, i);
    if (name)
        fprintf(stderr, "[%s] ", name);
}
static double sfz_clock_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER stamp, rate;
    QueryPerformanceCounter(&stamp);
    QueryPerformanceFrequency(&rate);
    return (double)stamp.QuadPart * 1000.0 / (double)rate.QuadPart;
#else
    struct timespec stamp;
    if (clock_gettime(CLOCK_MONOTONIC, &stamp))
        return 0;
    return (double)stamp.tv_sec * 1000 + stamp.tv_nsec / 1000000.0;
#endif
}
static void sfz_command_line(void *user, size_t i, const char *const *argv) {
    sfz_Display *d = user;
    if (d->quiet && !d->json)
        return;
    if (d->json) {
        fprintf(stderr, "{\"schema\":3,\"event\":\"command\",\"task\":");
        if (i == SIZE_MAX)
            fputs("null", stderr);
        else
            fprintf(stderr, "%zu", i);
        sfz_json_target(stderr, d, "target", i);
        fputs(",\"argv\":", stderr);
        sfz_json_list(stderr, argv, sfz_len(argv));
        fputs("}\n", stderr);
    } else {
        fputs("[sf3] ", stderr);
        sfz_print_target(d, i);
        fputc('$', stderr);
        for (size_t j = 0; argv[j]; j++) {
            fputc(' ', stderr);
            if (!*argv[j] || strpbrk(argv[j], " \t\r\n\""))
                sfz_json_string(stderr, argv[j]);
            else
                fputs(argv[j], stderr);
        }
        fputc('\n', stderr);
    }
}
static const char *sfz_hint(const sfz_Display *d, const SF_Event *e) {
    if (e->kind != SF_EV_ERROR || !e->message)
        return NULL;
    if (!strcmp(e->message, "unknown target"))
        return "Run 'build targets' and use 'build <product>' or 'build <source.c>'.";
    if (!strcmp(e->message, "cannot identify tool") || !strcmp(e->message, "C compiler not found"))
        return d->doctor ? "Check PATH or specify --cc=PATH and --linker=PATH."
                         : "Check PATH, --cc and --linker. Run 'build doctor' to inspect tool "
                           "resolution.";
    if (e->diagnostic == SF_DIAG_PROCESS)
        return "Use --verbose to inspect the command and its arguments.";
    if (!strcmp(e->message, "unowned output already exists"))
        return "Move the existing file aside or choose another output path. Clean only removes "
               "tracked files.";
    if (e->diagnostic == SF_DIAG_DECLARATION && strstr(e->message, "sources expected"))
        return "Add a .c file to the source directory or check SF_Project.sources.";
    if (e->diagnostic == SF_DIAG_CHECKPOINT)
        return "Check state permissions and free space. Preserve damaged state before rebuilding "
               "in a fresh workspace.";
    if (e->diagnostic == SF_DIAG_REMOTE && strstr(e->message, "unconfirmed"))
        return "Inspect 'build recover' before clearing any remote ticket.";
    return NULL;
}
static const char *sfz_label(const sfz_Display *d, size_t i, const char *fallback) {
    if (!d->project || i >= d->project->cfg.count)
        return fallback;
    const SF_Task *t = d->project->cfg.tasks + i;
    return i >= d->project->custom && t->policy.discovery != SF_DEP_NONE ? t->inputs[0]
           : t->output                                                   ? t->output
                                                                         : t->outputs[0].path;
}
static const char *sfz_why_text(const SF_Explanation *x) {
    switch (x->reason) {
    case SF_COLD:
        return "No previous build";
    case SF_MISSING:
        return "Output missing";
    case SF_PRODUCT_CHANGED:
        return "Output changed";
    case SF_FORCED:
        return "Rebuild required";
    case SF_BLOCKED:
        return "Waiting for";
    case SF_PROVISIONAL:
        return "Needs validation after --fast";
    case SF_ACTION_CHANGED:
        switch (x->coordinate) {
        case SF_COORD_CONTEXT:
            return "Build context changed";
        case SF_COORD_ENVIRONMENT:
            return "Environment changed";
        case SF_COORD_DECLARATION:
            return "Build rule changed";
        case SF_COORD_TOOLCHAIN:
            return "Toolchain changed";
        case SF_COORD_TOOL:
            return "Tool changed";
        case SF_COORD_EXECUTOR:
            return "Executor changed";
        case SF_COORD_ARGV:
            return "Command arguments changed";
        case SF_COORD_SEARCH:
            return "Files in search directories changed";
        case SF_COORD_SCOPE:
            return "Build scope changed";
        case SF_COORD_INPUT:
            return x->has_new ? "Input changed" : "Input missing";
        case SF_COORD_DISCOVERY:
            if (!x->has_new)
                return "Dependency missing";
            return x->path && !strcmp(sf_path_extension(x->path), ".h") ? "Header changed"
                                                                        : "Dependency changed";
        default:
            return "Build inputs or command changed";
        }
    default:
        return sf_reason(x->reason);
    }
}
static void sfz_why_line(sfz_Display *d, const SF_Explanation *x) {
    if (x->reason == SF_BLOCKED)
        d->waiting++;
    if (d->quiet || (x->reason == SF_MATCH && !d->verbose))
        return;
    const char *label = sfz_label(d, x->task, x->path);
    fputs("[sf3] ", stderr);
    sfz_print_target(d, x->task);
    if (!d->verbose) {
        fprintf(stderr, "%s  %s", label, sfz_why_text(x));
        if (x->reason == SF_BLOCKED) {
            fputc(' ', stderr);
            sfz_print_target(d, x->producer);
            fputs(sfz_label(d, x->producer, x->path), stderr);
        } else if (x->path && strcmp(label, x->path) &&
                   (x->coordinate == SF_COORD_INPUT || x->coordinate == SF_COORD_DISCOVERY ||
                    x->coordinate == SF_COORD_TOOL || x->coordinate == SF_COORD_OUTPUT))
            fprintf(stderr, "  %s", x->path);
        fputc('\n', stderr);
        return;
    }
    fprintf(stderr, "%s  %s", label, sf_reason(x->reason));
    if (x->reason == SF_BLOCKED && x->producer != SIZE_MAX) {
        const char *producer = sfz_label(d, x->producer, x->path);
        fputs(" <- ", stderr);
        sfz_print_target(d, x->producer);
        fputs(producer, stderr);
        if (x->root_path && x->root_coordinate != SF_COORD_NONE && strcmp(producer, x->root_path))
            fprintf(stderr, " [%s] %s", sf_coordinate(x->root_coordinate), x->root_path);
    } else if (x->coordinate != SF_COORD_NONE) {
        fprintf(stderr, " [%s]", sf_coordinate(x->coordinate));
        if (x->path && strcmp(label, x->path))
            fprintf(stderr, " %s", x->path);
    }
    fputc('\n', stderr);
}
static void sfz_display(void *user, const SF_Event *e) {
    sfz_Display *d = user;
    static const char *const names[] = {"plan",     "start",      "finish",   "reuse",    "restore",
                                        "accept",   "commit",     "remove",   "error",    "product",
                                        "input",    "discovered", "affected", "possible", "warning",
                                        "dispatch", "ticket",     "explain"};
    const char *name = names[e->kind];
    bool warning = e->kind == SF_EV_ERROR || e->kind == SF_EV_WARNING;
    const char *hint = sfz_hint(d, e);
    /* Advance once per decision, including hidden cache hits. Verify has two passes. */
    bool step = e->total && e->task != SIZE_MAX &&
                (e->kind == SF_EV_START || e->kind == SF_EV_PLAN || e->kind == SF_EV_REUSE ||
                 e->kind == SF_EV_RESTORE);
    if (step)
        d->position = d->position == e->total ? 1 : d->position + 1;
    if (d->json || (d->query && !warning)) {
        FILE *f = d->query && !warning ? stdout : stderr;
        fprintf(f, "{\"schema\":3,\"event\":\"%s\",\"task\":", name);
        if (e->task == SIZE_MAX)
            fputs("null", f);
        else
            fprintf(f, "%zu", e->task);
        sfz_json_target(f, d, "target", e->task);
        fprintf(f, ",\"total\":%zu", e->total);
        if (step)
            fprintf(f, ",\"current\":%zu", d->position);
        fputs(",\"path\":", f);
        sfz_json_string(f, e->path);
        fputs(",\"detail\":", f);
        sfz_json_string(f, e->message);
        if (e->explanation)
            sfz_json_explanation(f, e->explanation, d);
        if (e->diagnostic != SF_DIAG_NONE)
            fprintf(f, ",\"diagnostic\":\"%s\"", sf_diagnostic(e->diagnostic));
        if (hint) {
            fputs(",\"hint\":", f);
            sfz_json_string(f, hint);
        }
        fprintf(f, ",\"code\":%d}\n", e->code);
    } else if (d->why && !warning) {
        if (e->explanation)
            sfz_why_line(d, e->explanation);
    } else if (e->kind == SF_EV_START && !d->quiet && !d->explain && d->project &&
               e->task < d->project->cfg.count) {
        const SF_Task *t = d->project->cfg.tasks + e->task;
        const SF_NativeTarget *owner = d->project->owners ? d->project->owners[e->task] : NULL;
        const char *action = e->task < d->project->custom         ? "TASK"
                             : t->policy.discovery != SF_DEP_NONE ? "CC"
                             : owner && owner->kind == SF_ARCHIVE ? "AR"
                                                                  : "LINK";
        fprintf(stderr, "[sf3] [%zu/%zu] %-4s ", d->position, e->total, action);
        sfz_print_target(d, e->task);
        fprintf(stderr, "%s\n", sfz_label(d, e->task, e->path));
    } else if (warning ||
               (!d->quiet && (d->explain || e->kind == SF_EV_START || e->kind == SF_EV_PLAN ||
                              e->kind == SF_EV_RESTORE || e->kind == SF_EV_REMOVE))) {
        fputs("[sf3] ", stderr);
        if (step)
            fprintf(stderr, "[%zu/%zu] ", d->position, e->total);
        sfz_print_target(d, e->task);
        fputs(name, stderr);
        if (e->diagnostic != SF_DIAG_NONE)
            fprintf(stderr, " [%s]", sf_diagnostic(e->diagnostic));
        if (e->diagnostic == SF_DIAG_DECLARATION && e->task != SIZE_MAX)
            fprintf(stderr, " task %zu", e->task);
        if (e->path)
            fprintf(stderr, " %s", e->path);
        if (e->message)
            fprintf(stderr, " (%s)", e->message);
        if (e->explanation) {
            const SF_Explanation *x = e->explanation;
            if (x->coordinate != SF_COORD_NONE)
                fprintf(stderr, " [%s] %s", sf_coordinate(x->coordinate), x->path);
            if (x->root_task != x->task) {
                fputs(" <- ", stderr);
                sfz_print_target(d, x->root_task);
                fprintf(stderr, "task %zu [%s] %s", x->root_task, sf_coordinate(x->root_coordinate),
                        x->root_path);
            }
        }
        if (e->code && e->kind == SF_EV_FINISH)
            fprintf(stderr, " exit=%d", e->code);
        fputc('\n', stderr);
        if (hint)
            fprintf(stderr, "      %s\n", hint);
    }
}
static int sfz_usage(sfz_Display *display, const char *message, const char *value) {
    char detail[512];
    if (value)
        snprintf(detail, sizeof detail, "%s, got '%.128s'. See --help", message, value);
    else
        snprintf(detail, sizeof detail, "%s. See --help", message);
    const SF_Event e = {.kind = SF_EV_ERROR,
                        .task = SIZE_MAX,
                        .diagnostic = SF_DIAG_DECLARATION,
                        .message = detail,
                        .code = 2};
    sfz_display(display, &e);
    return 2;
}
