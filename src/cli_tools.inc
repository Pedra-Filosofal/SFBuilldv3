/* Commands that don't need the task scheduler. */
static bool sfz_create_text(const char *path, const char *text) {
#ifdef _WIN32
    int fd = _open(path, _O_CREAT | _O_EXCL | _O_BINARY | _O_WRONLY, _S_IREAD | _S_IWRITE);
#else
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0666);
#endif
    if (fd < 0)
        return false;
    FILE *f = sf_priv_fdopen(fd, "wb");
    bool ok = false;
    if (f) {
        ok = fputs(text, f) >= 0;
        if (fclose(f))
            ok = false;
    } else
        sf_priv_close(fd);
    if (!ok)
        sfz_remove(path);
    return ok;
}
static int sfz_init_cli(const SF_Request *r) {
    static const char recipe[] =
        "#define SF_BUILD_IMPLEMENTATION\n"
        "#define SF_BUILD_CLI\n"
        "#include \"sf_build_v3.h\"\n\n"
        "int main(int argc, char **argv) {\n"
        "    SF_Test tests[] = {{\"smoke\", SF_ARGS(\"{app}\")}};\n"
        "    SF_Project project = {\n"
        "        .recipe = {.source = \"build.c\", .inputs = SF_ARGS(\"sf_build_v3.h\")},\n"
        "        SF_TESTS(tests)\n"
        "    };\n"
        "    return sf_project_main(argc, argv, project);\n"
        "}\n";
    static const char source[] = "#include <stdio.h>\n\nint main(void) {\n    puts(\"Hello, "
                                 "SFBuild!\");\n    return 0;\n}\n";
    sf_priv_Stat st;
    if (sfz_product("build.c", &st) != SF_PENDING || sfz_product("src/main.c", &st) != SF_PENDING) {
        sfz_error(r, SF_DIAG_OWNERSHIP, SIZE_MAX, NULL,
                  "init needs unused build.c and src/main.c paths");
        return 1;
    }
    if (!sf_mkdirs("src") || !sfz_create_text("build.c", recipe)) {
        sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, "build.c", "cannot create starter recipe");
        return 1;
    }
    if (!sfz_create_text("src/main.c", source)) {
        sfz_remove("build.c");
        sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, "src/main.c", "cannot create starter source");
        return 1;
    }
    if (sfz_product("sf_build_v3.h", &st) != SF_REUSED)
        puts("Copy sf_build_v3.h next to build.c.");
#ifdef _WIN32
    puts("gcc -std=c11 build.c -o build.exe\n.\\build.exe test");
#else
    puts("cc -std=c11 build.c -o build\n./build test");
