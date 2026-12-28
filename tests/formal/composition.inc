/* Differential observations for Composition.lean. */
static void observe_level(void *user, const SF_Event *e) {
    unsigned *levels = user;
    if (e->kind == SF_EV_AFFECTED || e->kind == SF_EV_POSSIBLE) {
        assert(e->task < 3 && !(levels[e->task]));
        levels[e->task] = e->kind == SF_EV_AFFECTED ? 2 : 1;
    }
}

static unsigned impact_case(unsigned n) {
    Fixture f = {0};
    SF_Task tasks[3] = {0};
    const char *inputs[3][4] = {0}, *targets[4] = {0};
    const char *dep[] = {"tool", "{out}", "{dep}", NULL};
    unsigned nt = 0, levels[3] = {0};
    for (unsigned j = 0; j < 3; j++) {
        unsigned ni = 0;
        for (unsigned i = 0; i < j; i++)
            if (bit(n, i + j - 1))
                inputs[j][ni++] = names[i];
        if (bit(n, 3 + j))
            inputs[j][ni++] = "q";
        bool unknown = bit(n, 6 + j);
        tasks[j] = (SF_Task){.output = names[j],
                             .inputs = inputs[j],
                             .argv = unknown ? dep : cmd,
                             .policy.discovery = unknown ? SF_DEP_GNU : SF_DEP_NONE};
        if (bit(n, 10 + j))
            targets[nt++] = names[j];
    }
    assert(prepare(&f, tasks, 3, targets));
    sfz_add_value(&f.epoch.files, "q", (sfz_Value){.present = true, .hashed = true});
    f.request.mode = bit(n, 9) ? SF_IMPACT : SF_CONSUMERS;
    f.request.query = "q";
    f.request.observer = (SF_Observer){observe_level, levels};
    SF_Execution x = {0};
    sfz_execution_init(&x, &f.ctx, 1);
    assert(sfz_inspect(&f.ctx, &f.epoch, &x));
    sfz_execution_free(&x, 3);
    release(&f);
    return levels[0] + 4 * levels[1] + 16 * levels[2];
}

static unsigned native_case(unsigned n) {
    unsigned flags = n / 27;
    const char *unbounded[] = {"-I.", NULL};
    SF_Unit units[] = {{.source = "u.c",
                        .object = bit(flags, 1) ? "b.o" : "a.o",
                        .flags = bit(flags, 2) ? unbounded : NULL},
                       {.source = "v.c",
                        .object = bit(flags, 1) ? "a.o" : "b.o",
                        .flags = bit(flags, 3) ? unbounded : NULL}};
    const char *libs[] = {"lib.a", "second.a", NULL};
    SF_NativeTarget t = {.kind = (SF_TargetKind)(n / 3 % 3),
                         .cc = "cc",
                         .output = "final",
                         .units = units,
                         .unit_count = 2,
                         .libraries = bit(flags, 0) ? libs : NULL,
                         .flags = bit(flags, 4) ? unbounded : NULL,
                         .toolchain.driver = (SF_Driver)(n % 3),
                         .archive_mode = (SF_ArchiveMode)(n / 9 % 3)};
    SF_Native pr = {.state = "db", .targets = &t, .count = 1};
    sfz_Project p = {0};
    SF_Request r = {0};
    unsigned result = 0;
    if (sfz_native_init(&p, &pr, &r)) {
        sfz_Graph g = {0};
        assert(p.cfg.count == 3 && sfz_declare(&p.cfg, &r, &g));
        const SF_Task *a = p.cfg.tasks, *b = a + 1, *link = b + 1;
        assert(a->policy.discovery == b->policy.discovery && a->policy.discovery != SF_DEP_NONE);
        assert(!strcmp(a->output, units[0].object) && !strcmp(b->output, units[1].object));
        assert(!strcmp(a->inputs[0], "u.c") && !strcmp(b->inputs[0], "v.c"));
        bool ar = t.kind == SF_ARCHIVE && t.toolchain.driver == SF_DRIVER_GNU;
        bool deterministic = ar && !strcmp(link->argv[1], "rcsD");
        assert(!ar || deterministic || !strcmp(link->argv[1], "rcs"));
        result = 1 + 2 * a->policy.always_run + 4 * b->policy.always_run +
                 8 * (a->policy.discovery == SF_DEP_MSVC) +
                 16 * (link->policy.publication == SF_PROGRAM) + 32 * deterministic;
        size_t start =
            t.toolchain.driver != SF_DRIVER_GNU || ar ? 3 : 1 + (t.kind == SF_SHARED_LIBRARY);
        const char *ids[] = {"a.o", "b.o", "lib.a", "second.a"};
        size_t len = sfz_len(link->inputs);
        assert(len <= 4 && sfz_len(link->argv) >= start + len);
        for (size_t i = 0; i < len; i++) {
            unsigned j = 0;
            while (j < 4 && strcmp(link->inputs[i], ids[j]))
                j++;
            assert(j < 4 && !strcmp(link->inputs[i], link->argv[start + i]));
            result += (j + 1) << (6 + 3 * i);
        }
        sfz_graph_free(&g);
    }
    sfz_project_free(&p);
    return result;
}

