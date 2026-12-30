/* Preserve valid UTF-8, escape controls and isolated invalid bytes. */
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
            unsigned n = sfz_utf8_width(p, NULL);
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
