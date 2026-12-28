static bool sfz_hash_environment(sf_priv_Hash *hash, const char *epoch_default) {
#ifdef _WIN32
    wchar_t *block = GetEnvironmentStringsW();
    if (!block)
        return false;
    bool ok = true;
    for (const wchar_t *item = block; ok && *item; item += wcslen(item) + 1) {
        /* Entries starting with '=' are Win32 per-drive working directories. */
        char *text = sf_priv_utf8(item);
        ok = text != NULL;
        if (ok)
            sfz_text(hash, text);
        free(text);
    }
    if (ok && epoch_default) {
        char entry[64];
        snprintf(entry, sizeof entry, "SOURCE_DATE_EPOCH=%s", epoch_default);
        sfz_text(hash, entry);
    }
    FreeEnvironmentStringsW(block);
    return ok;
#else
    for (char **e = sf_priv_environment(); e && *e; e++)
        sfz_text(hash, *e);
    if (epoch_default) {
        char entry[64];
        snprintf(entry, sizeof entry, "SOURCE_DATE_EPOCH=%s", epoch_default);
        sfz_text(hash, entry);
    }
    return true;
#endif
}
