/* The MSVC adapter consumes the bounded JSON shape emitted for an ordinary
   translation unit. Module outputs need explicit rules and are rejected. */
typedef struct {
    const unsigned char *p, *end;
} sfz_DepJson;
static void sfz_dep_ws(sfz_DepJson *j) {
    while (j->p < j->end && strchr(" \t\r\n", *j->p) && *j->p)
        ++j->p;
}
static bool sfz_dep_char(sfz_DepJson *j, unsigned char ch) {
    sfz_dep_ws(j);
    if (j->p == j->end || *j->p != ch)
        return false;
    ++j->p;
    return true;
}
static int sfz_dep_hex(sfz_DepJson *j) {
    if (j->end - j->p < 4)
        return -1;
    int value = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned char c = *j->p++;
        int digit = c >= '0' && c <= '9'   ? c - '0'
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                           : -1;
        if (digit < 0)
            return -1;
        value = value * 16 + digit;
    }
    return value;
}
static char *sfz_dep_string(sfz_DepJson *j) {
    if (!sfz_dep_char(j, '"'))
        return NULL;
    size_t n = 0, cap = 0;
    char *str = NULL;
    while (j->p < j->end) {
        int c = *j->p++;
        if (n > 65536)
            break;
        if (c == '"') {
            str = sf_priv_reserve(str, &cap, n + 1, 1, 64);
            str[n] = 0;
            return str;
        }
        if (c < 32)
            break;
        if (c >= 128) {
            unsigned width = sfz_utf8_width(j->p - 1, j->end);
            if (!width || width > 65536 - n)
                break;
            str = sf_priv_reserve(str, &cap, n + width + 1, 1, 64);
            memcpy(str + n, j->p - 1, width);
            n += width;
            j->p += width - 1;
            continue;
        }
        bool escaped_unicode = false;
        if (c == '\\') {
            if (j->p == j->end)
                break;
            c = *j->p++;
            if (c == 'u') {
                c = sfz_dep_hex(j);
                if (c >= 0xd800 && c <= 0xdbff) {
                    if (j->end - j->p < 2 || j->p[0] != '\\' || j->p[1] != 'u')
                        break;
                    j->p += 2;
                    int low = sfz_dep_hex(j);
                    if (low < 0xdc00 || low > 0xdfff)
                        break;
                    c = 0x10000 + (c - 0xd800) * 1024 + low - 0xdc00;
                }
                if (c < 32 || (c >= 0xd800 && c <= 0xdfff))
                    break;
                escaped_unicode = true;
            } else if (c != '/' && c != '\\' && c != '"')
                break; /* the schema fields never require control characters */
        }
        if (n >= 65536)
            break;
        str = sf_priv_reserve(str, &cap, n + 5, 1, 64);
        if (!escaped_unicode || c < 128)
            str[n++] = (char)c;
        else {
            if (c < 0x800)
                str[n++] = (char)(0xc0 | (c >> 6));
            else if (c < 0x10000) {
                str[n++] = (char)(0xe0 | (c >> 12));
                str[n++] = (char)(0x80 | ((c >> 6) & 63));
            } else {
                str[n++] = (char)(0xf0 | (c >> 18));
                str[n++] = (char)(0x80 | ((c >> 12) & 63));
                str[n++] = (char)(0x80 | ((c >> 6) & 63));
            }
            str[n++] = (char)(0x80 | (c & 63));
        }
    }
    free(str);
    return NULL;
}
static const char *sfz_dep_workspace_path(char *s, const char *cwd) {
    for (char *p = s; *p; ++p)
        if (*p == '\\')
            *p = '/';
    if (sfz_under(s, cwd) && s[strlen(cwd)] == '/')
        return s + strlen(cwd) + 1;
    while (s[0] == '.' && s[1] == '/')
        s += 2;
    return s;
}
typedef struct {
    const char *cwd, *source;
    SF_Paths *paths;
    sfz_Dictionary *dict;
} sfz_ClDeps;
static bool sfz_cl_add(sfz_ClDeps *d, char *s, bool source) {
    const char *path = sfz_dep_workspace_path(s, d->cwd);
    if (source) {
        if (!d->source)
            return false;
#ifdef _WIN32
        if (_stricmp(d->source, path))
            return false;
        path = d->source;
#else
        if (strcmp(d->source, path))
            return false;
#endif
    }
    if (d->paths->n >= SFZ_MAX || (!sfz_path(path) && !sfz_absolute(path)))
        return false;
    SFZ_PUSH(d->paths, sfz_intern(d->dict, path));
    return true;
}
static bool sfz_msvc_includes(sfz_DepJson *j, sfz_ClDeps *d) {
    if (!sfz_dep_char(j, '['))
        return false;
    if (sfz_dep_char(j, ']'))
        return true;
    do {
        char *s = sfz_dep_string(j);
        bool ok = s && sfz_cl_add(d, s, false);
        free(s);
        if (!ok)
            return false;
    } while (sfz_dep_char(j, ','));
    return sfz_dep_char(j, ']');
}
static bool sfz_msvc_data(sfz_DepJson *j, sfz_ClDeps *d) {
    enum {
        SFZ_CL_SOURCE,
        SFZ_CL_INCLUDES,
        SFZ_CL_PCH,
        SFZ_CL_PROVIDED,
        SFZ_CL_MODULES,
        SFZ_CL_UNITS
    };
    static const char *const fields[] = {
        "Source", "Includes", "PCH", "ProvidedModule", "ImportedModules", "ImportedHeaderUnits"};
    if (!sfz_dep_char(j, '{'))
        return false;
    unsigned seen = 0;
    do {
        char *key = sfz_dep_string(j);
        if (!key)
            return false;
        size_t i = 0, count = sizeof fields / sizeof *fields;
        while (i < count && strcmp(key, fields[i]))
            i++;
        free(key);
        if (i == count || (seen & (1u << i)) || !sfz_dep_char(j, ':'))
            return false;
        seen |= 1u << i;
        if (i == SFZ_CL_INCLUDES) {
            if (!sfz_msvc_includes(j, d))
                return false;
        } else if (i == SFZ_CL_MODULES || i == SFZ_CL_UNITS) {
            if (!sfz_dep_char(j, '[') || !sfz_dep_char(j, ']'))
                return false;
        } else {
            char *s = sfz_dep_string(j);
            bool ok =
                s && (i == SFZ_CL_SOURCE ? sfz_cl_add(d, s, true)
                                         : !*s || (i == SFZ_CL_PCH && sfz_cl_add(d, s, false)));
            free(s);
            if (!ok)
                return false;
        }
    } while (sfz_dep_char(j, ','));
    const unsigned required = (1u << SFZ_CL_SOURCE) | (1u << SFZ_CL_INCLUDES);
    return (seen & required) == required && sfz_dep_char(j, '}');
}
static bool sfz_msvc_read(const char *path, size_t n, const SF_Task *task, const char *mount,
                          SF_Paths *paths, sfz_Dictionary *dict) {
    FILE *f = sf_priv_read_stream(path, NULL);
    if (!f)
        return false;
    unsigned char *bytes = sf_priv_mem(NULL, n);
    bool ok = fread(bytes, 1, n, f) == n && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    sfz_DepJson j = {bytes, bytes + n};
    if (ok && n >= 3 && !memcmp(bytes, "\xef\xbb\xbf", 3))
        j.p += 3;
    char *cwd = mount ? sfz_dup(mount) : sf_cwd();
    sfz_ClDeps deps = {cwd, task->inputs ? task->inputs[0] : NULL, paths, dict};
    bool version = false, data = false;
    ok = ok && cwd && sfz_dep_char(&j, '{');
    if (ok) {
        do {
            char *key = sfz_dep_string(&j);
            ok = key && sfz_dep_char(&j, ':');
            if (ok && !strcmp(key, "Version")) {
                char *s = sfz_dep_string(&j);
                ok = !version && s && (!strcmp(s, "1.0") || !strcmp(s, "1.1") || !strcmp(s, "1.2"));
                version = true;
                free(s);
            } else if (ok && !strcmp(key, "Data")) {
                ok = !data && sfz_msvc_data(&j, &deps);
                data = true;
            } else
                ok = false;
            free(key);
        } while (ok && sfz_dep_char(&j, ','));
    }
    ok = ok && version && data && sfz_dep_char(&j, '}');
    if (ok)
        sfz_dep_ws(&j);
    ok = ok && j.p == j.end;
    free(cwd);
    free(bytes);
    return ok;
}
