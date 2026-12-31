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
static bool sfz_write_db(sfz_Project *built, FILE *out, bool targets) {
    char *cwd = sf_cwd();
    bool ok = cwd != NULL;
    if (ok) {
        if (!targets)
            fputs("[\n", out);
        bool first = true;
        for (size_t i = 0; i < built->cfg.count; i++) {
            const SF_Task *t = built->cfg.tasks + i;
            if (targets) {
                size_t n = t->output ? 1 : t->output_count;
                for (size_t j = 0; j < n; j++) {
                    sfz_json_string(out, t->output ? t->output : t->outputs[j].path);
                    fputc('\n', out);
                }
                continue;
            }
            if (i < built->custom || t->policy.discovery == SF_DEP_NONE)
                continue;
            if (!first)
                fputs(",\n", out);
            first = false;
            fputs("{\"directory\":", out);
            sfz_json_string(out, cwd);
            fputs(",\"file\":", out);
            sfz_json_string(out, t->inputs[0]);
            fputs(",\"output\":", out);
            sfz_json_string(out, t->output);
            fputs(",\"arguments\":[", out);
            size_t n = sfz_len(t->argv) - sfz_len(sfz_dependency_flags(t->policy.toolchain.driver));
            for (size_t j = 0; j < n; j++) {
                if (j)
                    fputc(',', out);
                const char *arg = t->argv[j];
                if (!strcmp(arg, "{out}"))
                    arg = t->output;
                else if (sfz_prefix(t, arg) == 3)
                    arg = sfz_arena_string(&built->storage, "/Fo", t->output);
                sfz_json_string(out, arg);
            }
            fputs("]}", out);
        }
        if (!targets)
            fputs("\n]\n", out);
    }
    free(cwd);
    return ok && !ferror(out);
}
/* Keep a fingerprint outside per-profile state so switching profiles can
   update the database but an unrelated or edited file is never replaced. */
