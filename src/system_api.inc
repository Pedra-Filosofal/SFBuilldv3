/* Direct argv execution (NULL terminated, no implicit shell). Redirections
   use file paths. A process is an owned, initially zero token; wait/poll
   consumes it on completion. Do not copy a live token or reap it elsewhere.
   Single-threaded recipe API; poll sets done=false while running and leaves
   exit_code unchanged. POSIX signals map to 128+signal. */
typedef struct {
    char *const *argv;
    const char *in, *out, *err;
    bool append_out, append_err, stderr_to_stdout;
} SF_Command;
/* Borrow a completed builder as a process command. */
SF_Command sf_cmd_command(const SF_Cmd *cmd);
typedef struct {
    uintptr_t handle;
} SF_Process;
bool sf_process_start(const SF_Command *, SF_Process *);
bool sf_process_wait(SF_Process *, int *exit_code);
bool sf_process_poll(SF_Process *, bool *done, int *exit_code);
bool sf_run(const SF_Command *);
/* true only on exit 0 */
bool sf_pipeline(const SF_Command *, size_t n);
/* all stages must exit 0 */
/* Build filesystem/context operations. Returned strings and lists are owned
   by the caller (free / sf_paths_free). Paths use '/' on both platforms.
   Use trusted, stable paths without aliases. Recursive mutations require
   relative paths without '.' or '..'; links/reparse points are not followed.
   Copy preserves bytes and POSIX rwx bits, not timestamps/ACLs; extra files
   in a destination tree are retained. Copy returns the usual SF result. */
typedef struct {
    char **v;
    size_t n, cap;
} SF_Paths;
char *sf_path_join(const char *dir, const char *name);
/* lexical, name relative */
char *sf_path_parent(const char *path);
const char *sf_path_name(const char *path);
/* borrowed, final component */
const char *sf_path_extension(const char *path);
/* Borrowed, includes the dot, empty for names without an extension. */
bool sf_mkdirs(const char *path);
SF_Result sf_copy_file(const char *source, const char *destination);
SF_Result sf_copy_tree(const char *source, const char *destination);
bool sf_remove_tree(const char *path);
/* missing is success */
/* Sorted traversal; suffix=NULL means all regular files. Initialize list to
   zero; on failure it remains empty. No links or special files in the tree. */
bool sf_sources(const char *root, const char *suffix, bool recursive, SF_Paths *out);
void sf_paths_free(SF_Paths *paths);
char *sf_cwd(void);
bool sf_chdir(const char *path);
bool sf_env_set(const char *name, const char *value);
/* NULL or "" unsets */
char *sf_find_tool(const char *name);
/* executable path, NULL if not found */
char *sf_find_cc(void);
size_t sf_cpu_count(void);
char *sf_executable_path(const char *fallback_name);
