static const char *sfz_default_output(void) {
#ifdef _WIN32
    return "app.exe";
#else
    return "app";
#endif
}
static bool sfz_project_init(sfz_Project *p, SF_Project pr, const SF_Request *r) {
    SF_Arena *a = &p->storage;
    if (!pr.sources)
        pr.sources = "src";
    if (!pr.output)
        pr.output = sfz_default_output();
    if (!pr.state)
        pr.state = sf_arena_join(a, ".sf-v3", pr.output);
    if (!sfz_path(pr.output))
        return sfz_declaration(r, SIZE_MAX, pr.output,
                               "output expected a canonical relative path, got %.120s",
                               sfz_value_text(pr.output));
    if (!sfz_path(pr.sources))
        return sfz_declaration(r, SIZE_MAX, pr.sources,
                               "sources expected a canonical relative path, got %.120s",
                               sfz_value_text(pr.sources));
    if (!sfz_path(pr.state))
        return sfz_declaration(r, SIZE_MAX, pr.state,
                               "state expected a canonical relative path, got %.120s",
                               sfz_value_text(pr.state));
    if (sfz_overlap(pr.sources, pr.output))
        return sfz_declaration(r, SIZE_MAX, pr.output, "output overlaps sources directory %.120s",
                               pr.sources);
    if (sfz_overlap(pr.sources, pr.state))
        return sfz_declaration(r, SIZE_MAX, pr.state, "state overlaps sources directory %.120s",
                               pr.sources);
    SF_NativeTarget target = {.kind = SF_EXECUTABLE,
                              .output = pr.output,
                              .cc = pr.cc,
                              .flags = pr.flags,
                              .libraries = pr.libraries,
                              .link_flags = pr.link_flags,
                              .toolchain = pr.toolchain,
                              .execution = pr.execution};
    SF_Native native = {.state = pr.state,
                        .targets = &target,
                        .count = 1,
                        .roots = SF_ARGS(pr.sources),
                        .includes = pr.includes,
                        .environment = pr.environment};
    if (r->mode != SF_CLEAN) {
        if (!sf_sources(pr.sources, ".c", true, &p->sources))
            return sfz_declaration(r, SIZE_MAX, pr.sources,
                                   "cannot read sources directory, check the path and permissions");
        if (!p->sources.n || p->sources.n >= SFZ_MAX)
            return sfz_declaration(r, SIZE_MAX, pr.sources,
                                   "sources expected 1..%u .c files, got %zu", SFZ_MAX - 1,
                                   p->sources.n);
        target.unit_count = p->sources.n;
        SF_Unit *units = sfz_alloc(a, target.unit_count * sizeof *units, _Alignof(SF_Unit));
        target.units = units;
        const char *objects = sfz_arena_string(a, pr.state, ".obj");
        for (size_t i = 0; i < target.unit_count; i++) {
            const char *s = p->sources.v[i];
            const char *relative = s + strlen(pr.sources) + 1;
            units[i] = (SF_Unit){
                .source = s,
                .object = sfz_arena_string(a, sf_arena_join(a, objects, relative),
                                           pr.toolchain.driver == SF_DRIVER_GNU ? ".o" : ".obj")};
        }
    }
    return sfz_native_init(p, &native, r);
}
SF_Report sf_project(SF_Project project, SF_Request r) {
    sfz_Project p = {0};
    SF_Report report = {.result = SF_ERROR};
    if (sfz_project_init(&p, project, &r))
        report = sf_build(&p.cfg, r);
    sfz_project_free(&p);
    return report;
}
