/* One libFuzzer process per format. tests/fuzz/run.py supplies a fresh directory.
   Only fixed filenames are opened. No parsed path is executed or extracted. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

enum Format { GNU, MSVC, HISTORY, CERTIFICATE, HINT, MANIFEST, TREE, INFLIGHT };
static enum Format format;
static const char *expect;
static const char *file;
static char *cache_path;
static FILE *sample;
static SF_Request request;
static sfz_Artifact tree;

static void cleanup(void) {
    fclose(sample);
    free(cache_path);
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    static const char *const names[] = {"gnu",  "msvc",     "history", "certificate",
                                        "hint", "manifest", "tree",    "inflight"};
    const char *target = getenv("SF_FUZZ_TARGET");
    size_t i = 0;
    while (i < SF_COUNT_OF(names) && target && strcmp(target, names[i]))
        i++;
    assert(target && i < SF_COUNT_OF(names));
    format = (enum Format)i;
    expect = getenv("SF_FUZZ_EXPECT");
    request.shared.directory = "cache";
    if (format == HINT || format == MANIFEST) {
        const char *kind = format == HINT ? "sf3-v1/deps" : "sf3-v1/actions";
        assert(sf_mkdirs(format == HINT ? "cache/sf3-v1/deps" : "cache/sf3-v1/actions"));
        cache_path = sfz_store_path(&(SF_Context){.request = &request}, kind, (SF_Digest){0});
        file = cache_path;
    } else if (format == INFLIGHT) {
        assert(sf_mkdirs("state"));
        file = "state/inflight.sf3";
    } else
        file = "sample";
    sample = fopen(file, "wb");
    assert(sample && !atexit(cleanup));
    if (format == TREE) {
        sfz_Tree t = {
            .logical = sf_priv_hash_init(), .content = sf_priv_hash_init(), .bytes = true};
        sfz_tree_node(&t, "out", true, 0700, (SF_Digest){0});
        sfz_tree_node(&t, "out/a", false, 0600, (SF_Digest){0});
        tree.product = sfz_end(&t.logical);
        tree.content = sfz_end(&t.content);
    }
    return 0;
}

static bool dependencies(size_t size) {
    sfz_Dictionary names = {0};
    SF_Paths deps = {0};
    SF_Task task = {.inputs = SF_ARGS("main.c")};
    bool ok = format == GNU ? sfz_depfile(file, &deps, &names)
                            : sfz_msvc_read(file, size, &task, "workspace", &deps, &names);
    if (ok) {
        bool source = false;
        assert(deps.n && deps.n <= 1000000u);
        for (size_t j = 0; j < deps.n; j++) {
            const char *s = deps.v[j];
            assert(sfz_depname(s) && strlen(s) <= 65536);
            assert(sfz_lookup(&names.index, s) != SIZE_MAX);
            source |= !strcmp(s, "main.c");
        }
        assert(format == GNU || source);
    }
    free(deps.v); /* interned strings belong to the dictionary */
    free(names.index.v);
    sf_arena_free(&names.storage);
    return ok;
}

static void same_records(const sfz_History *before, const sfz_History *after) {
    assert(before->count == after->count);
    for (size_t i = 0; i < before->count; i++) {
        const sfz_Record *a = before->rows + i;
        const sfz_Record *b = sfz_previous(after, a->path);
        assert(b && a->kind == b->kind && a->provisional == b->provisional);
        assert(sfz_equal(a->scope, b->scope) && sfz_equal(a->evidence.action, b->evidence.action));
        assert(sfz_equal(a->evidence.product, b->evidence.product) && a->count == b->count);
        for (size_t j = 0; j < a->count; j++)
            assert(!strcmp(a->deps[j], b->deps[j]));
    }
}
static bool records(void) {
    sfz_History h = {0}, copy = {0};
    SF_Certificate *cert = NULL;
    bool ok = format == HISTORY ? sfz_load(file, &h) : sf_certificate_load(file, &cert);
    if (ok) {
        const sfz_History *original = cert ? &cert->claims : &h;
        SF_Digest binding;
        assert(sfz_save_records("copy", original, NULL, 0, cert ? &cert->binding : NULL));
        assert(sfz_load_records("copy", &copy, cert ? &binding : NULL));
        if (cert)
            assert(sfz_equal(cert->binding, binding));
        same_records(original, &copy);
    }
    sfz_history_free(&copy);
    sfz_history_free(&h);
    sf_certificate_free(cert);
    return ok;
}
static bool cache(void) {
    if (format == INFLIGHT) {
        sfz_Claims claims = {0};
        bool ok = sfz_claims_load("state", &claims);
        if (ok) {
            assert(claims.names.n && claims.names.n <= 1000000u);
            for (size_t i = 0; i < claims.names.n; i++) {
                const char *name = claims.names.v[i];
                assert(sfz_path(name));
                if (i)
                    assert(strcmp(claims.names.v[i - 1], name) < 0);
            }
        }
        sfz_claims_free(&claims);
        return ok;
    }
    size_t first[] = {0, 1};
    sfz_Product output = {.path = "out", .kind = SF_FILE};
    sfz_Graph g = {.first = first, .out = &output};
    SF_Context ctx = {.graph = &g, .request = &request};
    SF_Digest key = {0};
    if (format == HINT) {
        SF_Paths deps = {0};
        bool ok = sfz_hint_load(&ctx, 0, key, &deps);
        if (ok)
            assert(deps.n && deps.n <= 1000000u);
        sf_paths_free(&deps);
        return ok;
    }
    if (format == MANIFEST) {
        sfz_Artifact artifact = {0};
        return sfz_manifest_load(&ctx, 0, key, &artifact);
    }
    sfz_Inventory inventory = {0};
    bool ok = sfz_read_inventory(&ctx, 0, file, "out", &tree, &inventory);
    if (ok)
        assert(inventory.n == 2 && !strcmp(inventory.v[1].path, "out/a"));
    sfz_inventory_free(&inventory);
    return ok;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 131072)
        return 0;
    rewind(sample);
    assert(!size || fwrite(data, 1, size, sample) == size);
    /* Corpus records contain the body only. Exercise structural validation
       independently from the negative checksum controls in the seed suite. */
    if (format >= HISTORY) {
        sf_priv_Hash hash = sf_priv_hash_init();
        if (size)
            sf_priv_hash_add(&hash, data, size);
        SF_Digest sum = sfz_end(&hash);
        if (expect && !strcmp(expect, "bad-checksum"))
            sum.bytes[0] ^= 1;
        assert(fwrite(sum.bytes, 1, sizeof sum.bytes, sample) == sizeof sum.bytes);
    }
    /* Reuse the writer across iterations. Readers still open the real file. */
    long end = ftell(sample);
    assert(end >= 0 && !fflush(sample));
#ifdef _WIN32
    assert(!_chsize_s(_fileno(sample), end));
#else
    assert(!ftruncate(fileno(sample), end));
#endif
    bool ok = format <= MSVC ? dependencies(size) : format <= CERTIFICATE ? records() : cache();
    if (expect)
        assert(ok == !strcmp(expect, "accept"));
    return 0;
}
