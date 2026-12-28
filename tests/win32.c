/* Run in an empty directory on Windows. Compile as a single C11 translation unit. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
static void write_record(const char *name, const char *data) {
    FILE *f = fopen(name, "wb");
    assert(f && fputs(data, f) >= 0 && !fclose(f));
}
int main(void) {
    wchar_t *a = L"A=x", *b = L"A0=y", *c = L"a=z", *drive = L"=C:=path", *d = L"=D:=path";
    assert(sf_priv_env_cmp(&a, &b) < 0 && sf_priv_env_cmp(&a, &c) == 0);
    assert(sf_priv_env_cmp(&drive, &d) < 0);
    wchar_t *nonascii = L"\u00c9=x", *lower = L"\u00e9=y";
    assert(!sf_priv_env_cmp(&nonascii, &lower));
    assert(SetEnvironmentVariableW(L"SFKEY", L"z"));
    assert(SetEnvironmentVariableW(L"SFKEY0", L"a"));
    wchar_t *block = sf_priv_environment_block("100");
    assert(block);
    bool seen = false, checked = false;
    for (wchar_t *s = block; *s; s += wcslen(s) + 1) {
        if (!wcscmp(s, L"SFKEY=z"))
            seen = true;
        if (!wcscmp(s, L"SFKEY0=a")) {
            assert(seen);
            checked = true;
        }
    }
    assert(checked);
    free(block);
    write_record("record", "old");
    sf_priv_Stat st;
    FILE *reader = sf_priv_read_stream("record", &st);
    assert(reader);
    write_record("next", "updated");
    assert(sf_priv_replace("next", "record"));
    FILE *updated = sf_priv_read_stream("record", &st);
    assert(updated && st.st_size == 7 && fgetc(updated) == 'u' && !fclose(updated));
    assert(fgetc(reader) == 'o' && !fclose(reader));
    assert(GetFileAttributesW(L"next") == INVALID_FILE_ATTRIBUTES);
    /* A failed replacement must leave both files in place. */
    write_record("next", "other");
    assert(SetFileAttributesW(L"record", FILE_ATTRIBUTE_READONLY));
    assert(!sf_priv_replace("next", "record"));
    assert(SetFileAttributesW(L"record", FILE_ATTRIBUTE_NORMAL));
    reader = sf_priv_read_stream("record", &st);
    assert(reader && fgetc(reader) == 'u' && !fclose(reader));
    assert(!remove("next"));
    assert(!remove("record"));
    sfz_Arena arena = {0};
    assert(!strcmp(sfz_variant(&arena, "bin/a.b.EXE", ".release"), "bin/a.b.release.EXE"));
    sfz_release_arena(&arena);
    puts("Windows record replacement, environment and profiles OK");
    return 0;
}
