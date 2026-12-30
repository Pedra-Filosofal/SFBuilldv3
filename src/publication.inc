/* Temporary siblings keep rename on the same filesystem. Previous products
   stay available until successful replacement. Backups allow best-effort
   reversal after a later error. This is not a crash journal. */
typedef struct {
    bool installed, repaired;
    char *backup;
    sfz_Inventory *inventory;
} sfz_Undo;
static bool sfz_delete(const char *path, SF_Publication kind) {
    return kind == SF_TREE ? sf_remove_tree(path) : sfz_remove(path);
}
static char *sfz_temp(const char *path, bool keep) {
    char *tmp = NULL;
    FILE *f = sfz_stage(path, &tmp);
    if (!f)
        return NULL;
    if (fclose(f) || (!keep && !sfz_remove(tmp))) {
        sfz_remove(tmp);
        free(tmp);
        return NULL;
    }
    return tmp;
}
static bool sfz_install(const sfz_Product *t, const char *temp, sfz_Undo *u) {
    const char *p = t->path;
    SF_Publication kind = t->kind;
    sf_priv_Stat st;
    SF_Result k = sf_priv_probe(p, &st, false);
    if (k == SF_ERROR)
        return false;
    if (k == SF_REUSED) {
        if (kind == SF_TREE ? !sf_priv_isdir(st.st_mode) : !sf_priv_regular_product(&st))
            return false;
        u->backup = sfz_temp(p, false);
        if (!u->backup)
            return false;
        bool saved = kind == SF_TREE ? sf_priv_replace(p, u->backup)
                                     : sf_copy_file(p, u->backup) == SF_EXECUTED;
        if (!saved) {
            free(u->backup);
            u->backup = NULL;
            return false;
        }
    }
    u->installed = sf_priv_replace(temp, p);
    return u->installed;
}
static bool sfz_settle(const SF_Context *ctx, sfz_Undo *undo, bool accepted) {
    bool ok = true;
    for (size_t k = ctx->cfg->count; k; k--) {
        size_t i = ctx->graph->order[k - 1];
        for (size_t j = ctx->graph->first[i + 1]; j > ctx->graph->first[i]; j--) {
            sfz_Undo *u = undo + j - 1;
            const sfz_Product *t = ctx->graph->out + j - 1;
            SF_Publication kind = t->kind;
            bool done = true;
            if (accepted) {
                if (u->backup)
                    done = sfz_delete(u->backup, kind);
            } else {
                if (u->installed && (!u->backup || kind == SF_TREE))
                    done = sfz_delete(t->path, kind);
                if (u->backup && done) {
                    /* A tree was moved aside. A regular backup is just a copy
                       until the original has actually been replaced. */
                    done = u->installed || kind == SF_TREE ? sf_priv_replace(u->backup, t->path)
                                                           : sfz_remove(u->backup);
                }
            }
            if (!done) {
                sfz_Message message = {0};
                sfz_message_append(&message, "manual recovery required for ");
                sfz_message_append(&message, t->path);
                sfz_emit(ctx->request, SF_EV_WARNING, i, u->backup ? u->backup : t->path,
                         message.text, 0);
                free(message.text);
                ok = false;
            }
            if (u->inventory) {
                sfz_inventory_free(u->inventory);
                free(u->inventory);
            }
            free(u->backup);
        }
    }
    return ok;
}
static void sfz_hex(char hex[65], SF_Digest d) {
    static const char digits[] = "0123456789abcdef";
    for (size_t j = 0; j < 32; j++) {
        hex[2 * j] = digits[d.bytes[j] >> 4];
        hex[2 * j + 1] = digits[d.bytes[j] & 15];
    }
    hex[64] = 0;
}
static char *sfz_blob(const SF_Context *ctx, SF_Digest d) {
    char hex[65];
    sfz_hex(hex, d);
    return sf_path_join(ctx->cache, hex);
}
static bool sfz_restore(const SF_Context *ctx, SF_Digest expected, const char *temp) {
    char *blob = sfz_blob(ctx, expected);
    sfz_Value val;
    bool ok = sf_copy_file(blob, temp) == SF_EXECUTED && sfz_product_value(temp, SF_FILE, &val) &&
              val.present && sfz_equal(val.value, expected);
    if (!ok)
        sfz_remove(temp);
    free(blob);
    return ok;
}
static void sfz_cache_store(const SF_Context *ctx, const sfz_Record *row, size_t i) {
    if (row->kind == SF_TREE)
        return;
    char *blob = sfz_blob(ctx, row->evidence.product);
    if (sf_copy_file(row->path, blob) == SF_ERROR)
        sfz_emit(ctx->request, SF_EV_WARNING, i, blob, "cache copy failed", 0);
    free(blob);
}
