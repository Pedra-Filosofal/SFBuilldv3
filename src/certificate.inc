/* Certificates use the canonical dictionary codec with a disjoint envelope.
   Checking never loads, installs or publishes the local checkpoint. */
struct SF_Certificate {
    sfz_History claims;
    SF_Digest binding;
};
void sf_certificate_free(SF_Certificate *c) {
    if (c) {
        sfz_history_free(&c->claims);
        free(c);
    }
}
bool sf_certificate_load(const char *path, SF_Certificate **out) {
    if (!out)
        return false;
    *out = NULL;
    if (!sfz_path(path))
        return false;
    SF_Certificate *c = sf_priv_zero(1, sizeof *c);
    if (!sfz_load_records(path, &c->claims, &c->binding)) {
        sf_certificate_free(c);
        return false;
    }
    *out = c;
    return true;
}
bool sf_certificate_save(const SF_Certificate *c, const char *path) {
    if (!c || !sfz_path(path) || !c->claims.count)
        return false;
    sf_priv_Stat st;
    SF_Result k = sfz_product(path, &st);
    if (k == SF_ERROR)
        return false;
    if (k == SF_REUSED) {
        /* Never replace unrelated files, including the build history. */
        SF_Certificate *existing = NULL;
        if (!sf_certificate_load(path, &existing))
            return false;
        sf_certificate_free(existing);
    }
    for (size_t i = 0; i < c->claims.count; i++) {
        const sfz_Record *r = c->claims.rows + i;
        if (sfz_overlap(path, r->path))
            return false;
        for (size_t j = 0; j < r->count; j++)
            if (sfz_overlap(path, r->deps[j]))
                return false;
    }
    return sfz_save_records(path, &c->claims, NULL, 0, &c->binding);
}
static SF_Digest sfz_binding(const SF_Config *cfg, const SF_Request *r) {
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_text(&h, "SFBuild reuse certificate v1");
    sfz_text(&h, cfg->state);
    sfz_num(&h, cfg->count);
    sfz_text(&h, r->shared.scope ? r->shared.scope : "");
    return sfz_end(&h);
}
