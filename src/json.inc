/* Preserve valid UTF-8, escape controls and isolated invalid bytes. */
static unsigned sfz_utf8_width(const unsigned char *p) {
    unsigned c = *p, n = c >= 0xc2 && c <= 0xdf   ? 2
                         : c >= 0xe0 && c <= 0xef ? 3
                         : c >= 0xf0 && c <= 0xf4 ? 4
                                                  : 0;
    if (!n)
        return 0;
    for (unsigned i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80)
            return 0;
    if ((c == 0xe0 && p[1] < 0xa0) || (c == 0xed && p[1] >= 0xa0) || (c == 0xf0 && p[1] < 0x90) ||
        (c == 0xf4 && p[1] >= 0x90))
        return 0;
    return n;
}
static void sfz_json_string(FILE *f, const char *s) {
    if (!s) {
        fputs("null", f);
        return;
    }
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
            fputc(*p, f);
        } else if (*p < 32 || *p == 127)
            fprintf(f, "\\u%04x", (unsigned)*p);
        else if (*p >= 128) {
            unsigned n = sfz_utf8_width(p);
            if (n) {
                fwrite(p, 1, n, f);
                p += n - 1;
            } else
                fprintf(f, "\\u%04x", (unsigned)*p);
        } else
            fputc(*p, f);
    }
    fputc('"', f);
}