#endif
    return 0;
}
static bool sfz_doctor_tool(const SF_Request *r, const char *label, const char *name) {
    char *path = sf_find_tool(name);
    if (!path)
        return sfz_error(r, SF_DIAG_OBSERVATION, SIZE_MAX, name, "cannot identify tool");
    printf("%-12s %s\n", label, path);
    free(path);
    return true;
}
static int sfz_doctor(SF_Project p, const SF_Request *r) {
    sfz_Project built = {0};
    printf("SFBuild      %s\nCPU slots    %zu\nState        %s\n", SF_BUILD_VERSION, sf_cpu_count(),
           p.state);
    bool ok = sfz_project_init(&built, p, r);
    if (ok) {
        const SF_Config *cfg = &built.cfg;
        printf("Sources      %zu\nOutput       %s\n", built.sources.n, p.output);
        const char *cc = cfg->tasks[0].argv[0], *ld = cfg->tasks[cfg->count - 1].argv[0];
        ok = sfz_doctor_tool(r, "Compiler", cc);
        if (!strcmp(cc, ld))
            puts("Linker       uses compiler");
        else if (!sfz_doctor_tool(r, "Linker", ld))
            ok = false;
        sfz_Graph g = {0};
        if (!sfz_declare(cfg, r, &g))
            ok = false;
        sfz_graph_free(&g);
        const char *path = sf_arena_join(&built.storage, p.state, "history.sf3");
        const char *guard = sf_arena_join(&built.storage, p.state, "pending");
        sfz_History h = {0};
        if (!sfz_load(path, &h))
            ok = sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, path, "cannot read project history");
        else
            printf("History      %zu products\n", h.count);
        sfz_history_free(&h);
        if (!sfz_fenced(guard))
            ok = sfz_error(r, SF_DIAG_REMOTE, SIZE_MAX, guard, "unconfirmed remote work");
    }
    sfz_project_free(&built);
    return !ok || ferror(stdout);
}
static int sfz_test_cli(const SF_Project *p, const SF_Request *r, sfz_Display *d) {
    int status = 0;
    size_t passed = 0, failed = 0;
    char *app = sf_path_join(".", p->output);
    for (size_t i = 0; i < p->test_count; i++) {
        const SF_Test *t = p->tests + i;
        size_t n = sfz_len(t->argv);
        char **args = sf_priv_zero(n + 1, sizeof *args);
        for (size_t j = 0; j < n; j++)
            args[j] = !strcmp(t->argv[j], "{app}") ? app : (char *)t->argv[j];
        int code = sfz_child(args, r);
        free(args);
        if (d->json) {
            fputs("{\"schema\":3,\"event\":\"test\",\"name\":", stderr);
            sfz_json_string(stderr, t->name);
            fprintf(stderr, ",\"code\":%d}\n", code);
        } else if (!d->quiet || code)
            fprintf(stderr, "[sf3] %s %s (exit %d)\n", code ? "FAIL" : "PASS", t->name, code);
        if (code) {
            failed++;
            if (!status)
                status = code;
            if (!r->keep_going)
                break;
        } else
            passed++;
    }
    if (!d->json && !d->quiet)
        fprintf(stderr, "[sf3] %zu passed, %zu failed, %zu skipped\n", passed, failed,
                p->test_count - passed - failed);
    free(app);
    return status;
}

static const char *const sfz_topics[] = {
    "[--fast] [--jobs N] [--compdb] [targets...]\nBuild all products or selected targets and "
    "their prerequisites.",
    "[--fast] [targets...]\nPredict pending work without running tasks. Use why for causes.",
    "[--fast] [targets...]\nForce selected tasks, preserving prior products on ordinary "
    "command failures.",
    "[targets...]\nBuild twice under one lock and compare results. Requires normal validation.",
    "[--profile=NAME]\nRemove tracked outputs after checking the complete inventory.",
    "\nList products, inputs and discovered edges as JSON Lines.",
    "-- path\nShow products affected by a change to path.",
    "-- path\nList consumers of a given input.",
    "[--fast] [--compdb] [-- arguments...]\nBuild and run the program, forwarding arguments and "
    "exit status.",
    "[--fast] [--interval-ms=N] [--rounds=N] [targets...]\nPoll for changes. Default interval "
    "is 500 ms. Idle rounds are silent.",
    "\nPrint all product paths as JSON strings. Pass one after -- to select it.",
    "\nPrint a compilation database to stdout. Use build --compdb to maintain "
    "compile_commands.json.",
    "--worker=HOST,SLOTS --executor-id=ID\nUse a trusted pool in a shared workspace. Repeat "
    "--worker for each host.",
    "[--confirm-stopped=EXACT_TICKET_PATH]\nInspect remote tickets. Confirm only after all remote "
    "writes have stopped.",
    "[--show-argv] [targets...]\nPrint provenance as JSON Lines. Arguments may contain "
    "secrets.",
    "[--fast] [--verbose] [targets...]\nExplain why tasks are pending. Use --verbose for "
    "matches or --json for structured causes.",
    "-- FILE.sf3c\nIssue a full-graph certificate. Exit 3 means pending. Run a normal build first.",
    "-- FILE.sf3c\nValidate a trusted certificate against this workspace. Exit 3 means stale.",
    "\nCreate build.c and src/main.c without replacing existing files. Place sf_build_v3.h next to "
    "build.c.",
    "[--driver=gnu|msvc|clang-cl] [--cc=PATH]\nCheck source discovery, tool paths, graph, history "
    "and remote tickets without building.",
    "[--list] [-k] [--fast] [names...]\nList tests or build and run selected tests in declaration "
    "order. Use -k to continue after failure."};
