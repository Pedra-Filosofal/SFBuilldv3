/* Dependency spelling is owned once per round, not once per incidence. */
typedef struct {
    sfz_Map index;
    sfz_Arena storage;
} sfz_Dictionary;
static char *sfz_intern(sfz_Dictionary *d, const char *name) {
    if (d->index.cap) {
        const sfz_Entry *slot = d->index.v + sfz_slot(&d->index, name);
        if (slot->key)
            return (char *)slot->key;
    }
    char *p = sfz_arena_string(&d->storage, name, "");
    sfz_insert(&d->index, p, d->index.n);
    return p;
}
static bool sfz_depfile(const char *p, SF_Paths *paths, sfz_Dictionary *dict) {
    /* Depfile grammar: a single sf: rule, escapes and continuation separators. */
    FILE *f = sf_priv_read_stream(p, NULL);
    if (!f)
        return false;
    char hdr[3];
    bool ok = fread(hdr, 1, 3, f) == 3 && !memcmp(hdr, "sf:", 3), end = false, any = false;
    char *word = NULL;
    size_t n = 0, cap = 0;
    int ch;
    while (ok) {
        ch = fgetc(f);
        bool eof = ch == EOF;
        if (ch == '\r') {
            ch = fgetc(f);
            if (ch != '\n') {
                ok = false;
                break;
            }
        }
        if (ch == '\\') {
            ch = fgetc(f);
            if (ch == '\r') {
                ch = fgetc(f);
                if (ch != '\n') {
                    ok = false;
                    break;
                }
            }
            if (ch == '\n')
                ch = '\t';
            else if (ch == ' ' || ch == '#' || ch == ':' || ch == '\\')
                goto literal;
            else {
                /* GCC can emit a literal backslash before a normal byte. */
                if (ch == EOF || ch == '\r' || ungetc(ch, f) == EOF) {
                    ok = false;
                    break;
                }
                ch = '\\';
                goto literal;
            }
        }
        if (eof || ch == ' ' || ch == '\t' || ch == '\n') {
            if (n) {
                any = true;
                word[n] = 0;
                ok = sfz_depname(word) && n <= 65536 && paths->n < SFZ_MAX;
                if (ok)
                    SFZ_PUSH(paths, sfz_intern(dict, word));
                n = 0;
            }
            if (eof)
                break;
            if (ch == '\n')
                end = true;
            continue;
        }
        if (ch == '$') {
            if (fgetc(f) != '$') {
                ok = false;
                break;
            }
        } else if (ch == '#' || !ch) {
            ok = false;
            break;
        }
    literal:
        if (end) {
            ok = false;
            break;
        }
        if (n >= 65536) {
            ok = false;
            break;
        }
        word = sf_priv_reserve(word, &cap, n + 2, 1, 64);
#ifdef _WIN32
        if (ch == '\\')
            ch = '/';
#endif
        word[n++] = (char)ch;
    }
    ok = ok && !ferror(f) && any;
    fclose(f);
    free(word);
    return ok;
}
