/* git.c : git status badges for the folder a tab shows. Runs `git status`
 * asynchronously, never blocks, and only when the folder is inside a work tree. */
#include "fm.h"

#include <string.h>

typedef enum
{
    R_NONE = 0,
    R_IGNORED,
    R_UNTRACKED,
    R_STAGED,
    R_MODIFIED,
    R_CONFLICT
} Rank;

struct FmGit
{
    FmGitFunc changed;
    gpointer data;
    GCancellable *cancel;
    GHashTable *files; /* abs path -> rank (also dirs, aggregated) */
    GHashTable *letters; /* abs path -> letter (files only) */
    char *branch;
    char *top;
    guint n_changed;
};

FmGit *fm_git_new(FmGitFunc changed, gpointer data)
{
    FmGit *g = g_new0(FmGit, 1);

    g->changed = changed;
    g->data = data;
    g->files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g->letters = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    return g;
}

static void clear(FmGit *g)
{
    g_hash_table_remove_all(g->files);
    g_hash_table_remove_all(g->letters);
    g_clear_pointer(&g->branch, g_free);
    g_clear_pointer(&g->top, g_free);
    g->n_changed = 0;
}

void fm_git_free(FmGit *g)
{
    fm_cells_drop_git(g);
    if (g->cancel != NULL)
    {
        g_cancellable_cancel(g->cancel);
        g_object_unref(g->cancel);
    }
    clear(g);
    g_hash_table_unref(g->files);
    g_hash_table_unref(g->letters);
    g_free(g);
}

static void raise_rank(FmGit *g, const char *abs, Rank r)
{
    gpointer cur = NULL;

    if (!g_hash_table_lookup_extended(g->files, abs, NULL, &cur) || GPOINTER_TO_INT(cur) < (int)r)
    {
        g_hash_table_insert(g->files, g_strdup(abs), GINT_TO_POINTER((int)r));
    }
}

static void add_entry(FmGit *g, char x, char y, const char *rel)
{
    Rank r;
    char letter;
    char *path = g_strdup(rel);
    size_t n = strlen(path);

    while (n > 1 && path[n - 1] == '/')
    {
        path[--n] = '\0';
    }
    if (x == 'U' || y == 'U' || (x == 'A' && y == 'A') || (x == 'D' && y == 'D'))
    {
        r = R_CONFLICT;
        letter = '!';
    }
    else if (x == '?')
    {
        r = R_UNTRACKED;
        letter = 'U';
    }
    else if (x == '!')
    {
        r = R_IGNORED;
        letter = 'I';
    }
    else if (y != ' ')
    {
        r = R_MODIFIED;
        letter = y == 'D' ? 'D' : 'M';
    }
    else
    {
        r = R_STAGED;
        letter = x == 'A' ? 'A' : (x == 'D' ? 'D' : (x == 'R' ? 'R' : 'M'));
    }
    char *abs = g_build_filename(g->top, path, NULL);

    gpointer cur = NULL;

    if (!g_hash_table_lookup_extended(g->files, abs, NULL, &cur) || GPOINTER_TO_INT(cur) <= (int)r)
    {
        g_hash_table_insert(g->letters, g_strdup(abs), GINT_TO_POINTER((int)letter));
    }
    raise_rank(g, abs, r);
    if (r != R_IGNORED)
    {
        g->n_changed++;
    }
    /* every folder above it gets the strongest state below it */
    if (r != R_IGNORED)
    {
        char *p = g_strdup(abs);
        char *slash;

        while ((slash = strrchr(p, '/')) != NULL && slash != p && strlen(p) > strlen(g->top))
        {
            *slash = '\0';
            if (strlen(p) < strlen(g->top))
            {
                break;
            }
            raise_rank(g, p, r == R_UNTRACKED ? R_UNTRACKED : (r == R_CONFLICT ? R_CONFLICT : R_MODIFIED));
        }
        g_free(p);
    }
    g_free(abs);
    g_free(path);
}

static void parse_status(FmGit *g, const char *buf, gsize len)
{
    gsize i = 0;
    gboolean first = TRUE;

    while (i < len)
    {
        const char *tok = buf + i;
        gsize tl = strlen(tok);

        i += tl + 1;
        if (first && g_str_has_prefix(tok, "## "))
        {
            first = FALSE;
            const char *b = tok + 3;
            const char *dots = strstr(b, "...");
            const char *br = strchr(b, ' ');
            char *name = g_strndup(b, dots != NULL ? (gsize)(dots - b) : (br != NULL ? (gsize)(br - b) : strlen(b)));
            const char *ahead = strstr(b, "[ahead ");
            const char *behind = strstr(b, "behind ");

            if (g_str_has_prefix(name, "HEAD (no branch)") || strcmp(name, "HEAD") == 0)
            {
                g_free(name);
                name = g_strdup("detached HEAD");
            }
            GString *s = g_string_new(name);

            if (ahead != NULL)
            {
                g_string_append_printf(s, " +%d", atoi(ahead + 7));
            }
            if (behind != NULL)
            {
                g_string_append_printf(s, " -%d", atoi(behind + 7));
            }
            g_free(g->branch);
            g->branch = g_string_free(s, FALSE);
            g_free(name);
            continue;
        }
        first = FALSE;
        if (tl < 4)
        {
            continue;
        }
        char x = tok[0];
        char y = tok[1];

        add_entry(g, x, y, tok + 3);
        if (x == 'R' || x == 'C' || y == 'R' || y == 'C')
        {
            i += strlen(buf + i) + 1; /* skip the original name */
        }
    }
}

