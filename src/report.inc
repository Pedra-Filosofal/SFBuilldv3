/* Query output uses JSON Lines. Do not print the environment or, without
   explicit opt-in, command arguments that might carry build secrets. */
typedef struct {
    bool json, explain, quiet, query, why, verbose, doctor, show_argv;
    size_t position, waiting;
    const sfz_Project *project;
} sfz_Display;
static const char *sfz_target_name(const sfz_Display *d, size_t i) {
    const sfz_Project *p = d->project;
    if (!p || i >= p->cfg.count || !p->owners || !p->owners[i])
        return NULL;
    const SF_NativeTarget *t = p->owners[i];
    return t->name ? t->name : t->output;
}
static void sfz_json_target(FILE *f, const sfz_Display *d, const char *key, size_t i) {
    const char *name = sfz_target_name(d, i);
    if (name) {
        fprintf(f, ",\"%s\":", key);
        sfz_json_string(f, name);
    }
}
static const char *sfz_bool(bool value) {
    return value ? "true" : "false";
}
static const char *sfz_truth_json(SF_Truth v) {
    return v == SF_UNKNOWN ? "null" : sfz_bool(v == SF_TRUE);
}
static void sfz_json_digest(FILE *f, const SF_Digest *d) {
    char hex[65];
    if (d)
        sfz_hex(hex, *d);
    sfz_json_string(f, d ? hex : NULL);
}
static void sfz_json_list(FILE *f, const char *const *v, size_t n) {
    fputc('[', f);
    for (size_t i = 0; i < n; i++) {
        if (i)
            fputc(',', f);
        sfz_json_string(f, v[i]);
    }
    fputc(']', f);
}
static void sfz_json_explanation(FILE *f, const SF_Explanation *d, const sfz_Display *display) {
    sfz_json_target(f, display, "producer_target", d->producer);
    sfz_json_target(f, display, "root_target", d->root_task);
    static const char *const projection[] = {"default", "content", "stamp", "exists"};
    fprintf(f, ",\"coordinate\":\"%s\",\"cause_path\":", sf_coordinate(d->coordinate));
    sfz_json_string(f, d->path);
    fputs(",\"producer\":", f);
    if (d->producer == SIZE_MAX)
        fputs("null", f);
    else
        fprintf(f, "%zu", d->producer);
    fputs(",\"projection\":", f);
    sfz_json_string(f, d->coordinate == SF_COORD_INPUT || d->coordinate == SF_COORD_DISCOVERY ||
                               d->coordinate == SF_COORD_PRODUCER
                           ? projection[d->projection]
                           : NULL);
    fprintf(f, ",\"root_task\":%zu,\"root_coordinate\":\"%s\",\"root_path\":", d->root_task,
            sf_coordinate(d->root_coordinate));
    sfz_json_string(f, d->root_path);
    fputs(",\"old_digest\":", f);
    sfz_json_digest(f, d->has_old ? &d->old_digest : NULL);
    fputs(",\"new_digest\":", f);
    sfz_json_digest(f, d->has_new ? &d->new_digest : NULL);
}
static bool sfz_provenance_json(void *user, const SF_Provenance *p) {
    static const char *const sources[] = {"unknown", "local", "ssh", "shared-cache"};
    static const char *const kinds[] = {"file", "program", "tree"};
    static const char *const drivers[] = {"gnu", "msvc", "clang-cl"};
    const SF_Task *t = p->declaration;
    const SF_Evidence *old = p->historical, *now = p->observed;
    printf("{\"schema\":3,\"event\":\"provenance\",\"task\":%zu,\"slot\":%zu,\"path\":", p->task,
           p->slot);
    sfz_json_string(stdout, p->path);
    printf(",\"kind\":\"%s\",\"history\":%s,\"origin\":\"%s\",\"worker\":", kinds[p->kind],
           sfz_bool(old != NULL), sources[p->origin]);
    sfz_json_string(stdout, p->worker);
    printf(",\"provisional\":%s", sfz_bool(p->provisional));
    printf(",\"predicted_current\":%s,\"action_equal\":%s,\"result_equal\":%s,\"reason\":",
           sfz_bool(p->predicted_current), sfz_truth_json(p->action_equal),
           sfz_truth_json(p->result_equal));
    sfz_json_string(stdout, sf_reason(p->explanation->reason));
    const sfz_Display *display = user;
    sfz_json_target(stdout, display, "target", p->task);
    sfz_json_explanation(stdout, p->explanation, display);
    fputs(",\"historical_action\":", stdout);
    sfz_json_digest(stdout, old ? &old->action : NULL);
    fputs(",\"historical_result\":", stdout);
    sfz_json_digest(stdout, old ? &old->product : NULL);
    fputs(",\"current_action\":", stdout);
    sfz_json_digest(stdout, now->complete ? &now->action : NULL);
    fputs(",\"current_result\":", stdout);
    sfz_json_digest(stdout, now->present ? &now->product : NULL);
    fputs(",\"inputs\":", stdout);
    sfz_json_list(stdout, t->inputs, sfz_len(t->inputs));
    fputs(",\"historical_discovered\":", stdout);
    sfz_json_list(stdout, p->discovered, p->discovered_count);
    printf(",\"incidences_current\":%s,\"discovered_current\":", sfz_bool(p->incidences_current));
    sfz_json_list(stdout, p->discovered, p->incidences_current ? p->discovered_count : 0);
    printf(",\"driver\":\"%s\",\"toolchain\":", drivers[t->policy.toolchain.driver]);
    sfz_json_string(stdout, t->policy.toolchain.identity);
    fputs(",\"tool\":", stdout);
    sfz_json_string(stdout, t->argv[0]);
    fputs(",\"tool_digest\":", stdout);
    sfz_json_digest(stdout, &p->tool_digest);
    fputs(",\"argv_digest\":", stdout);
    sfz_json_digest(stdout, &p->argv_digest);
    if (display->show_argv) {
        fputs(",\"argv\":", stdout);
        sfz_json_list(stdout, t->argv, sfz_len(t->argv));
    }
    puts("}");
    return !ferror(stdout);
}
static bool sfz_certificate_path(const SF_Config *cfg, const char *p) {
    if (!sfz_safe_product(cfg, p))
        return false;
    for (size_t i = 0; i < cfg->count; i++) {
        const SF_Task *t = cfg->tasks + i;
        if (t->output && sfz_overlap(p, t->output))
            return false;
        for (size_t j = 0; j < t->output_count; j++)
            if (sfz_overlap(p, t->outputs[j].path))
                return false;
        for (size_t j = 0; t->inputs && t->inputs[j]; j++)
            if (sfz_overlap(p, t->inputs[j]))
                return false;
    }
    return true;
}