static bool sfz_update_db(sfz_Project *built, const SF_Request *r) {
    const char *path = "compile_commands.json", *stamp = ".sf-v3/compile_commands.digest";
    sfz_Value current;
    if (!sfz_certificate_path(&built->cfg, path) || !sfz_certificate_path(&built->cfg, stamp) ||
        !sfz_product_value(path, SF_FILE, &current))
        return sfz_error(r, SF_DIAG_OWNERSHIP, SIZE_MAX, path, "unsafe compilation database path");
    sf_priv_Stat st;
    if (!sf_mkdirs(".sf-v3") || sfz_product(stamp, &st) == SF_ERROR)
        return sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, stamp,
                         "cannot access compilation database state");
    if (current.present) {
        SF_Digest last;
        FILE *old = sf_priv_read_stream(stamp, &st);
        bool own = old && fread(&last, 1, sizeof last, old) == sizeof last && fgetc(old) == EOF &&
                   !ferror(old) && sfz_equal(last, current.content);
        if (old)
            fclose(old);
        if (!own)
            return sfz_error(r, SF_DIAG_OWNERSHIP, SIZE_MAX, path,
                             "existing compilation database is not managed by this driver or has "
                             "changed. Move it aside first");
    }
    char *tmp = NULL;
    FILE *file = sfz_stage(path, &tmp);
    bool ok = file && sfz_write_db(built, file, false);
    if (file && fclose(file))
        ok = false;
    sfz_Value next;
    if (ok)
        ok = sfz_product_value(tmp, SF_FILE, &next) && next.present;
    if (ok && (!current.present || !sfz_equal(current.content, next.content))) {
        ok = sf_priv_replace(tmp, path);
        if (ok) {
            char *pending = NULL;
            FILE *record = sfz_stage(stamp, &pending);
            ok = record && sfz_publish(record, pending, stamp,
                                       fwrite(&next.content, 1, sizeof next.content, record) ==
                                           sizeof next.content);
        }
    }
    if (tmp)
        sfz_remove(tmp);
    free(tmp);
    return ok ||
           sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, path, "cannot publish compilation database");
}
static bool sfz_cli_targets(sfz_Project *built, SF_Project p, sfz_Front front, SF_Request *r) {
    if (!r->targets)
        return true;
    SF_Arena *a = &built->storage;
    const char **targets = sfz_vector(a, sfz_len(r->targets));
    sfz_Map sources = {0}, products = {0}, aliases = {0};
    bool ok = true;
    size_t skip = front.prefix ? strlen(front.prefix) + 1 : 0;
    for (size_t i = 0; i < built->cfg.count; i++) {
        const SF_Task *t = built->cfg.tasks + i;
        if (i >= built->custom && t->policy.discovery != SF_DEP_NONE) {
            const char *src = t->inputs[0];
            if (!sfz_insert(&sources, src, i))
                sources.v[sfz_slot(&sources, src)].value = SIZE_MAX - 1;
        }
        size_t n = t->output ? 1 : t->output_count;
        for (size_t k = 0; k < n; k++) {
            const char *path = t->output ? t->output : t->outputs[k].path;
            sfz_insert(&products, path + skip, i);
        }
    }
    if (front.native)
        for (size_t i = 0; i < front.native->count; i++)
            if (front.native->targets[i].name)
                sfz_insert(&aliases, front.native->targets[i].name, i);
    for (size_t i = 0; r->targets[i]; i++) {
        const char *s = r->targets[i];
        size_t j = sfz_lookup(&sources, s), alias = sfz_lookup(&aliases, s);
        if (!front.native && !strcmp(s, p.name))
            targets[i] = p.output;
        else if (alias != SIZE_MAX)
            targets[i] = sfz_cli_path(a, front, front.native->targets[alias].output);
        else if (sfz_lookup(&products, s) != SIZE_MAX)
            targets[i] = sfz_cli_path(a, front, s);
        else if (j == SIZE_MAX - 1) {
            sfz_Message message = {0};
            sfz_message_append(&message, "source belongs to multiple targets. Select an object");
            for (size_t k = built->custom; k < built->cfg.count; k++) {
                const SF_Task *t = built->cfg.tasks + k;
                if (t->policy.discovery == SF_DEP_NONE || strcmp(t->inputs[0], s))
                    continue;
                const char *name = sfz_target_name(front.display, k);
                if (name) {
                    sfz_message_append(&message, " [");
                    sfz_message_append(&message, name);
                    sfz_message_append(&message, "]");
                }
                sfz_message_append(&message, " ");
                sfz_message_append(&message, t->output + skip);
            }
            ok = sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, s, message.text);
            free(message.text);
            break;
        } else
            targets[i] = j == SIZE_MAX ? s : built->cfg.tasks[j].output;
    }
    free(sources.v);
    free(products.v);
    free(aliases.v);
    r->targets = targets;
    return ok;
}
static SF_Report sfz_cli_build(SF_Project p, sfz_Front front, SF_Request r, bool database) {
    sfz_Project built = {0};
    SF_Report report = {.result = SF_ERROR};
    if (sfz_cli_load(&built, p, front, &r)) {
        if (sfz_cli_targets(&built, p, front, &r) && (!database || sfz_update_db(&built, &r)))
            report = sf_build(&built.cfg, r);
    }
    sfz_cli_unload(&built, front);
    return report;
}
static const char *sfz_variant(SF_Arena *a, const char *path, const char *suffix) {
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
         "build [build|distributed|plan|rebuild|verify|watch] [options] [targets...]\n"
         "  Targets may be names, products or source paths. Use -- for literal names.\n"
         "build run [executable] [options] [-- arguments...]\n"
         "build init | doctor | test [--list] [-k] [names...] | help <command>\n"
         "build clean|graph|targets|compdb [options]\n"
         "build impact|consumers [options] -- path\n"
         "build provenance [--show-argv] [options] [targets...]\n"
         "build why [options] [targets...]\n"
         "build certify|check-certificate [options] -- FILE.sf3c\n"
         "  Certificate exit 0 valid, 3 stale, 1 error. Trusted producers only.\n"
         "  -jN | -j N | --jobs=N | --jobs N    -k | --keep-going    -q | --quiet\n"
         "  --stats   --explain   --cache   --json (events on stderr)\n"
         "  -v, --verbose    Show expanded commands (may contain secrets)\n"
         "  --compdb         Maintain compile_commands.json on build, rebuild, watch, run or test\n"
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
static int sfz_cli_workers(SF_Arena *a, SF_Distributed *pool, int argc, char **argv,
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
static int sfz_cli_main(int argc, char **argv, SF_Project p, const SF_Native *native,
                        const SF_Builder *builder, SF_Arena *a) {
    bool driver = false;
    bool multi = native || builder;
    static const char *const commands[] = {
        "build",       "plan",      "rebuild",    "verify", "clean",   "graph",
        "impact",      "consumers", "run",        "watch",  "targets", "compdb",
        "distributed", "recover",   "provenance", "why",    "certify", "check-certificate",
        "init",        "doctor",    "test"};
    _Static_assert(SF_COUNT_OF(commands) == SF_COUNT_OF(sfz_topics), "help table mismatch");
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
        CHECK_CMD,
        INIT_CMD,
        DOCTOR_CMD,
        TEST_CMD
    };
    size_t cmd = SF_BUILD, interval = 500, rounds = 0;
    int first = argc;
    const char **operands = sfz_vector(a, (size_t)argc);
    size_t count = 0;
    bool list = false;
    SF_Request r = {0};
    SF_Distributed pool = {0};
    bool confirming = false;
    sfz_Display d = {0};
    /* Usage errors also honor --json after an invalid option, but never after --. */
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++)
        if (!strcmp(argv[i], "--json"))
            d.json = true;
    bool selected = false, stats = false, watchopts = false, database = false;
    const char *profile = "default";
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (!strcmp(s, "--")) {
            first = i + 1;
            break;
        }
        if ((!selected && !strcmp(s, "help")) || !strcmp(s, "--help") || !strcmp(s, "-h")) {
            if (selected || (i + 1 < argc && argv[i + 1][0] != '-')) {
                const char *topic = selected ? commands[cmd] : argv[i + 1];
                for (size_t k = 0; k < SF_COUNT_OF(commands); k++)
                    if (!strcmp(commands[k], topic))
                        return sfz_topic(topic, k);
                return sfz_usage(&d, "unknown help topic", topic);
            }
            sfz_help();
            return 0;
        }
        if (!strcmp(s, "--version") || (!selected && !strcmp(s, "version"))) {
            puts(SF_BUILD_VERSION);
            return 0;
        }
        if (!strcmp(s, "--json"))
            continue;
        else if (!strcmp(s, "--list"))
            list = true;
        else if (!strcmp(s, "--show-argv"))
            d.show_argv = true;
        else if (!strcmp(s, "--stats"))
            stats = true;
        else if (!strcmp(s, "--verbose") || !strcmp(s, "-v"))
            d.verbose = true;
        else if (!strcmp(s, "--compdb"))
            database = true;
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
        else if (!strncmp(s, "--ssh=", 6) && s[6])
            pool.ssh = s + 6;
        else if (!strncmp(s, "--ssh-config=", 13) && s[13])
            pool.ssh_config = s + 13;
        else if (!strncmp(s, "--workspace=", 12) && s[12])
            pool.workspace = s + 12;
        else if (!strncmp(s, "--confirm-stopped=", 18) && s[18])
            confirming = true;
        else if (!strcmp(s, "--confirm-stopped=") || !strcmp(s, "--cc=") ||
                 !strcmp(s, "--toolchain-id=") || !strcmp(s, "--linker=") ||
                 !strcmp(s, "--ssh=") || !strcmp(s, "--ssh-config=") ||
                 !strcmp(s, "--workspace="))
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
            driver = true;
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
            if (s[0] == '-')
                return sfz_unknown_option(&d, s);
            if (!selected) {
                selected = true;
                for (cmd = 0; cmd < SF_COUNT_OF(commands); cmd++)
                    if (!strcmp(s, commands[cmd]))
                        break;
                if (cmd != SF_COUNT_OF(commands))
                    continue;
                const char *alias = p.name ? p.name : p.output ? p.output : "app";
                if (!sfz_known_name(native, builder, s) && strcmp(s, alias) &&
                    (!p.output || strcmp(s, p.output)) && !strpbrk(s, "./"))
                    for (size_t k = 0; k < SF_COUNT_OF(commands); k++)
                        if (sfz_near(s, commands[k]))
                            return sfz_suggest(&d, "command", s, commands[k]);
                cmd = SF_BUILD;
            }
            if (cmd > SF_VERIFY && cmd != RUN_CMD && cmd != WATCH_CMD && cmd != DIST_CMD &&
                cmd != PROVENANCE_CMD && cmd != WHY_CMD && cmd != TEST_CMD)
                return sfz_usage(&d, "unexpected argument for this command", s);
            operands[count++] = s;
        }
    }
    if (list && cmd != TEST_CMD)
        return sfz_usage(&d, "--list requires test", commands[cmd]);
    d.doctor = cmd == DOCTOR_CMD;
    if (cmd <= SF_CONSUMERS)
        r.mode = (SF_Mode)cmd;
    if (r.fast && (cmd == CERTIFY_CMD || cmd == CHECK_CMD))
        return sfz_usage(&d, "certificates require E1, remove --fast", commands[cmd]);
    if (database && cmd != SF_BUILD && cmd != SF_REBUILD && cmd != WATCH_CMD && cmd != RUN_CMD &&
        cmd != TEST_CMD)
        return sfz_usage(&d, "--compdb requires build, rebuild, watch, run or test", commands[cmd]);
    if (r.fast && (cmd == RECOVER_CMD || cmd == TARGETS_CMD || cmd == DB_CMD || cmd == DOCTOR_CMD ||
                   cmd == INIT_CMD))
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
    if (cmd == INIT_CMD &&
        (r.cache || r.shared.directory || r.jobs || r.keep_going || stats ||
         strcmp(profile, "default")))
        return sfz_usage(&d, "init does not accept build options",
                         r.jobs               ? "--jobs"
                         : r.cache            ? "--cache"
                         : r.shared.directory ? "--shared-cache"
                         : r.keep_going       ? "--keep-going"
                         : stats              ? "--stats"
                                              : "--profile");
    if (pool.n && !sfz_nonempty(pool.identity))
        return sfz_usage(&d, "--worker requires a nonempty --executor-id=ID", NULL);
    if (pool.n && (cmd == SF_CLEAN || cmd == DB_CMD || cmd == TARGETS_CMD || cmd == RECOVER_CMD ||
                   cmd == INIT_CMD || cmd == DOCTOR_CMD))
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
    if (d.show_argv && cmd != PROVENANCE_CMD)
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
            cmd != WHY_CMD && cmd != TEST_CMD)
            return sfz_usage(&d, "this command does not accept targets after --", commands[cmd]);
        for (int j = first; j < argc; j++)
            operands[count++] = argv[j];
    }
    operands[count] = NULL;
    if (count && cmd != TEST_CMD && cmd != RUN_CMD)
        r.targets = operands;
    if (cmd == PROVENANCE_CMD || cmd == WHY_CMD) {
        r.mode = SF_PLAN;
        if (cmd == PROVENANCE_CMD) {
            r.provenance = sfz_provenance_json;
            r.provenance_user = &d;
            if (!d.explain)
                d.quiet = true;
        } else {
            d.explain = true;
            d.why = true;
        }
    }
    r.explain = d.explain;
    r.observer = (SF_Observer){sfz_display, &d};
    if (d.verbose) {
        r.command = sfz_command_line;
        r.user = &d;
    }
    if (cmd == INIT_CMD)
        return sfz_init_cli(&r);
    if (multi)
        p.recipe = builder ? builder->recipe : native->recipe;
    if (cmd != DOCTOR_CMD && cmd != RECOVER_CMD) {
        int refreshed = sfz_refresh(&p.recipe, argc, argv, &r, &d);
        if (refreshed >= 0)
            return refreshed;
    }
    SF_Native frozen;
    if (builder) {
        if (!sfz_builder_native(builder, &frozen, a, &r,
                                driver ? p.toolchain.driver : builder->toolchain.driver))
            return 1;
        native = &frozen;
    }
    sfz_Front front = {.native = native, .display = &d};
    if (native) {
        p.tests = native->tests;
        p.test_count = native->test_count;
    }
    if (cmd == TEST_CMD) {
        int error = sfz_select_tests(&p, a, &d, operands, list);
        if (error || list)
            return error;
    }
    if (pool.n) {
        int error = sfz_cli_workers(a, &pool, first, argv, &d);
        if (error)
            return error;
        r.distributed = &pool;
    }
    if (native) {
        int error = sfz_native_options(&front, &p, a, &d, &r, driver, profile);
        if (error)
            return error;
    } else {
        if (!p.output) {
            p.output = sfz_default_output();
            if (!p.name)
                p.name = "app";
        }
        if (!p.name)
            p.name = p.output;
        if (!p.state)
            p.state = sf_arena_join(a, ".sf-v3", p.output);
        if (sfz_profile_flags(a, &d, profile, p.toolchain.driver, &p.flags, &p.link_flags))
            return 2;
        if (strcmp(profile, "default")) {
            char *suffix = sfz_arena_string(a, ".", profile);
            p.output = sfz_variant(a, p.output, suffix);
            p.state = sfz_arena_string(a, p.state, suffix);
        }
    }
    if (cmd == RUN_CMD) {
        if (count > 1)
            return sfz_usage(&d, "run takes one target, put program arguments after --", NULL);
        const char *program = sfz_program(a, front, p, operands[0]);
        if (!program)
            return sfz_usage(
                &d,
                "select one executable with 'build run <target>', put program arguments after --",
                operands[0]);
        p.output = program;
        if (native) {
            operands[0] = program;
            operands[1] = NULL;
            r.targets = operands;
        }
    }
    if (cmd == TEST_CMD && sfz_test_programs(a, front, &p, &r, &d))
        return 2;
    int status = 1;
    if (cmd == DOCTOR_CMD)
        status = sfz_doctor(p, front, &r);
    else if (certificate) {
        bool quiet = d.quiet;
        if (!d.explain)
            d.quiet = true;
        status = sfz_certificate_cli(p, front, r, cmd == CERTIFY_CMD, argv[first], d.json, quiet);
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
    } else if (cmd == DB_CMD || cmd == TARGETS_CMD) {
        sfz_Project built = {0};
        status = !sfz_cli_load(&built, p, front, &r) ||
                 !sfz_write_db(&built, stdout, cmd == TARGETS_CMD) || fflush(stdout);
        if (!status && cmd == TARGETS_CMD && d.verbose && !d.json && !d.quiet) {
            if (!native)
                fprintf(stderr, "[sf3] %s -> %s\n", p.name, p.output);
            for (size_t i = 0; built.owners && i < built.cfg.count; i++)
                if (built.cfg.tasks[i].policy.discovery == SF_DEP_NONE && built.owners[i] &&
                    built.owners[i]->name)
                    fprintf(stderr, "[sf3] %s -> %s\n", built.owners[i]->name,
                            built.cfg.tasks[i].output);
        }
        sfz_cli_unload(&built, front);
    } else {
        if (cmd == WATCH_CMD && !d.json && !d.quiet)
            fprintf(stderr, "[sf3] Watching %s every %zu ms%s\n",
                    multi       ? "project"
                    : p.sources ? p.sources
                                : "src",
                    interval, r.fast ? " [fast]" : "");
        bool was_failed = false;
        for (size_t round = 1;; round++) {
            d.position = 0;
            d.waiting = 0;
            double start = sfz_clock_ms();
            SF_Report report = sfz_cli_build(p, front, r, database);
            double elapsed = sfz_clock_ms() - start;
            status = report.result == SF_ERROR || (cmd == PROVENANCE_CMD && fflush(stdout) != 0);
            bool idle = cmd == WATCH_CMD && !status && !was_failed && report.result == SF_REUSED;
            was_failed = status != 0;
            if (stats) {
                if (d.json)
                    fprintf(stderr,
                            "{\"schema\":3,\"event\":\"stats\",\"fast\":%s,\"started\":%zu,"
                            "\"reused\":%zu,"
                            "\"restored\":%zu,\"failed\":%zu,\"pending\":%zu,\"commits\":%zu,"
                            "\"shared_hits\":%zu,\"shared_misses\":%zu,\"shared_stores\":%zu,"
                            "\"shared_skipped\":%zu,\"local_dispatches\":%zu,"
                            "\"remote_dispatches\":%zu,\"remote_uncertain\":%zu,\"result\":%d,"
                            "\"elapsed_ms\":%.0f}\n",
                            r.fast ? "true" : "false", report.started, report.reused,
                            report.restored, report.failed, report.pending, report.commits,
                            report.shared_hits, report.shared_misses, report.shared_stores,
                            report.shared_skipped, report.local_dispatches,
                            report.remote_dispatches, report.remote_uncertain, report.result,
                            elapsed);
                else {
                    fprintf(
                        stderr,
                        "[sf3] %s%zu started, %zu reused, %zu restored, %zu failed, %zu pending, "
                        "%zu commits, %.0f ms\n",
                        r.fast ? "[fast] " : "", report.started, report.reused, report.restored,
                        report.failed, report.pending, report.commits, elapsed);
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
            } else if (d.why && !d.json && !d.quiet && !status) {
                if (!report.pending)
                    fprintf(stderr, "[sf3] Up to date | %zu reusable\n", report.reused);
                else
                    fprintf(stderr, "[sf3] %zu pending, %zu waiting, %zu reusable\n",
                            report.pending - d.waiting, d.waiting, report.reused);
            } else if (!d.json && !d.quiet && !idle &&
                       (r.mode == SF_BUILD || r.mode == SF_REBUILD || r.mode == SF_VERIFY)) {
                fprintf(stderr, "[sf3] %s%s in %.0f ms | %zu reused, %zu executed, ",
                        r.fast ? "[fast] " : "",
                        status                       ? "Failed"
                        : report.result == SF_REUSED ? "Up to date"
                        : r.mode == SF_VERIFY        ? "Verified"
                                                     : "Built",
                        elapsed, report.reused, report.started);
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
            int refreshed = sfz_refresh(&p.recipe, argc, argv, &r, &d);
            if (refreshed >= 0) {
                status = refreshed;
                break;
            }
        }
        if (!status && cmd == TEST_CMD)
            status = sfz_test_cli(&p, &r, &d);
        if (!status && cmd == RUN_CMD) {
            char **av = sf_priv_zero((size_t)(argc - first) + 2, sizeof *av);
            av[0] = sf_path_join(".", p.output);
            for (int k = first; k < argc; k++)
                av[k - first + 1] = argv[k];
            status = sfz_child(av, &r);
            free(av[0]);
            free(av);
        }
    }
    return status;
}

int sf_project_main(int argc, char **argv, SF_Project p) {
    SF_Arena arena = {0};
    int status = sfz_cli_main(argc, argv, p, NULL, NULL, &arena);
    sf_arena_free(&arena);
    return status;
}
int sf_native_main(int argc, char **argv, const SF_Native *native) {
    if (!native)
        return 2;
    SF_Arena arena = {0};
    int status = sfz_cli_main(argc, argv, (SF_Project){0}, native, NULL, &arena);
    sf_arena_free(&arena);
    return status;
}
int sf_builder_main(int argc, char **argv, SF_Builder *builder) {
    if (!builder)
        return 2;
    SF_Arena arena = {0};
    int status = sfz_cli_main(argc, argv, (SF_Project){0}, NULL, builder, &arena);
    sf_arena_free(&arena);
    sf_builder_free(builder);
    return status;
}
