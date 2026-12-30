/* Optional presentation layer. No command-line state escapes this call. */
typedef struct {
    bool json, explain, quiet, query;
    size_t position;
} sfz_Display;
static void sfz_display(void *user, const SF_Event *e) {
    sfz_Display *d = user;
    static const char *const names[] = {"plan",     "start",      "finish",   "reuse",    "restore",
                                        "accept",   "commit",     "remove",   "error",    "product",
                                        "input",    "discovered", "affected", "possible", "warning",
                                        "dispatch", "ticket",     "explain"};
    const char *name = names[e->kind];
    bool warning = e->kind == SF_EV_ERROR || e->kind == SF_EV_WARNING;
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
        fprintf(f, ",\"total\":%zu", e->total);
        if (step)
            fprintf(f, ",\"current\":%zu", d->position);
        fputs(",\"path\":", f);
        sfz_json_string(f, e->path);
        fputs(",\"detail\":", f);
        sfz_json_string(f, e->message);
        if (e->explanation)
            sfz_json_explanation(f, e->explanation);
        if (e->diagnostic != SF_DIAG_NONE)
            fprintf(f, ",\"diagnostic\":\"%s\"", sf_diagnostic(e->diagnostic));
        fprintf(f, ",\"code\":%d}\n", e->code);
    } else if (warning ||
               (!d->quiet && (d->explain || e->kind == SF_EV_START || e->kind == SF_EV_PLAN ||
                              e->kind == SF_EV_RESTORE || e->kind == SF_EV_REMOVE))) {
        fputs("[sf3] ", stderr);
        if (step)
            fprintf(stderr, "[%zu/%zu] ", d->position, e->total);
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
            if (x->root_task != x->task)
                fprintf(stderr, " <- task %zu [%s] %s", x->root_task,
                        sf_coordinate(x->root_coordinate), x->root_path);
        }
        if (e->code && e->kind == SF_EV_FINISH)
            fprintf(stderr, " exit=%d", e->code);
        fputc('\n', stderr);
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
static bool sfz_positive(const char *s, size_t *out) {
    if (!s || !*s)
        return false;
    size_t n = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        n = n * 10 + (unsigned)(*s - '0');
        if (n > SFZ_MAX)
            return false;
    }
    *out = n;
    return n != 0;
}
static const char **sfz_flags(sfz_Arena *a, const char *const *base, const char *const *extra) {
    const char **v = sfz_vector(a, sfz_len(base) + sfz_len(extra));
    size_t k = 0;
    sfz_append(v, &k, base);
    sfz_append(v, &k, extra);
    return v;
}
static int sfz_compdb(const SF_Project p, const SF_Request *r, bool targets) {
    sfz_Project built = {0};
    bool ok = sfz_project_init(&built, p, r);
    char *cwd = ok ? sf_cwd() : NULL;
    if (!cwd)
        ok = false;
    if (ok) {
        if (!targets)
            puts("[");
        bool first = true;
        for (size_t i = 0; i < built.cfg.count; i++) {
            const SF_Task *t = built.cfg.tasks + i;
            if (targets) {
                sfz_json_string(stdout, t->output);
                putchar('\n');
                continue;
            }
            if (t->policy.discovery == SF_DEP_NONE)
                continue;
            if (!first)
                puts(",");
            first = false;
            fputs("{\"directory\":", stdout);
            sfz_json_string(stdout, cwd);
            fputs(",\"file\":", stdout);
            sfz_json_string(stdout, t->inputs[0]);
            fputs(",\"output\":", stdout);
            sfz_json_string(stdout, t->output);
            fputs(",\"arguments\":[", stdout);
            size_t n =
                sfz_len(t->argv) - (t->policy.discovery == SF_DEP_MSVC
                                        ? 2
                                        : 5); /* omit the adapter's transient depfile flags */
            for (size_t j = 0; j < n; j++) {
                if (j)
                    putchar(',');
                const char *arg = t->argv[j];
                if (!strcmp(arg, "{out}"))
                    arg = t->output;
                else if (sfz_prefix(t, arg) == 3)
                    arg = sfz_arena_string(&built.storage, "/Fo", t->output);
                sfz_json_string(stdout, arg);
            }
            fputs("]}", stdout);
        }
        if (!targets)
            puts("\n]");
    }
    free(cwd);
    sfz_project_free(&built);
    return !ok || ferror(stdout);
}
static const char *sfz_variant(sfz_Arena *a, const char *path, const char *suffix) {
    size_t n = strlen(path);
    if (n >= 4 && path[n - 4] == '.' && (path[n - 3] == 'e' || path[n - 3] == 'E') &&
        (path[n - 2] == 'x' || path[n - 2] == 'X') && (path[n - 1] == 'e' || path[n - 1] == 'E')) {
        char *out = sfz_arena_string(a, path, suffix);
        memcpy(out + n - 4, suffix, strlen(suffix));
        memcpy(out + n - 4 + strlen(suffix), path + n - 4, 5);
        return out;
    }
    return sfz_arena_string(a, path, suffix);
}
static void sfz_help(void) {
    puts("SF Build " SF_BUILD_VERSION "\n"
         "build [build|distributed|plan|rebuild|verify|watch] [options] [-- products...]\n"
         "build run [options] [-- arguments...]\n"
         "build clean|graph|targets|compdb [options]\n"
         "build impact|consumers [options] -- path\n"
         "build provenance [--show-argv] [options] [-- products...]\n"
         "build why [options] [-- products...]\n"
         "build certify|check-certificate [options] -- FILE.sf3c\n"
         "  Certificate exit 0 valid, 3 stale, 1 error. Trusted producers only.\n"
         "  -jN | -j N | --jobs=N | --jobs N    -k | --keep-going    -q | --quiet\n"
         "  --stats   --explain   --cache   --json (events on stderr)\n"
         "  --fast    Development only. Skip E1, no caches, verify or certificates.\n"
         "  --shared-cache=ABSOLUTE_DIR --cache-scope=ID [--cache-read-only]\n"
#ifndef _WIN32
         "  --cache-group    Share new cache entries with a trusted POSIX group\n"
#endif
         "    Trusted writers and location-independent recipes only.\n"
         "  --worker=HOST,SLOTS (repeat, local for this machine) --executor-id=ID\n"
         "  --ssh=PATH --ssh-config=FILE --workspace=REMOTE_POSIX_MOUNT\n"
         "  build recover [--confirm-stopped=EXACT_TICKET_PATH ...]\n"
         "    Only after independently fencing all writes for every ticket.\n"
         "  --driver=gnu|msvc|clang-cl --cc=PATH --linker=PATH --toolchain-id=ID\n"
         "  --profile=default|debug|release|size|sanitize\n"
         "  --interval-ms=N --rounds=N (watch only)");
}
typedef struct {
    const SF_Request *request;
    int argc;
    char **argv;
} sfz_Confirmation;
static bool sfz_cli_stopped(void *user, const char *ticket) {
    sfz_Confirmation *c = user;
    bool confirmed = false;
    for (int i = 1; i < c->argc; i++) {
        const char *s = c->argv[i];
        if (!strncmp(s, "--confirm-stopped=", 18) && !strcmp(s + 18, ticket))
            confirmed = true;
    }
    sfz_emit(c->request, SF_EV_TICKET, SIZE_MAX, ticket, confirmed ? "confirmed" : "pending", 0);
    return confirmed;
}
static int sfz_cli_workers(sfz_Arena *a, SF_Distributed *pool, int argc, char **argv,
                           sfz_Display *d) {
    SF_Worker *ws = sfz_alloc(a, pool->n * sizeof *ws, _Alignof(SF_Worker));
    pool->workers = ws;
    size_t at = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--worker=", 9))
            continue;
        char *host = sfz_arena_string(a, argv[i] + 9, "");
        char *comma = strchr(host, ',');
        if (!comma)
            return sfz_usage(d, "--worker expected HOST,SLOTS", host);
        if (!sfz_positive(comma + 1, &ws[at].slots))
            return sfz_usage(d, "--worker expected 1..1000000 slots", comma + 1);
        *comma = 0;
        if (!sfz_host(host))
            return sfz_usage(d, "--worker expected a valid SSH host or local", host);
        ws[at++].host = strcmp(host, "local") ? host : NULL;
    }
    return 0;
}
int sf_project_main(int argc, char **argv, SF_Project p) {
    static const char *const commands[] = {
        "build",       "plan",      "rebuild",    "verify", "clean",   "graph",
        "impact",      "consumers", "run",        "watch",  "targets", "compdb",
        "distributed", "recover",   "provenance", "why",    "certify", "check-certificate"};
    enum {
        RUN_CMD = 8,
        WATCH_CMD,
        TARGETS_CMD,
        DB_CMD,
        DIST_CMD,
        RECOVER_CMD,
        PROVENANCE_CMD,
        WHY_CMD,
        CERTIFY_CMD,
        CHECK_CMD
    };
    size_t cmd = SF_BUILD, interval = 500, rounds = 0;
    int first = argc;
    SF_Request r = {0};
    SF_Distributed pool = {0};
    bool confirming = false, show_argv = false;
    sfz_Display d = {0};
    /* Usage errors also honor --json after an invalid option, but never after --. */
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++)
        if (!strcmp(argv[i], "--json"))
            d.json = true;
    bool selected = false, stats = false, watchopts = false;
    const char *profile = "default";
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (!strcmp(s, "--")) {
            first = i + 1;
            break;
        }
        if (!strcmp(s, "help") || !strcmp(s, "--help") || !strcmp(s, "-h")) {
            sfz_help();
            return 0;
        }
        if (!strcmp(s, "--version") || !strcmp(s, "version")) {
            puts(SF_BUILD_VERSION);
            return 0;
        }
        if (!strcmp(s, "--json"))
            continue;
        else if (!strcmp(s, "--show-argv"))
            show_argv = true;
        else if (!strcmp(s, "--stats"))
            stats = true;
        else if (!strcmp(s, "--fast"))
            r.fast = true;
        else if (!strcmp(s, "--quiet") || !strcmp(s, "-q"))
            d.quiet = true;
        else if (!strcmp(s, "--explain"))
            d.explain = true;
        else if (!strcmp(s, "--cache"))
            r.cache = true;
        else if (!strncmp(s, "--worker=", 9)) {
            if (++pool.n > 1024)
                return sfz_usage(&d, "--worker accepts at most 1024 workers", NULL);
        } else if (!strncmp(s, "--executor-id=", 14))
            pool.identity = s + 14;
        else if (!strncmp(s, "--ssh=", 6))
            pool.ssh = s + 6;
        else if (!strncmp(s, "--ssh-config=", 13))
            pool.ssh_config = s + 13;
        else if (!strncmp(s, "--workspace=", 12))
            pool.workspace = s + 12;
        else if (!strncmp(s, "--confirm-stopped=", 18) && s[18])
            confirming = true;
        else if (!strcmp(s, "--confirm-stopped=") || !strcmp(s, "--cc=") ||
                 !strcmp(s, "--toolchain-id=") || !strcmp(s, "--linker="))
            return sfz_usage(&d, "expected a nonempty option value", s);
        else if (!strncmp(s, "--cc=", 5) && s[5])
            p.cc = s + 5;
        else if (!strncmp(s, "--linker=", 9) && s[9])
            p.toolchain.linker = s + 9;
        else if (!strncmp(s, "--toolchain-id=", 15) && s[15])
            p.toolchain.identity = s + 15;
        else if (!strncmp(s, "--driver=", 9)) {
            if (!strcmp(s + 9, "gnu"))
                p.toolchain.driver = SF_DRIVER_GNU;
            else if (!strcmp(s + 9, "msvc"))
                p.toolchain.driver = SF_DRIVER_MSVC;
            else if (!strcmp(s + 9, "clang-cl"))
                p.toolchain.driver = SF_DRIVER_CLANG_CL;
            else
                return sfz_usage(&d, "--driver expected gnu, msvc or clang-cl", s + 9);
        } else if (!strncmp(s, "--shared-cache=", 15))
            r.shared.directory = s + 15;
        else if (!strncmp(s, "--cache-scope=", 14))
            r.shared.scope = s + 14;
