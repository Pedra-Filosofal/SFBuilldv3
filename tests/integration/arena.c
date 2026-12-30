#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static const char *const *flags(SF_Arena *arena) {
    char local[] = "-Wall";
    const char *const *args = SF_ARENA_ARGS(arena, local, "-O2");
    local[1] = 'x';
    return args;
}

static void test_marks(void) {
    SF_Arena a = {0}, other = {0};
    SF_ArenaMark zero = sf_arena_save(&a);
    char *stable = sf_arena_strdup(&a, "stable");
    char *large = sf_arena_alloc(&a, 9000);
    large[8999] = 42;
    SF_ArenaMark outer = sf_arena_save(&a);
    char *tmp = sf_arena_strdup(&a, "first");
    assert(sf_arena_alloc(&a, 10000));
    SF_ArenaMark inner = sf_arena_save(&a);
    assert(sf_arena_alloc(&a, 16000));
    assert(sf_arena_alloc(&a, 1800));
    assert(sf_arena_alloc(&a, 20000));
    assert(!sf_arena_rewind(&other, inner));
    assert(!sf_arena_rewind(&a, outer));
    assert(sf_arena_rewind(&a, inner));
    assert(!sf_arena_rewind(&a, inner));
    assert(a.head == inner.head && a.head->h.next == inner.next && !strcmp(tmp, "first"));
    assert(sf_arena_rewind(&a, outer));
    assert(a.head == outer.head && a.head->h.next == outer.next);
    assert(sf_arena_strdup(&a, "again") == tmp);
    assert(large[8999] == 42 && !strcmp(stable, "stable"));
    assert(sf_arena_rewind(&a, zero) && !a.head);
    SF_ArenaMark stale = sf_arena_save(&a);
    sf_arena_free(&a);
    SF_ArenaMark fresh = sf_arena_save(&a);
    assert(!sf_arena_rewind(&a, stale));
    assert(sf_arena_rewind(&a, fresh));
    sf_arena_free(&a);
}

static void test_command(SF_Arena *arena) {
    SF_Cmd cmd = {.arena = arena};
    sf_cmd_extend(&cmd, NULL);
    sf_cmd_append(&cmd, "cc", "-c", "src/main.c");
    sf_cmd_extend(&cmd, cmd.argv);
    assert(cmd.count == 6 && !strcmp(cmd.argv[5], "src/main.c"));
    for (int i = 0; i < 2048; i++)
        sf_cmd_append(&cmd, "-I", "a b");
    SF_Command process = sf_cmd_command(&cmd);
    assert(cmd.count == 4102 && !process.argv[cmd.count]);
    for (size_t i = 6; i < cmd.count; i += 2)
        assert(!strcmp(cmd.argv[i], "-I") && !strcmp(cmd.argv[i + 1], "a b"));
    sf_cmd_free(&cmd);
    assert(!cmd.count && !cmd.argv && cmd.arena == arena);
    sf_cmd_free(&cmd);
}

int main(void) {
    SF_Arena arena = {0};
    char *source = sf_arena_fmt(&arena, "src.v%d/%s.c", 2, "main.part");
    assert(source && !strcmp(source, "src.v2/main.part.c"));
    assert(!strcmp(sf_arena_parent(&arena, source), "src.v2"));
    assert(!strcmp(sf_arena_parent(&arena, "main.c"), "."));
    assert(!strcmp(sf_arena_stem(&arena, source), "main.part"));
    assert(!strcmp(sf_path_extension(source), ".c"));
    assert(!strcmp(sf_path_extension("src.v2/.config"), ""));
    assert(!strcmp(sf_arena_stem(&arena, ".config"), ".config"));
    assert(!strcmp(sf_arena_replace_ext(&arena, source, ".obj"), "src.v2/main.part.obj"));
    assert(!strcmp(sf_arena_replace_ext(&arena, source, ""), "src.v2/main.part"));
    assert(!strcmp(sf_arena_replace_ext(&arena, "x.y/file", ".o"), "x.y/file.o"));
    assert(!sf_arena_replace_ext(&arena, "x/y", "../bad"));
    assert(!sf_arena_replace_ext(&arena, "x/", ".o"));
    test_marks();
    test_command(NULL);
    test_command(&arena);
    assert(!sf_arena_alloc(&arena, 0));
    assert(!SF_ARRAY(&arena, int, 0));
    assert(!sf_arena_args(&arena, NULL)[0]);
    const char *const *args = flags(&arena);
    char *path = sf_arena_join(&arena, "src/", "/main.c");
    SF_Unit *units = SF_ARRAY(&arena, SF_Unit, 128);
    assert(!((uintptr_t)units % _Alignof(SF_Unit)));
    for (size_t i = 0; i < 128; i++)
        assert(!units[i].source && !units[i].object);
    units[0].source = path;
    for (int i = 0; i < 2000; i++)
        assert(sf_arena_strdup(&arena, "temporary"));
    assert(!strcmp(units[0].source, "src/main.c"));
    assert(!strcmp(args[0], "-Wall") && !strcmp(args[1], "-O2") && !args[2]);
    sf_arena_free(&arena);
    sf_arena_free(&arena);
    assert(!strcmp(sf_arena_strdup(&arena, "reused"), "reused"));
    sf_arena_free(&arena);
    puts("Arena and commands: alignment, copies, nested rewind, growth and reset OK");
    return 0;
}
