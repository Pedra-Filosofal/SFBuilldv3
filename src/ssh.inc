/* === 2.5b — SSH command encoding === */
/* Quote every argument independently for the POSIX login shell. */
typedef struct {
    char *v;
    size_t n, cap;
} sfz_Script;
static void sfz_script_add(sfz_Script *s, const char *p, size_t n) {
    if (n >= SIZE_MAX - s->n)
        sf_priv_oom();
    s->v = sf_priv_reserve(s->v, &s->cap, s->n + n + 1, 1, 128);
    memcpy(s->v + s->n, p, n);
    s->n += n;
    s->v[s->n] = 0;
}
static void sfz_script_text(sfz_Script *s, const char *p) {
    sfz_script_add(s, p, strlen(p));
}
static void sfz_script_quote(sfz_Script *s, const char *p) {
    sfz_script_text(s, "'");
    const char *q = p;
    while (*p) {
        if (*p == '\'') {
            sfz_script_add(s, q, (size_t)(p - q));
            sfz_script_text(s, "'\\''");
            q = p + 1;
        }
        p++;
    }
    sfz_script_add(s, q, (size_t)(p - q));
    sfz_script_text(s, "'");
}

static bool sfz_host(const char *s) {
    if (!s || !*s || *s == '-')
        return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
              strchr("._@:-", *s)))
            return false;
    return true;
}
static char *sfz_remote_script(const char *cwd, const char *ticket, char *const *argv,
                               const char *epoch, unsigned mask) {
    sfz_Script s = {0};
    sfz_script_text(&s, "cd ");
    sfz_script_quote(&s, cwd);
    sfz_script_text(&s, " && test -f ");
    sfz_script_quote(&s, ticket);
    sfz_script_text(&s, " || exit 125");
#ifndef _WIN32
    char octal[8];
    snprintf(octal, sizeof octal, "%03o", mask & 0777u);
    sfz_script_text(&s, "; umask ");
    sfz_script_text(&s, octal);
    sfz_script_text(&s, " || exit 125");
#else
    (void)mask;
#endif
    if (epoch) {
        sfz_script_text(&s, "; export SOURCE_DATE_EPOCH=");
        sfz_script_quote(&s, epoch);
    }
    /* Run in a child shell (no task can exit the wrapper via shell builtin).
       The wrapper acknowledges only after reaping the command. */
    sfz_script_text(&s, "; ( exec ");
    for (size_t i = 0; argv[i]; i++) {
        sfz_script_quote(&s, argv[i]);
        sfz_script_text(&s, " ");
    }
    sfz_script_text(&s, "); rc=$?; rm -- ");
    sfz_script_quote(&s, ticket);
    sfz_script_text(&s, " || exit 125; exit \"$rc\"");
    return s.v;
}