#ifndef _WIN32
        else if (!strcmp(s, "--cache-group"))
            r.shared.group_access = true;
#endif
        else if (!strcmp(s, "--cache-read-only"))
            r.shared.read_only = true;
        else if (!strcmp(s, "--keep-going") || !strcmp(s, "-k"))
            r.keep_going = true;
        else if (!strncmp(s, "--profile=", 10))
            profile = s + 10;
        else if (!strncmp(s, "--rounds=", 9) || !strncmp(s, "--interval-ms=", 14)) {
            watchopts = true;
            if (s[2] == 'r') {
                if (!sfz_positive(s + 9, &rounds))
                    return sfz_usage(&d, "--rounds expected 1..1000000", s + 9);
            } else if (!sfz_positive(s + 14, &interval))
                return sfz_usage(&d, "--interval-ms expected 1..1000000", s + 14);
        } else if (!strncmp(s, "-j", 2) || !strncmp(s, "--jobs=", 7) || !strcmp(s, "--jobs")) {
            bool separate = !strcmp(s, "-j") || !strcmp(s, "--jobs");
            if (separate && (i + 1 == argc || !strcmp(argv[i + 1], "--")))
                return sfz_usage(&d, "missing value for --jobs (-j), expected 1..1000000", NULL);
            const char *v = separate ? argv[++i] : s + (s[1] == 'j' ? 2 : 7);
            if (!sfz_positive(v, &r.jobs))
                return sfz_usage(&d, "--jobs (-j) expected an integer in 1..1000000", v);
        } else {
            if (s[0] == '-') {
                char option[96];
                snprintf(option, sizeof option, "%.95s", s);
                option[strcspn(option, "=")] = 0;
                return sfz_usage(&d, "unknown option", option);
            }
            if (selected)
                return sfz_usage(
                    &d, "unexpected argument, put targets or program arguments after --", s);
            for (cmd = 0; cmd < sizeof commands / sizeof *commands; cmd++)
                if (!strcmp(s, commands[cmd]))
                    break;
            if (cmd == sizeof commands / sizeof *commands)
                return sfz_usage(&d, "unknown command", s);
            selected = true;
        }
    }
    if (cmd <= SF_CONSUMERS)
        r.mode = (SF_Mode)cmd;
    if (r.fast && (cmd == CERTIFY_CMD || cmd == CHECK_CMD))
        return sfz_usage(&d, "certificates require E1, remove --fast", commands[cmd]);
    if (r.fast && (cmd == RECOVER_CMD || cmd == TARGETS_CMD || cmd == DB_CMD))
        return sfz_usage(&d, "--fast is not supported by this command", commands[cmd]);
    const char *fast_problem = sfz_fast_problem(&r);
    if (fast_problem)
        return sfz_usage(&d, fast_problem, NULL);
    if (r.shared.directory && !sfz_absolute(r.shared.directory))
        return sfz_usage(&d, "--shared-cache expected an absolute canonical directory",
                         r.shared.directory);
    if (r.shared.directory && !sfz_nonempty(r.shared.scope))
        return sfz_usage(&d, "--shared-cache requires a nonempty --cache-scope=ID", NULL);
    if (!r.shared.directory && (r.shared.scope || r.shared.read_only || r.shared.group_access))
        return sfz_usage(&d, "cache options require --shared-cache=ABSOLUTE_DIR",
                         r.shared.scope       ? "--cache-scope"
                         : r.shared.read_only ? "--cache-read-only"
                                              : "--cache-group");
    if (confirming && cmd != RECOVER_CMD)
        return sfz_usage(&d, "--confirm-stopped is only valid with recover", commands[cmd]);
    if (cmd == RECOVER_CMD && (r.cache || r.shared.directory || r.jobs || r.keep_going || stats))
        return sfz_usage(&d, "recover does not accept build options",
                         r.cache              ? "--cache"
                         : r.shared.directory ? "--shared-cache"
                         : r.jobs             ? "--jobs"
                         : r.keep_going       ? "--keep-going"
                                              : "--stats");
    if (pool.n && !sfz_nonempty(pool.identity))
        return sfz_usage(&d, "--worker requires a nonempty --executor-id=ID", NULL);
    if (pool.n && (cmd == SF_CLEAN || cmd == DB_CMD || cmd == TARGETS_CMD || cmd == RECOVER_CMD))
        return sfz_usage(&d, "--worker is not supported by this command", commands[cmd]);
    if (!pool.n &&
        (pool.identity || pool.ssh || pool.ssh_config || pool.workspace || cmd == DIST_CMD))
        return sfz_usage(&d, "expected at least one --worker=HOST,SLOTS for distributed execution",
                         pool.identity     ? "--executor-id"
                         : pool.ssh        ? "--ssh"
                         : pool.ssh_config ? "--ssh-config"
                         : pool.workspace  ? "--workspace"
                                           : "distributed");
    bool certificate = cmd == CERTIFY_CMD || cmd == CHECK_CMD;
    if (show_argv && cmd != PROVENANCE_CMD)
        return sfz_usage(&d, "--show-argv is only valid with provenance", commands[cmd]);
    if (certificate && argc - first != 1)
        return sfz_usage(&d, "certify and check-certificate require exactly one path after --",
                         NULL);
    if (certificate && !sfz_path(argv[first]))
        return sfz_usage(&d, "expected a canonical relative certificate path", argv[first]);
    if (certificate && (stats || r.cache || r.keep_going))
        return sfz_usage(&d, "certificate commands do not accept build options",
                         stats     ? "--stats"
                         : r.cache ? "--cache"
                                   : "--keep-going");
    if (watchopts && cmd != WATCH_CMD)
        return sfz_usage(&d, "--rounds and --interval-ms are only valid with watch", commands[cmd]);
    d.query = cmd >= SF_GRAPH && cmd <= SF_CONSUMERS;
    if (cmd == SF_IMPACT || cmd == SF_CONSUMERS) {
        if (argc - first != 1 || !*argv[first])
            return sfz_usage(&d, "impact and consumers require one nonempty path after --", NULL);
        r.query = argv[first];
    } else if (first < argc && cmd != RUN_CMD && !certificate) {
        if (cmd >= SF_CLEAN && cmd != WATCH_CMD && cmd != DIST_CMD && cmd != PROVENANCE_CMD &&
            cmd != WHY_CMD)
            return sfz_usage(&d, "this command does not accept targets after --", commands[cmd]);
        r.targets = (const char *const *)(argv + first);
    }
    if (cmd == PROVENANCE_CMD || cmd == WHY_CMD) {
        r.mode = SF_PLAN;
        if (cmd == PROVENANCE_CMD) {
            r.provenance = sfz_provenance_json;
            r.provenance_user = &show_argv;
            if (!d.explain)
                d.quiet = true;
        } else
            d.explain = true;
    }
    r.explain = d.explain;
    r.observer = (SF_Observer){sfz_display, &d};
    sfz_Arena a = {0};
    if (pool.n) {
        int error = sfz_cli_workers(&a, &pool, first, argv, &d);
        if (error) {
            sfz_release_arena(&a);
            return error;
        }
        r.distributed = &pool;
    }
    if (!p.output)
        p.output = sfz_default_output();
    if (!p.state)
        p.state = sfz_join(&a, ".sf-v3", p.output);
    bool cl = p.toolchain.driver != SF_DRIVER_GNU;
    if (strcmp(profile, "default")) {
        if (!strcmp(profile, "debug"))
            p.flags = sfz_flags(&a, p.flags, cl ? SF_ARGS("/Od", "/Z7") : SF_ARGS("-O0", "-g"));
        else if (!strcmp(profile, "release"))
            p.flags = sfz_flags(&a, p.flags,
                                cl ? SF_ARGS("/O2", "/DNDEBUG") : SF_ARGS("-O2", "-DNDEBUG"));
        else if (!strcmp(profile, "size"))
            p.flags = sfz_flags(&a, p.flags,
                                cl ? SF_ARGS("/O1", "/DNDEBUG") : SF_ARGS("-Os", "-DNDEBUG"));
        else if (!cl && !strcmp(profile, "sanitize")) {
            p.flags = sfz_flags(
                &a, p.flags,
                SF_ARGS("-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"));
            p.link_flags = sfz_flags(&a, p.link_flags, SF_ARGS("-fsanitize=address,undefined"));
        } else {
            sfz_release_arena(&a);
            if (cl && !strcmp(profile, "sanitize"))
                return sfz_usage(&d, "--profile=sanitize requires --driver=gnu", NULL);
            return sfz_usage(&d, "--profile expected default, debug, release, size or sanitize",
                             profile);
        }
        char *suffix = sfz_arena_string(&a, ".", profile);
        p.output = sfz_variant(&a, p.output, suffix);
        p.state = sfz_arena_string(&a, p.state, suffix);
    }
    int status = 1;
    if (certificate) {
        bool quiet = d.quiet;
        if (!d.explain)
            d.quiet = true;
        status = sfz_certificate_cli(p, r, cmd == CERTIFY_CMD, argv[first], d.json, quiet);
    } else if (cmd == RECOVER_CMD) {
        d.query = true;
        sfz_Confirmation ack = {&r, first, argv};
        SF_Result result = sf_recover_remote(p.state, sfz_cli_stopped, &ack);
        if (result == SF_ERROR)
            sfz_error(&r, SF_DIAG_REMOTE, SIZE_MAX, p.state,
                      "invalid remote guard or recovery failed");
        else
            sfz_emit(&r, SF_EV_FINISH, SIZE_MAX, p.state,
                     result == SF_PENDING  ? "workspace fenced"
                     : result == SF_REUSED ? "no tickets"
                                           : "recovered",
                     0);
        status = result == SF_PENDING ? 3 : result == SF_ERROR ? 1 : 0;
    } else if (cmd == DB_CMD || cmd == TARGETS_CMD)
        status = sfz_compdb(p, &r, cmd == TARGETS_CMD);
    else {
        for (size_t round = 1;; round++) {
            d.position = 0;
            SF_Report report = sf_project(p, r);
            status = report.result == SF_ERROR || (cmd == PROVENANCE_CMD && fflush(stdout) != 0);
            if (stats) {
                if (d.json)
                    fprintf(stderr,
                            "{\"schema\":3,\"event\":\"stats\",\"fast\":%s,\"started\":%zu,"
                            "\"reused\":%zu,"
                            "\"restored\":%zu,\"failed\":%zu,\"pending\":%zu,\"commits\":%zu,"
                            "\"shared_hits\":%zu,\"shared_misses\":%zu,\"shared_stores\":%zu,"
                            "\"shared_skipped\":%zu,\"local_dispatches\":%zu,"
                            "\"remote_dispatches\":%zu,\"remote_uncertain\":%zu,\"result\":%d}\n",
                            r.fast ? "true" : "false", report.started, report.reused,
                            report.restored, report.failed, report.pending, report.commits,
                            report.shared_hits, report.shared_misses, report.shared_stores,
                            report.shared_skipped, report.local_dispatches,
                            report.remote_dispatches, report.remote_uncertain, report.result);
                else {
                    fprintf(
                        stderr,
                        "[sf3] %s%zu started, %zu reused, %zu restored, %zu failed, %zu pending, "
                        "%zu commits\n",
                        r.fast ? "[fast] " : "", report.started, report.reused, report.restored,
                        report.failed, report.pending, report.commits);
                    if (r.distributed || report.remote_dispatches)
                        fprintf(stderr, "[sf3] %zu local, %zu remote, %zu unconfirmed\n",
                                report.local_dispatches, report.remote_dispatches,
                                report.remote_uncertain);
                    if (r.shared.directory)
                        fprintf(
                            stderr,
                            "[sf3] shared cache %zu hits, %zu misses, %zu stores, %zu skipped\n",
                            report.shared_hits, report.shared_misses, report.shared_stores,
                            report.shared_skipped);
                }
            } else if (!d.json && !d.quiet &&
                       (r.mode == SF_BUILD || r.mode == SF_REBUILD || r.mode == SF_VERIFY)) {
                fprintf(stderr, "[sf3] %s%zu reused, %zu executed, ", r.fast ? "[fast] " : "",
                        report.reused, report.started);
                if (report.restored)
                    fprintf(stderr, "%zu restored, ", report.restored);
                if (status && !report.failed)
                    fputs("build failed\n", stderr);
                else
                    fprintf(stderr, "%zu failed\n", report.failed);
            }
            if (cmd != WATCH_CMD || (rounds && round == rounds))
                break;
            sfz_pause((unsigned)interval);
        }
        if (!status && cmd == RUN_CMD) {
            char **av = sf_priv_zero((size_t)(argc - first) + 2, sizeof *av);
            av[0] = sf_path_join(".", p.output);
            for (int k = first; k < argc; k++)
                av[k - first + 1] = argv[k];
            SF_Process child = {0};
            int code;
            bool ok = sf_process_start(&(SF_Command){.argv = av}, &child) &&
                      sf_process_wait(&child, &code);
            status = ok ? code : 1;
            free(av[0]);
            free(av);
        }
    }
    sfz_release_arena(&a);
    return status;
}
