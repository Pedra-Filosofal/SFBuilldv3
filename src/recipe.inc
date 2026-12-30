/* Optional CLI driver refresh. Only an explicitly declared recipe may
   replace its own executable in the current trusted project directory. */
static int sfz_child(char **args, const SF_Request *r) {
    if (r->command)
        r->command(r->user, SIZE_MAX, (const char *const *)args);
    SF_Process child = {0};
    int code;
    if (sf_process_start(&(SF_Command){.argv = args}, &child) && sf_process_wait(&child, &code))
        return code;
    sfz_error(r, SF_DIAG_PROCESS, SIZE_MAX, args[0], "cannot start or wait for command");
    return 1;
}
static bool sfz_later(struct timespec a, struct timespec b) {
    return a.tv_sec > b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec > b.tv_nsec);
}
static SF_Result sfz_recipe_state(const SF_Recipe *recipe, const sf_priv_Stat *image,
                                  SF_Digest *identity, const SF_Request *r) {
    sf_priv_Hash hash = sf_priv_hash_init();
    struct timespec compiled = sf_priv_mtime(image);
    bool dirty = false;
    const char *path = recipe->source;
    for (size_t i = 0; path; i++) {
        sf_priv_Stat st;
        if (!*path || sf_priv_lstat(path, &st) || !sf_priv_isreg(st.st_mode)) {
            sfz_error(r, SF_DIAG_OBSERVATION, SIZE_MAX, path,
                      "missing recipe input, check SF_Project.recipe");
            return SF_ERROR;
        }
        sfz_stat_hash(&hash, &st);
        /* Copying or restoring a file can preserve its old modification time. */
        if (sfz_later(sf_priv_mtime(&st), compiled) || sfz_later(sf_priv_ctime(&st), compiled))
            dirty = true;
        path = recipe->inputs ? recipe->inputs[i] : NULL;
    }
    *identity = sfz_end(&hash);
    return dirty ? SF_PENDING : SF_REUSED;
}
static bool sfz_compile_recipe(const SF_Recipe *recipe, const char *image, const char *leaf,
                               SF_Digest before, const SF_Request *r) {
    char *temp = sfz_stage_product(&(sfz_Product){.path = leaf, .kind = SF_PROGRAM});
    bool cl = recipe->driver != SF_DRIVER_GNU;
    char *found = !cl && !recipe->compiler ? sf_find_cc() : NULL;
    const char *cc = recipe->compiler ? recipe->compiler
                     : cl             ? (recipe->driver == SF_DRIVER_MSVC ? "cl" : "clang-cl")
                                      : found;
    SF_Arena a = {0};
    SF_Cmd args = {.arena = &a};
    char *obj = NULL;
    bool ok = temp && sfz_nonempty(cc);
    if (ok) {
        sf_cmd_append(&args, cc);
        if (cl)
            sf_cmd_append(&args, "/nologo");
        sf_cmd_append(&args, cl ? "/std:c11" : "-std=c11");
        sf_cmd_extend(&args, recipe->flags);
        sf_cmd_append(&args, recipe->source);
        if (cl) {
            obj = sfz_arena_string(&a, temp, ".obj");
            sf_priv_Stat st;
            ok = sfz_product(obj, &st) == SF_PENDING;
            sf_cmd_append(&args, sfz_arena_string(&a, "/Fo", obj),
                          sfz_arena_string(&a, "/Fe", temp));
        } else
            sf_cmd_append(&args, "-o", temp);
        if (ok) {
            ok = sfz_child((char **)args.argv, r) == 0;
            if (obj)
                sfz_remove(obj);
        }
    }
    sf_priv_Stat stage;
    SF_Digest after;
    if (ok)
        ok = sfz_product(temp, &stage) == SF_REUSED && stage.st_size > 0 &&
             sfz_recipe_state(recipe, &stage, &after, r) == SF_REUSED && sfz_equal(before, after);
#ifndef _WIN32
    if (ok)
        ok = access(temp, X_OK) == 0;
#endif
    if (ok) {
#ifdef _WIN32
        /* A running PE image can be renamed but Windows can refuse to
           replace it. Keep one previous driver per name in private state. */
        const char *dir = ".sf-v3/recipe-backup";
        char *backup = sf_arena_join(&a, dir, leaf);
        sf_priv_Stat prior;
        ok = sf_mkdirs(dir) && sfz_product(backup, &prior) != SF_ERROR &&
             sf_priv_replace(image, backup);
        if (ok && !sf_priv_win_move(temp, image, 0)) {
            if (!sf_priv_win_move(backup, image, 0))
                sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, backup,
                          "restore the previous driver from this backup");
            ok = false;
        }
#else
        ok = sf_priv_replace(temp, image);
#endif
    }
    if (!ok) {
        if (temp)
            sfz_remove(temp);
        sfz_error(
            r, SF_DIAG_PROCESS, SIZE_MAX, recipe->source,
            "recipe refresh failed, check compiler flags, file permissions and input timestamps");
    }
    free(found);
    free(temp);
    sf_arena_free(&a);
    return ok;
}
/* -1 continues the current invocation. A refreshed driver owns the command. */
static int sfz_refresh(const SF_Recipe *recipe, int argc, char **argv, const SF_Request *r,
                       sfz_Display *d) {
    if (!recipe->source)
        return -1;
    char *image = sf_executable_path(argv[0]);
    const char *leaf = image ? sf_path_name(image) : NULL;
#ifdef _WIN32
    if (image && strrchr(image, '\\'))
        leaf = strrchr(image, '\\') + 1;
#endif
    sf_priv_Stat self, local;
    SF_Digest stamp;
    int result = 1, lock = -1;
    if (!leaf || sf_priv_product_probe(image, &self) != SF_REUSED ||
        sf_priv_product_probe(leaf, &local) != SF_REUSED || self.st_dev != local.st_dev ||
        self.st_ino != local.st_ino) {
        sfz_error(r, SF_DIAG_OWNERSHIP, SIZE_MAX, argv[0],
                  "run the self-building recipe from its own directory");
        goto done;
    }
    SF_Result state = sfz_recipe_state(recipe, &self, &stamp, r);
    if (state != SF_PENDING) {
        result = state == SF_REUSED ? -1 : 1;
        goto done;
    }
    if (!sf_mkdirs(".sf-v3") || (lock = sf_priv_lock(".sf-v3/recipe.lock", false, false)) < 0 ||
        sf_priv_product_probe(leaf, &local) != SF_REUSED) {
        sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, leaf, "cannot lock recipe for refresh");
        goto done;
    }
    state = sfz_recipe_state(recipe, &local, &stamp, r);
    if (state == SF_ERROR)
        goto done;
    if (state == SF_PENDING) {
        if (!d->quiet && !d->json)
            fprintf(stderr, "[sf3] RECIPE %s\n", recipe->source);
        if (!sfz_compile_recipe(recipe, image, leaf, stamp, r))
            goto done;
    }
    sf_priv_close(lock);
    lock = -1;
    char **args = sf_priv_zero((size_t)argc + 1, sizeof *args);
    args[0] = image;
    for (int i = 1; i < argc; i++)
        args[i] = argv[i];
#ifndef _WIN32
    execv(image, args);
    sfz_error(r, SF_DIAG_PROCESS, SIZE_MAX, image, "cannot restart updated driver");
#else
    result = sfz_child(args, r);
#endif
    free(args);
done:
    if (lock >= 0)
        sf_priv_close(lock);
    free(image);
    return result;
}