typedef struct
{
    FmGit *g;
    GCancellable *cancel;
    char *dir;
} Run;

static void run_free(Run *r)
{
    g_object_unref(r->cancel);
    g_free(r->dir);
    g_free(r);
}

static void on_status(GObject *src, GAsyncResult *res, gpointer data)
{
    Run *r = data;
    GBytes *out = NULL;
    GError *err = NULL;

    g_subprocess_communicate_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
    g_clear_error(&err);
    if (out != NULL && !g_cancellable_is_cancelled(r->cancel) && r->g->cancel == r->cancel)
    {
        gsize n;
        const char *b = g_bytes_get_data(out, &n);

        g_hash_table_remove_all(r->g->files);
        g_hash_table_remove_all(r->g->letters);
        g_clear_pointer(&r->g->branch, g_free);
        r->g->n_changed = 0;
        parse_status(r->g, b, n);
        if (r->g->changed != NULL)
        {
            r->g->changed(r->g->data);
        }
    }
    g_clear_pointer(&out, g_bytes_unref);
    g_object_unref(src);
    run_free(r);
}

static void on_toplevel(GObject *src, GAsyncResult *res, gpointer data)
{
    Run *r = data;
    GBytes *out = NULL;
    GError *err = NULL;

    g_subprocess_communicate_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
    g_clear_error(&err);
    if (out != NULL && !g_cancellable_is_cancelled(r->cancel) && g_subprocess_get_exit_status(G_SUBPROCESS(src)) == 0)
    {
        gsize n;
        const char *b = g_bytes_get_data(out, &n);
        char *top = g_strndup(b, n);

        g_strstrip(top);
        if (top[0] != '\0')
        {
            g_free(r->g->top);
            r->g->top = top;
            const char *argv[] = { "git", "--no-optional-locks", "-C", r->dir, "status", "--porcelain=v1", "-b", "-z",
                                   "--untracked-files=normal", NULL };
            GSubprocess *sp = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                          G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

            if (sp != NULL)
            {
                g_subprocess_communicate_async(sp, NULL, r->cancel, on_status, r);
                g_bytes_unref(out);
                g_object_unref(src);
                return;
            }
        }
        else
        {
            g_free(top);
        }
    }
    if (!g_cancellable_is_cancelled(r->cancel) && r->g->cancel == r->cancel && r->g->top != NULL)
    {
        clear(r->g); /* we moved out of the repository */
        if (r->g->changed != NULL)
        {
            r->g->changed(r->g->data);
        }
    }
    g_clear_pointer(&out, g_bytes_unref);
    g_object_unref(src);
    run_free(r);
}

void fm_git_load(FmGit *g, GFile *dir)
{
    char *path = dir != NULL ? g_file_get_path(dir) : NULL;
    gboolean had = g->top != NULL;

    if (g->cancel != NULL)
    {
        g_cancellable_cancel(g->cancel);
        g_object_unref(g->cancel);
        g->cancel = NULL;
    }
    if (path == NULL)
    {
        clear(g);
        if (had && g->changed != NULL)
        {
            g->changed(g->data);
        }
        return;
    }
    /* old badges stay until the new answer arrives, so reloads do not flicker */
    g->cancel = g_cancellable_new();

    Run *r = g_new0(Run, 1);

    r->g = g;
    r->cancel = g_object_ref(g->cancel);
    r->dir = path;
    const char *argv[] = { "git", "--no-optional-locks", "-C", path, "rev-parse", "--show-toplevel", NULL };
    GSubprocess *sp = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                        NULL);

    if (sp == NULL)
    {
        run_free(r);
        return;
    }
    g_subprocess_communicate_async(sp, NULL, r->cancel, on_toplevel, r);
}

gboolean fm_git_badge(FmGit *g, GFileInfo *info, const char **text, const char **css)
{
    if (g == NULL || g->top == NULL || info == NULL)
    {
        return FALSE;
    }
    GFile *f = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
    char *p = f != NULL ? g_file_get_path(f) : NULL;
    gpointer v = NULL;

    if (p == NULL || !g_hash_table_lookup_extended(g->files, p, NULL, &v))
    {
        g_free(p);
        return FALSE;
    }
    Rank r = (Rank)GPOINTER_TO_INT(v);
    gpointer lv = g_hash_table_lookup(g->letters, p);
    gboolean dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
    static char buf[2];

    g_free(p);
    buf[1] = '\0';
    buf[0] = (lv != NULL && !dir) ? (char)GPOINTER_TO_INT(lv)
                                  : (r == R_UNTRACKED ? 'U' : (r == R_CONFLICT ? '!' : 'M'));
    *text = buf;
    switch (r)
    {
    case R_CONFLICT:
        *css = "conflict";
        break;
    case R_UNTRACKED:
        *css = "untracked";
        break;
    case R_STAGED:
        *css = "staged";
        break;
    case R_IGNORED:
        *css = "ignored";
        break;
    default:
        *css = "modified";
        break;
    }
    return TRUE;
}

const char *fm_git_branch(FmGit *g)
{
    return g->branch;
}

guint fm_git_n_changed(FmGit *g)
{
    return g->n_changed;
}