static unsigned read_byte(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    int v = fgetc(f);
    assert(v != EOF && fgetc(f) == EOF && !fclose(f));
    return (unsigned)v;
}

/* Exercise all alignments around a buffer boundary, including short fields
   inside a valid envelope. The raw reader accepts a wider domain than the writer. */
static unsigned wire_case(unsigned n) {
    static const uint32_t values[] = {0,      1,       255,     256,      65535,       65536,
                                      999999, 1000000, 1000001, 16777216, 2147483648u, 4294967295u};
    uint32_t v = values[n % 12], got = 19;
    size_t count = n / 60;
    FILE *f = fopen("field.bin", "w+b");
    assert(f);
    sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
    unsigned char pad[sizeof w.block] = {0};
    size_t offset = sizeof pad - 4 + n / 12 % 5;
    sfz_write(&w, pad, offset);
    if (count == 4 && v <= 1000000) {
        sfz_write32(&w, v);
    } else {
        unsigned char raw[4];
        for (unsigned i = 0; i < 4; i++) {
            raw[i] = (unsigned char)(v % 256);
            v /= 256;
        }
        sfz_write(&w, raw, count);
    }
    assert(w.total == offset + count && sfz_writer_done(&w));
    assert(!fseek(f, 0, SEEK_SET));
    sfz_Wire r;
    assert(sfz_wire_begin(&r, f, offset + count + 32));
    assert(sfz_take(&r, NULL, offset));
    assert(sfz_get32(&r, &got) == (count == 4));
    assert(r.at == offset + (count == 4 ? 4 : 0));
    assert(sfz_wire_done(&r, true));
    assert(!remove("field.bin"));
    return got;
}

static unsigned products(const SF_Config *cfg) {
    SF_Certificate *proof = NULL;
    assert(sf_certify(cfg, (SF_Request){0}, &proof) == SF_REUSED);
    assert(sf_check_certificate(cfg, (SF_Request){0}, proof) == SF_REUSED);
    sf_certificate_free(proof);
    unsigned a = read_byte("left"), b = read_byte("right"), c = read_byte("result");
    assert(a >= 1 && a <= 2 && b >= 1 && b <= 2 && c >= 1 && c <= 2);
    return a + 4 * b + 16 * c;
}

static unsigned trace_case(unsigned n, const char *self) {
    SF_Task tasks[] = {
        {.output = "left", .inputs = SF_ARGS("x"), .argv = SF_ARGS(self, "parity", "x", "{out}")},
        {.output = "right", .inputs = SF_ARGS("y"), .argv = SF_ARGS(self, "parity", "y", "{out}")},
        {.output = "result",
         .inputs = SF_ARGS("left", "right"),
         .argv = SF_ARGS(self, "join", "left", "right", "{out}")}};
    SF_Config cfg = {.tasks = tasks, .count = 3, .state = "db", .environment = SF_ARGS("PATH")};
    char *base = sf_cwd();
    assert(base);
    char *cache = sf_path_join(base, "cas");
    unsigned x = 1 + n % 3, y = 1 + n / 3 % 2;
    SF_Request req = {
        .jobs = 1 + n / 12, .cache = true, .shared = {.directory = cache, .scope = "trace"}};
    assert(sf_mkdirs("inc") && sf_chdir("inc"));
    put("x", 1);
    put("y", 1);
    SF_Report seed = sf_build(&cfg, req);
    assert(seed.started == 3 && seed.shared_stores == 3 && seed.commits == 1);
    put("x", x);
    put("y", y);
    if (bit(n / 6, 0))
        assert(!remove("left"));
    SF_Report inc = sf_build(&cfg, req);
    assert(inc.result != SF_ERROR && !inc.shared_hits &&
           inc.started + inc.restored + inc.reused == 3);
    unsigned actual = products(&cfg);
    assert(sf_build(&cfg, req).reused == 3);
    /* Change declaration order and parallelism in a cache-free workspace. */
    SF_Task temp = tasks[0];
    tasks[0] = tasks[1];
    tasks[1] = temp;
    assert(sf_chdir(base) && sf_mkdirs("fresh") && sf_chdir("fresh"));
    put("x", x);
    put("y", y);
    SF_Report fresh = sf_build(&cfg, (SF_Request){.jobs = 3 - req.jobs});
    assert(fresh.started == 3 && fresh.commits == 1 && products(&cfg) == actual);
    /* A third workspace must reproduce all three products from receipts alone. */
    assert(sf_chdir(base) && sf_mkdirs("import") && sf_chdir("import"));
    put("x", x);
    put("y", y);
    req.shared.read_only = true;
    req.cache = false;
    SF_Report loaded = sf_build(&cfg, req);
    assert(!loaded.started && loaded.shared_hits == 3 && loaded.commits == 1);
    assert(products(&cfg) == actual);
    assert(sf_chdir(base) && sf_remove_tree("inc") && sf_remove_tree("fresh") &&
           sf_remove_tree("import") && sf_remove_tree("cas"));
    free(cache);
    free(base);
    return actual + 64 * inc.started + 256 * inc.restored;
}