static int sfz_topic(const char *topic, size_t k) {
    if (k == SF_BUILD)
        printf("build %s\n", sfz_topics[k]);
    else
        printf("build %s %s\n", topic, sfz_topics[k]);
    return 0;
}
/* One insertion, deletion, replacement or adjacent transposition. */
static bool sfz_near(const char *text, const char *known) {
    size_t len = strlen(text), n = strlen(known), j = 0;
    if (!len || len > n + 1 || n > len + 1)
        return false;
    while (j < len && text[j] == known[j])
        j++;
    if (j == n && j == len)
        return false;
    return !strcmp(text + j + (len >= n), known + j + (n >= len)) ||
           (len == n && j + 1 < n && text[j] == known[j + 1] && text[j + 1] == known[j] &&
            !strcmp(text + j + 2, known + j + 2));
}
static int sfz_suggest(sfz_Display *d, const char *kind, const char *text, const char *known) {
    char message[320];
    snprintf(message, sizeof message, "unknown %s '%.96s'. Try '%.128s'", kind, text, known);
    return sfz_usage(d, message, NULL);
}
static int sfz_unknown_option(sfz_Display *d, const char *arg) {
    static const char *const options[] = {"--help",
                                          "--version",
                                          "--json",
                                          "--stats",
                                          "--verbose",
                                          "--quiet",
                                          "--explain",
                                          "--fast",
                                          "--compdb",
                                          "--cache",
                                          "--shared-cache",
                                          "--cache-scope",
                                          "--cache-read-only",
#ifndef _WIN32
                                          "--cache-group",
#endif
                                          "--show-argv",
                                          "--keep-going",
                                          "--jobs",
                                          "--profile",
                                          "--cc",
                                          "--linker",
                                          "--driver",
                                          "--toolchain-id",
                                          "--worker",
                                          "--executor-id",
                                          "--ssh",
                                          "--ssh-config",
                                          "--workspace",
                                          "--confirm-stopped",
                                          "--rounds",
                                          "--interval-ms",
                                          "--list"};
    char option[96];
    snprintf(option, sizeof option, "%.95s", arg);
    option[strcspn(option, "=")] = 0;
    for (size_t i = 0; i < SF_COUNT_OF(options); i++)
        if (sfz_near(option, options[i]))
            return sfz_suggest(d, "option", option, options[i]);
    return sfz_usage(d, "unknown option", option);
}
static int sfz_select_tests(SF_Project *p, SF_Arena *arena, sfz_Display *d,
                            const char *const *names, bool list) {
    if (!p->tests || !p->test_count)
        return sfz_usage(d, "test requires SF_Project.tests, declare SF_Test entries with SF_TESTS",
                         NULL);
    sfz_Map index = {0};
    int status = 0;
    for (size_t i = 0; i < p->test_count; i++) {
        const SF_Test *t = p->tests + i;
        if (!sfz_nonempty(t->name) || !t->argv || !sfz_nonempty(t->argv[0])) {
            status = sfz_usage(d, "each SF_Test needs a name and a nonempty command", NULL);
            goto done;
        }
        if (!sfz_insert(&index, t->name, i)) {
            status = sfz_usage(d, "duplicate test name", t->name);
            goto done;
        }
    }
    if (names[0]) {
        bool *selected = SF_ARRAY(arena, bool, p->test_count);
        for (size_t j = 0; names[j]; j++) {
            size_t i = sfz_lookup(&index, names[j]);
            if (i == SIZE_MAX) {
                for (size_t k = 0; k < p->test_count; k++)
                    if (sfz_near(names[j], p->tests[k].name)) {
                        status = sfz_suggest(d, "test", names[j], p->tests[k].name);
                        goto done;
                    }
                status = sfz_usage(d, "unknown test, use 'build test --list'", names[j]);
                goto done;
            }
            selected[i] = true;
        }
        SF_Test *subset = SF_ARRAY(arena, SF_Test, p->test_count);
        size_t n = 0;
        for (size_t i = 0; i < p->test_count; i++)
            if (selected[i])
                subset[n++] = p->tests[i];
        p->tests = subset;
        p->test_count = n;
    }
    if (list) {
        for (size_t i = 0; i < p->test_count; i++) {
            if (d->json)
                sfz_json_string(stdout, p->tests[i].name);
            else
                fputs(p->tests[i].name, stdout);
            fputc('\n', stdout);
        }
        status = fflush(stdout) != 0;
    }
done:
    free(index.v);
    return status;
}
