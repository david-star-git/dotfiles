/* ops.c : file operations. Copy, move, trash, delete and restore run in a
 * worker thread with synchronous GIO calls, progress and a GCancellable.
 * Conflicts block the worker while the main thread shows a sheet. Every
 * finished operation can push an undo entry. Clipboard follows the
 * x-special/gnome-copied-files convention so other file managers interoperate. */
#include "fm.h"

#include <string.h>

typedef enum
{
    JOB_TRANSFER,
    JOB_TRASH,
    JOB_DELETE,
    JOB_EMPTY_TRASH,
    JOB_RESTORE
} JobKind;

typedef enum
{
    ANS_SKIP,
    ANS_REPLACE,
    ANS_BOTH
} Answer;

typedef struct
{
    GFile *src; /* NULL: resolve through the trash by dst (undo of trash) */
    GFile *dst;
} Item;

typedef struct Job
{
    guint id;
    JobKind kind;
    FmWindow *win;
    gboolean move;
    gboolean no_undo;
    GList *items; /* Item* */
    GCancellable *cancel;

    GMutex lock;
    gint64 total_bytes;
    gint64 done_bytes;
    gint64 cur_bytes;
    guint total_items;
    guint done_items;
    char *cur_name;
    gboolean finished;

    GMutex cm;
    GCond cc;
    gboolean remembered;
    Answer remembered_answer;

    GList *res_src; /* GFile* of what completed */
    GList *res_dst;
    GList *u_src; /* what undo has to touch: new files only, never merged folders */
    GList *u_dst;
    int in_merge;       /* worker thread: depth inside folders merged into existing ones */
    gboolean did_merge; /* worker thread: the current top level item was merged */
    GList *unsupported; /* GFile* that cannot be trashed */
    char *first_error;
    guint n_errors;
    GFile *denied_dir; /* folder that refused us, for the Administrator offer */
} Job;

typedef enum
{
    U_MOVE,
    U_COPY,
    U_TRASH,
    U_NEWFILE
} UKind;

typedef struct
{
    UKind kind;
    GList *a; /* original locations */
    GList *b; /* new locations */
} Undo;

static GList *jobs;      /* Job*, main thread only */
static GQueue undo_stack = G_QUEUE_INIT;
static guint job_seq;
static void (*notify_cb)(void);

static GList *clip_files;
static gboolean clip_cut;

void fm_ops_set_notify(void (*changed)(void))
{
    notify_cb = changed;
}

guint fm_ops_active(void)
{
    return g_list_length(jobs);
}

static void notify(void)
{
    if (notify_cb != NULL)
    {
        notify_cb();
    }
}

static FmWindow *alive_window(FmWindow *w)
{
    if (w != NULL && g_list_find(fm_windows(), w) != NULL)
    {
        return w;
    }
    GList *l = fm_windows();

    return l != NULL ? l->data : NULL;
}

static void say(FmWindow *w, const char *text)
{
    FmWindow *x = alive_window(w);

    if (x != NULL)
    {
        fm_toast(x, text);
    }
}

static void say_error(FmWindow *w, const char *what, GError *err)
{
    char *m = g_strdup_printf("%s: %s", what, err != NULL ? err->message : "failed");
    FmWindow *x = alive_window(w);

    if (x != NULL && err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) &&
        fm_window_current_tab(x) != NULL)
    {
        fm_admin_offer(x, fm_tab_dir(fm_window_current_tab(x)), m);
    }
    else
    {
        say(w, m);
    }
    g_free(m);
}

/* ---------------------------------------------------------------- undo */
static void undo_free(Undo *u)
{
    g_list_free_full(u->a, g_object_unref);
    g_list_free_full(u->b, g_object_unref);
    g_free(u);
}

static GList *ref_list(GList *l)
{
    GList *out = NULL;

    for (; l != NULL; l = l->next)
    {
        out = g_list_prepend(out, g_object_ref(l->data));
    }
    return g_list_reverse(out);
}

static void undo_push(UKind kind, GList *a, GList *b)
{
    if ((a == NULL && b == NULL))
    {
        return;
    }
    Undo *u = g_new0(Undo, 1);

    u->kind = kind;
    u->a = ref_list(a);
    u->b = ref_list(b);
    g_queue_push_head(&undo_stack, u);
    while (g_queue_get_length(&undo_stack) > 30)
    {
        undo_free(g_queue_pop_tail(&undo_stack));
    }
}

gboolean fm_ops_can_undo(void)
{
    return !g_queue_is_empty(&undo_stack);
}

/* ------------------------------------------------------------- helpers */
static Item *item_new(GFile *src, GFile *dst)
{
    Item *i = g_new0(Item, 1);

    i->src = src != NULL ? g_object_ref(src) : NULL;
    i->dst = dst != NULL ? g_object_ref(dst) : NULL;
    return i;
}

static void item_free(Item *i)
{
    g_clear_object(&i->src);
    g_clear_object(&i->dst);
    g_free(i);
}

static void job_set_name(Job *j, GFile *f)
{
    char *n = g_file_get_basename(f);

    g_mutex_lock(&j->lock);
    g_free(j->cur_name);
    j->cur_name = n;
    g_mutex_unlock(&j->lock);
}

static void job_error(Job *j, GFile *f, GError *err)
{
    if (err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
        return;
    }
    g_mutex_lock(&j->lock);
    if (j->denied_dir == NULL && f != NULL && err != NULL &&
        g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED))
    {
        j->denied_dir = g_file_get_parent(f);
    }
    if (j->first_error == NULL)
    {
        char *n = f != NULL ? g_file_get_basename(f) : g_strdup("item");

        j->first_error = g_strdup_printf("%s: %s", n, err != NULL ? err->message : "failed");
        g_free(n);
    }
    j->n_errors++;
    g_mutex_unlock(&j->lock);
}

static gboolean is_dir_nofollow(GFile *f)
{
    GFileInfo *i = g_file_query_info(f, "standard::type", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    gboolean d = i != NULL && g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY;

    g_clear_object(&i);
    return d;
}

static gboolean exists_nofollow(GFile *f)
{
    return g_file_query_exists(f, NULL) || is_dir_nofollow(f) ||
           g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_UNKNOWN;
}

/* "name copy.ext", "name copy 2.ext" */
static GFile *unique_name(GFile *dst, gboolean dir)
{
    GFile *parent = g_file_get_parent(dst);
    char *base = g_file_get_basename(dst);
    const char *dot = dir ? NULL : strrchr(base, '.');
    char *stem;
    const char *ext;

    if (dot != NULL && dot != base)
    {
        stem = g_strndup(base, dot - base);
        ext = dot;
    }
    else
    {
        stem = g_strdup(base);
        ext = "";
    }
    GFile *out = NULL;

    for (int n = 1; n < 10000 && out == NULL; n++)
    {
        char *name = n == 1 ? g_strdup_printf("%s copy%s", stem, ext)
                            : g_strdup_printf("%s copy %d%s", stem, n, ext);
        GFile *c = parent != NULL ? g_file_get_child(parent, name) : g_file_get_child(dst, name);

        if (!exists_nofollow(c))
        {
            out = c;
        }
        else
        {
            g_object_unref(c);
        }
        g_free(name);
    }
    g_free(stem);
    g_free(base);
    g_clear_object(&parent);
    return out != NULL ? out : g_object_ref(dst);
}

static gboolean delete_recursive(GFile *f, GCancellable *c, GError **err)
{
    if (g_cancellable_is_cancelled(c))
    {
        return FALSE;
    }
    if (is_dir_nofollow(f))
    {
        GFileEnumerator *en = g_file_enumerate_children(f, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                                        c, err);

        if (en == NULL)
        {
            return FALSE;
        }
        GFileInfo *ci;

        while ((ci = g_file_enumerator_next_file(en, c, NULL)) != NULL)
        {
            GFile *child = g_file_get_child(f, g_file_info_get_name(ci));
            gboolean ok = delete_recursive(child, c, err);

            g_object_unref(child);
            g_object_unref(ci);
            if (!ok)
            {
                g_object_unref(en);
                return FALSE;
            }
        }
        g_object_unref(en);
    }
    return g_file_delete(f, c, err);
}

/* ------------------------------------------------------------ conflicts */
typedef struct
{
    char *title;
    char *msg;
    gboolean done;
    gboolean abandoned;
    gboolean checked;
    Answer answer;
    FmWindow *win;
} ConflictReq;

static GMutex conflict_m;
static GCond conflict_c;

static void conflict_cb(int button, const char *text, gboolean checked, gpointer data)
{
    ConflictReq *r = data;

    g_mutex_lock(&conflict_m);
    r->answer = button == 1 ? ANS_REPLACE : (button == 2 ? ANS_BOTH : ANS_SKIP);
    r->checked = checked;
    r->done = TRUE;
    gboolean drop = r->abandoned;

    g_cond_broadcast(&conflict_c);
    g_mutex_unlock(&conflict_m);
    if (drop)
    {
        g_free(r->title);
        g_free(r->msg);
        g_free(r);
    }
}

static gboolean conflict_idle(gpointer data)
{
    ConflictReq *r = data;
    FmWindow *w = alive_window(r->win);
    static const char *const btns[] = { "Skip", "Replace", "Rename", NULL };

    if (w == NULL)
    {
        conflict_cb(0, NULL, FALSE, r);
        return G_SOURCE_REMOVE;
    }
    gtk_window_present(fm_window_gtk(w));
    fm_sheet(w, r->title, r->msg, NULL, FALSE, "Apply to all remaining conflicts", btns, 1, conflict_cb, r);
    return G_SOURCE_REMOVE;
}

static char *describe(GFile *f, const char *label)
{
    GFileInfo *i = g_file_query_info(f, "standard::size,standard::type,time::modified",
                                     G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);

    if (i == NULL)
    {
        return g_strdup_printf("%s: unknown", label);
    }
    char *d = fm_format_date(i, "time::modified");
    char *out;

    if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY)
    {
        out = g_strdup_printf("%s: folder, %s", label, d);
    }
    else
    {
        char *s = fm_format_size(g_file_info_get_size(i));

        out = g_strdup_printf("%s: %s, %s", label, s, d);
        g_free(s);
    }
    g_free(d);
    g_object_unref(i);
    return out;
}

static Answer ask_conflict(Job *j, GFile *src, GFile *dst)
{
    if (j->remembered)
    {
        return j->remembered_answer;
    }
    ConflictReq *r = g_new0(ConflictReq, 1);
    char *name = g_file_get_basename(dst);
    GFile *parent = g_file_get_parent(dst);
    char *pname = parent != NULL ? g_file_get_basename(parent) : g_strdup("this folder");
    char *a = describe(dst, "Existing");
    char *b = describe(src, "New");

    r->win = j->win;
    r->title = g_strdup_printf("\"%s\" already exists in \"%s\".", name, pname);
    r->msg = g_strdup_printf("%s\n%s\nRename keeps both; the new one gets a number.", a, b);
    g_clear_object(&parent);
    g_free(pname);
    g_free(name);
    g_free(a);
    g_free(b);
    g_idle_add(conflict_idle, r);
    g_mutex_lock(&conflict_m);
    while (!r->done && !g_cancellable_is_cancelled(j->cancel))
    {
        g_cond_wait_until(&conflict_c, &conflict_m, g_get_monotonic_time() + 200 * 1000);
    }
    Answer ans = r->done ? r->answer : ANS_SKIP;

    if (r->done && r->checked)
    {
        j->remembered = TRUE;
        j->remembered_answer = ans;
    }
    if (!r->done)
    {
        r->abandoned = TRUE; /* the sheet callback frees it later */
        g_mutex_unlock(&conflict_m);
        return ANS_SKIP;
    }
    g_mutex_unlock(&conflict_m);
    g_free(r->title);
    g_free(r->msg);
    g_free(r);
    return ans;
}

/* ------------------------------------------------------------- transfer */
static void progress_cb(goffset cur, goffset total, gpointer data)
{
    Job *j = data;

    g_mutex_lock(&j->lock);
    j->cur_bytes = cur;
    g_mutex_unlock(&j->lock);
}

static void file_done(Job *j, gint64 bytes)
{
    g_mutex_lock(&j->lock);
    j->done_bytes += bytes;
    j->cur_bytes = 0;
    j->done_items++;
    g_mutex_unlock(&j->lock);
}

static void ensure_parent(GFile *dst)
{
    GFile *p = g_file_get_parent(dst);

    if (p != NULL)
    {
        GError *e = NULL;

        if (!g_file_make_directory_with_parents(p, NULL, &e))
        {
            g_clear_error(&e);
        }
        g_object_unref(p);
    }
}

static void record_undo(Job *j, GFile *src, GFile *dst)
{
    j->u_src = g_list_append(j->u_src, g_object_ref(src));
    j->u_dst = g_list_append(j->u_dst, g_object_ref(dst));
}

static gboolean xfer(Job *j, GFile *src, GFile *dst, gboolean move, gboolean top, GFile **out_dst);

static gboolean xfer_children(Job *j, GFile *src, GFile *dst, gboolean move)
{
    GError *err = NULL;
    GFileEnumerator *en = g_file_enumerate_children(src, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                                    j->cancel, &err);
    gboolean ok = TRUE;

    if (en == NULL)
    {
        job_error(j, src, err);
        g_clear_error(&err);
        return FALSE;
    }
    GFileInfo *ci;

    while (ok && (ci = g_file_enumerator_next_file(en, j->cancel, NULL)) != NULL)
    {
        GFile *cs = g_file_get_child(src, g_file_info_get_name(ci));
        GFile *cd = g_file_get_child(dst, g_file_info_get_name(ci));

        ok = xfer(j, cs, cd, move, FALSE, NULL);
        g_object_unref(cs);
        g_object_unref(cd);
        g_object_unref(ci);
    }
    g_object_unref(en);
    return ok && !g_cancellable_is_cancelled(j->cancel);
}

static gboolean xfer(Job *j, GFile *src, GFile *dst, gboolean move, gboolean top, GFile **out_dst)
{
    GError *err = NULL;
    gboolean src_dir = is_dir_nofollow(src);
    GFile *target = g_object_ref(dst);
    gboolean overwrite = FALSE;
    gboolean ok = FALSE;

    if (g_cancellable_is_cancelled(j->cancel))
    {
        g_object_unref(target);
        return FALSE;
    }
    job_set_name(j, src);
    if (g_file_equal(src, dst))
    {
        if (move)
        {
            g_object_unref(target);
            return TRUE; /* nothing to do */
        }
        g_object_unref(target);
        target = unique_name(dst, src_dir);
    }
    else if (src_dir && (g_file_has_prefix(dst, src)))
    {
        GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                        "cannot put a folder inside itself");

        job_error(j, src, e);
        g_error_free(e);
        g_object_unref(target);
        return FALSE;
    }
    else if (exists_nofollow(target))
    {
        gboolean dst_dir = is_dir_nofollow(target);

        if (src_dir && dst_dir)
        {
            /* merge folders: both survive, files present on both sides ask */
            gboolean r;

            j->did_merge = TRUE;
            j->in_merge++;
            r = xfer_children(j, src, target, move);
            j->in_merge--;

            if (r && move)
            {
                g_file_delete(src, NULL, NULL);
            }
            if (r)
            {
                file_done(j, 0);
            }
            if (out_dst != NULL && r)
            {
                *out_dst = target;
            }
            else
            {
                g_object_unref(target);
            }
            return r;
        }
        Answer a = ask_conflict(j, src, target);

        if (g_cancellable_is_cancelled(j->cancel) || a == ANS_SKIP)
        {
            g_object_unref(target);
            return TRUE;
        }
        if (a == ANS_BOTH)
        {
            GFile *n = unique_name(target, src_dir);

            g_object_unref(target);
            target = n;
        }
        else
        {
            overwrite = TRUE;
            if (dst_dir || src_dir)
            {
                GError *e = NULL;

                if (!delete_recursive(target, j->cancel, &e))
                {
                    job_error(j, target, e);
                    g_clear_error(&e);
                    g_object_unref(target);
                    return FALSE;
                }
                overwrite = FALSE;
            }
        }
    }
    if (top)
    {
        ensure_parent(target);
    }
    GFileCopyFlags flags = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA |
                           (overwrite ? G_FILE_COPY_OVERWRITE : 0);
    gint64 size = 0;

    if (!src_dir)
    {
        GFileInfo *si = g_file_query_info(src, "standard::size", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);

        if (si != NULL)
        {
            size = g_file_info_get_size(si);
            g_object_unref(si);
        }
    }
    if (move)
    {
        if (g_file_move(src, target, flags, j->cancel, progress_cb, j, &err))
        {
            file_done(j, size);
            ok = TRUE;
            goto done;
        }
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE) &&
            !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
        {
            job_error(j, src, err);
            g_clear_error(&err);
            goto done;
        }
        g_clear_error(&err);
        /* folder across file systems: copy then delete */
    }
    if (src_dir)
    {
        if (!g_file_make_directory(target, j->cancel, &err))
        {
            if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_EXISTS))
            {
                job_error(j, target, err);
                g_clear_error(&err);
                goto done;
            }
            g_clear_error(&err);
        }
        int saved_merge = j->in_merge;
        gboolean children_ok;

        j->in_merge = 0; /* a folder created fresh is undone as one piece */
        children_ok = xfer_children(j, src, target, move);
        j->in_merge = saved_merge;
        if (!children_ok)
        {
            goto done;
        }
        if (move)
        {
            GError *e = NULL;

            if (!delete_recursive(src, j->cancel, &e))
            {
                job_error(j, src, e);
                g_clear_error(&e);
                goto done;
            }
        }
        file_done(j, 0);
        ok = TRUE;
    }
    else
    {
        if (!g_file_copy(src, target, flags, j->cancel, progress_cb, j, &err))
        {
            job_error(j, src, err);
            g_clear_error(&err);
            goto done;
        }
        if (move)
        {
            GError *e = NULL;

            if (!g_file_delete(src, j->cancel, &e))
            {
                job_error(j, src, e);
                g_clear_error(&e);
                goto done;
            }
        }
        file_done(j, size);
        ok = TRUE;
    }
done:
    if (ok && j->in_merge > 0 && !overwrite)
    {
        record_undo(j, src, target);
    }
    if (ok && out_dst != NULL)
    {
        *out_dst = target;
    }
    else
    {
        g_object_unref(target);
    }
    return ok;
}

static void measure(Job *j)
{
    gint64 bytes = 0;
    guint files = 0;
    gboolean known = TRUE;

    for (GList *l = j->items; l != NULL; l = l->next)
    {
        Item *it = l->data;
        guint64 size = 0, nf = 0, nd = 0;

        if (it->src == NULL)
        {
            files++;
            continue;
        }
        if (g_file_measure_disk_usage(it->src, G_FILE_MEASURE_APPARENT_SIZE, j->cancel, NULL, NULL, &size, &nd,
                                      &nf, NULL))
        {
            bytes += (gint64)size;
            files += (guint)(nf + nd);
        }
        else
        {
            known = FALSE;
            files++;
        }
    }
    g_mutex_lock(&j->lock);
    j->total_bytes = known ? bytes : -1;
    j->total_items = files;
    g_mutex_unlock(&j->lock);
}

static void record(Job *j, GFile *src, GFile *dst)
{
    if (src != NULL)
    {
        j->res_src = g_list_append(j->res_src, g_object_ref(src));
    }
    if (dst != NULL)
    {
        j->res_dst = g_list_append(j->res_dst, g_object_ref(dst));
    }
}

/* the newest trashed entry that came from this original path */
static GFile *find_in_trash(GFile *orig)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    char *want = g_file_get_path(orig);
    GFile *best = NULL;
    char *best_date = NULL;
    GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name,trash::orig-path,trash::deletion-date",
                                                    G_FILE_QUERY_INFO_NONE, NULL, NULL);

    if (en != NULL && want != NULL)
    {
        GFileInfo *ci;

        while ((ci = g_file_enumerator_next_file(en, NULL, NULL)) != NULL)
        {
            const char *op = g_file_info_get_attribute_byte_string(ci, "trash::orig-path");
            const char *dd = g_file_info_get_attribute_string(ci, "trash::deletion-date");

            if (op != NULL && strcmp(op, want) == 0 && (best_date == NULL || (dd != NULL && strcmp(dd, best_date) > 0)))
            {
                g_clear_object(&best);
                g_free(best_date);
                best = g_file_get_child(trash, g_file_info_get_name(ci));
                best_date = g_strdup(dd);
            }
            g_object_unref(ci);
        }
    }
    g_clear_object(&en);
    g_free(best_date);
    g_free(want);
    g_object_unref(trash);
    return best;
}

static void run_transfer(Job *j, gboolean from_trash)
{
    for (GList *l = j->items; l != NULL && !g_cancellable_is_cancelled(j->cancel); l = l->next)
    {
        Item *it = l->data;
        GFile *src = it->src != NULL ? g_object_ref(it->src) : find_in_trash(it->dst);
        GFile *out = NULL;

        j->did_merge = FALSE;
        if (src == NULL)
        {
            GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no longer in the Trash");

            job_error(j, it->dst, e);
            g_error_free(e);
            continue;
        }
        if (xfer(j, src, it->dst, j->move || from_trash, TRUE, &out) && out != NULL)
        {
            record(j, src, out);
            if (!j->did_merge)
            {
                record_undo(j, src, out);
            }
        }
        g_clear_object(&out);
        g_object_unref(src);
    }
}

static void run_trash(Job *j)
{
    for (GList *l = j->items; l != NULL && !g_cancellable_is_cancelled(j->cancel); l = l->next)
    {
        Item *it = l->data;
        GError *err = NULL;

        job_set_name(j, it->src);
        if (g_file_trash(it->src, j->cancel, &err))
        {
            record(j, it->src, NULL);
        }
        else if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
        {
            j->unsupported = g_list_append(j->unsupported, g_object_ref(it->src));
        }
        else
        {
            job_error(j, it->src, err);
        }
        g_clear_error(&err);
        file_done(j, 0);
    }
}

static void run_delete(Job *j)
{
    for (GList *l = j->items; l != NULL && !g_cancellable_is_cancelled(j->cancel); l = l->next)
    {
        Item *it = l->data;
        GError *err = NULL;

        job_set_name(j, it->src);
        if (delete_recursive(it->src, j->cancel, &err))
        {
            record(j, it->src, NULL);
        }
        else
        {
            job_error(j, it->src, err);
        }
        g_clear_error(&err);
        file_done(j, 0);
    }
}

static void run_empty_trash(Job *j)
{
    GFile *trash = g_file_new_for_uri("trash:///");
    GError *err = NULL;
    GFileEnumerator *en = g_file_enumerate_children(trash, "standard::name", G_FILE_QUERY_INFO_NONE, j->cancel,
                                                    &err);

    if (en == NULL)
    {
        job_error(j, trash, err);
        g_clear_error(&err);
        g_object_unref(trash);
        return;
    }
    GFileInfo *ci;

    while ((ci = g_file_enumerator_next_file(en, j->cancel, NULL)) != NULL)
    {
        GFile *c = g_file_get_child(trash, g_file_info_get_name(ci));

        job_set_name(j, c);
        if (!delete_recursive(c, j->cancel, &err))
        {
            job_error(j, c, err);
            g_clear_error(&err);
        }
        g_object_unref(c);
        g_object_unref(ci);
        file_done(j, 0);
    }
    g_object_unref(en);
    g_object_unref(trash);
}

/* ------------------------------------------------------------ job life */
static void job_free(Job *j)
{
    g_list_free_full(j->items, (GDestroyNotify)item_free);
    g_list_free_full(j->res_src, g_object_unref);
    g_list_free_full(j->res_dst, g_object_unref);
    g_list_free_full(j->u_src, g_object_unref);
    g_list_free_full(j->u_dst, g_object_unref);
    g_list_free_full(j->unsupported, g_object_unref);
    g_object_unref(j->cancel);
    g_mutex_clear(&j->lock);
    g_mutex_clear(&j->cm);
    g_cond_clear(&j->cc);
    g_free(j->cur_name);
    g_free(j->first_error);
    g_clear_object(&j->denied_dir);
    g_free(j);
}

static gpointer job_thread(gpointer data)
{
    Job *j = data;

    if (j->kind == JOB_TRANSFER || j->kind == JOB_RESTORE)
    {
        measure(j);
    }
    else if (j->kind != JOB_EMPTY_TRASH)
    {
        g_mutex_lock(&j->lock);
        j->total_items = g_list_length(j->items);
        g_mutex_unlock(&j->lock);
    }
    switch (j->kind)
    {
    case JOB_TRANSFER:
        run_transfer(j, FALSE);
        break;
    case JOB_RESTORE:
        run_transfer(j, TRUE);
        break;
    case JOB_TRASH:
        run_trash(j);
        break;
    case JOB_DELETE:
        run_delete(j);
        break;
    case JOB_EMPTY_TRASH:
        run_empty_trash(j);
        break;
    }
    g_mutex_lock(&j->lock);
    j->finished = TRUE;
    g_mutex_unlock(&j->lock);
    return NULL;
}

typedef struct
{
    FmWindow *w;
    GList *files;
} SelectReq;

static gboolean select_later(gpointer data)
{
    SelectReq *r = data;
    FmWindow *w = alive_window(r->w);

    if (w != NULL && fm_window_current_tab(w) != NULL)
    {
        FmTab *t = fm_window_current_tab(w);
        GFile *dir = fm_tab_dir(t);
        GList *mine = NULL;

        for (GList *l = r->files; l != NULL; l = l->next)
        {
            GFile *p = g_file_get_parent(l->data);

            if (p != NULL && dir != NULL && g_file_equal(p, dir))
            {
                mine = g_list_append(mine, l->data);
            }
            g_clear_object(&p);
        }
        if (mine != NULL)
        {
            fm_tab_select_files(t, mine);
        }
        g_list_free(mine);
    }
    g_list_free_full(r->files, g_object_unref);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static void select_results(FmWindow *w, GList *files)
{
    fm_window_reload_remote();
    if (files == NULL)
    {
        return;
    }
    SelectReq *r = g_new0(SelectReq, 1);

    r->w = w;
    r->files = ref_list(files);
    g_timeout_add(350, select_later, r);
}

void fm_ops_select_later(FmWindow *w, GList *files)
{
    select_results(w, files);
}

static const char *plural(guint n)
{
    return n == 1 ? "" : "s";
}

static void job_report(Job *j)
{
    guint n = g_list_length(j->res_src);
    char *m = NULL;

    if (j->first_error != NULL)
    {
        m = j->n_errors > 1 ? g_strdup_printf("%s (and %u more errors)", j->first_error, j->n_errors - 1)
                            : g_strdup(j->first_error);
    }
    else if (g_cancellable_is_cancelled(j->cancel))
    {
        m = g_strdup("Cancelled");
    }
    else
    {
        switch (j->kind)
        {
        case JOB_TRANSFER:
            m = n == 0 ? NULL
                       : g_strdup_printf("%s %u item%s", j->move ? "Moved" : "Copied", n, plural(n));
            break;
        case JOB_TRASH:
            m = n == 0 ? NULL : g_strdup_printf("Moved %u item%s to the Trash", n, plural(n));
            break;
        case JOB_DELETE:
            m = n == 0 ? NULL : g_strdup_printf("Deleted %u item%s", n, plural(n));
            break;
        case JOB_RESTORE:
            m = n == 0 ? NULL : g_strdup_printf("Restored %u item%s", n, plural(n));
            break;
        case JOB_EMPTY_TRASH:
            m = g_strdup("Trash emptied");
            break;
        }
    }
    if (m != NULL)
    {
        FmWindow *x = alive_window(j->win);

        if (j->denied_dir != NULL && x != NULL && j->first_error != NULL)
        {
            fm_admin_offer(x, j->denied_dir, m);
        }
        else
        {
            say(j->win, m);
        }
        g_free(m);
    }
}

static void ask_delete_unsupported(FmWindow *w, GList *files);

static gboolean job_poll(gpointer data)
{
    Job *j = data;

    g_mutex_lock(&j->lock);
    gboolean fin = j->finished;

    g_mutex_unlock(&j->lock);
    if (!fin)
    {
        return G_SOURCE_CONTINUE;
    }
    jobs = g_list_remove(jobs, j);
    job_report(j);
    if (!j->no_undo)
    {
        switch (j->kind)
        {
        case JOB_TRANSFER:
            undo_push(j->move ? U_MOVE : U_COPY, j->move ? j->u_src : NULL, j->u_dst);
            break;
        case JOB_TRASH:
            undo_push(U_TRASH, j->res_src, NULL);
            break;
        default:
            break;
        }
    }
    if (j->kind == JOB_TRANSFER || j->kind == JOB_RESTORE)
    {
        select_results(j->win, j->res_dst);
    }
    else
    {
        fm_window_reload_remote();
    }
    if (j->unsupported != NULL)
    {
        ask_delete_unsupported(alive_window(j->win), j->unsupported);
    }
    job_free(j);
    notify();
    return G_SOURCE_REMOVE;
}

static Job *job_start(FmWindow *w, JobKind kind, GList *items, gboolean move)
{
    Job *j = g_new0(Job, 1);

    j->id = ++job_seq;
    j->kind = kind;
    j->win = w;
    j->move = move;
    j->items = items;
    j->cancel = g_cancellable_new();
    j->total_bytes = -1;
    g_mutex_init(&j->lock);
    g_mutex_init(&j->cm);
    g_cond_init(&j->cc);
    jobs = g_list_append(jobs, j);
    g_thread_unref(g_thread_new("fm-job", job_thread, j));
    g_timeout_add(120, job_poll, j);
    notify();
    return j;
}

/* --------------------------------------------------------- public API */
void fm_ops_transfer(FmWindow *w, GList *files, GFile *dest, gboolean move)
{
    GList *items = NULL;

    if (fm_arch_block(w, dest) || (move && fm_arch_block_list(w, files)))
    {
        return; /* a read only archive */
    }

    for (GList *l = files; l != NULL; l = l->next)
    {
        char *base = g_file_get_basename(l->data);
        GFile *dst = g_file_get_child(dest, base);

        items = g_list_append(items, item_new(l->data, dst));
        g_object_unref(dst);
        g_free(base);
    }
    if (items != NULL)
    {
        job_start(w, JOB_TRANSFER, items, move);
    }
}

void fm_ops_trash(FmWindow *w, GList *files)
{
    GList *items = NULL;

    if (fm_arch_block_list(w, files))
    {
        return;
    }

    for (GList *l = files; l != NULL; l = l->next)
    {
        items = g_list_append(items, item_new(l->data, NULL));
    }
    if (items != NULL)
    {
        job_start(w, JOB_TRASH, items, FALSE);
    }
}

void fm_ops_delete(FmWindow *w, GList *files)
{
    GList *items = NULL;

    if (fm_arch_block_list(w, files))
    {
        return;
    }

    for (GList *l = files; l != NULL; l = l->next)
    {
        items = g_list_append(items, item_new(l->data, NULL));
    }
    if (items != NULL)
    {
        job_start(w, JOB_DELETE, items, FALSE);
    }
}

typedef struct
{
    FmWindow *w;
    GList *files;
} UnsupReq;

static void unsupported_cb(int button, const char *text, gboolean checked, gpointer data)
{
    UnsupReq *r = data;

    if (button == 1)
    {
        fm_ops_delete(r->w, r->files);
    }
    g_list_free_full(r->files, g_object_unref);
    g_free(r);
}

static void ask_delete_unsupported(FmWindow *w, GList *files)
{
    if (w == NULL)
    {
        return;
    }
    static const char *const btns[] = { "Cancel", "Delete Permanently", NULL };
    guint n = g_list_length(files);
    char *msg = g_strdup_printf("%u item%s cannot be moved to the Trash on this location. Delete %s immediately?",
                                n, plural(n), n == 1 ? "it" : "them");
    UnsupReq *r = g_new0(UnsupReq, 1);

    r->w = w;
    r->files = ref_list(files);
    fm_sheet(w, "Cannot move to Trash", msg, NULL, FALSE, NULL, btns, 1, unsupported_cb, r);
    g_free(msg);
}

void fm_ops_empty_trash(FmWindow *w)
{
    job_start(w, JOB_EMPTY_TRASH, NULL, FALSE);
}

void fm_ops_restore(FmWindow *w, GList *files)
{
    GList *items = NULL;

    for (GList *l = files; l != NULL; l = l->next)
    {
        GFileInfo *i = g_file_query_info(l->data, "trash::orig-path", G_FILE_QUERY_INFO_NONE, NULL, NULL);
        const char *op = i != NULL ? g_file_info_get_attribute_byte_string(i, "trash::orig-path") : NULL;

        if (op != NULL)
        {
            GFile *dst = g_file_new_for_path(op);

            items = g_list_append(items, item_new(l->data, dst));
            g_object_unref(dst);
        }
        g_clear_object(&i);
    }
    if (items != NULL)
    {
        Job *j = job_start(w, JOB_RESTORE, items, TRUE);

        j->no_undo = TRUE;
    }
    else
    {
        say(w, "Nothing to restore");
    }
}

void fm_ops_rename(FmWindow *w, GFile *file, const char *new_name)
{
    GError *err = NULL;
    char *old;

    if (fm_arch_block(w, file))
    {
        return;
    }
    old = g_file_get_basename(file);

    if (new_name == NULL || new_name[0] == '\0' || strchr(new_name, '/') != NULL)
    {
        say(w, "Invalid name");
        g_free(old);
        return;
    }
    if (strcmp(old, new_name) == 0)
    {
        g_free(old);
        return;
    }
    GFile *res = g_file_set_display_name(file, new_name, NULL, &err);

    if (res == NULL)
    {
        if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_EXISTS))
        {
            char *m = g_strdup_printf("A file named \"%s\" already exists", new_name);

            say(w, m);
            g_free(m);
        }
        else
        {
            say_error(w, "Could not rename", err);
        }
        g_clear_error(&err);
        g_free(old);
        return;
    }
    GList *a = g_list_append(NULL, file);
    GList *b = g_list_append(NULL, res);

    undo_push(U_MOVE, a, b);
    select_results(w, b);
    g_list_free(a);
    g_list_free(b);
    g_object_unref(res);
    g_free(old);
}

/* {n} counter, {nn} two digits, {nnn} three, {name} old stem, {ext} old extension.
 * "find=>replace" replaces text inside the old name instead. */
char *fm_bulk_name(const char *pattern, const char *old, int index)
{
    const char *arrow = strstr(pattern, "=>");

    if (arrow != NULL && arrow != pattern)
    {
        char *find = g_strndup(pattern, arrow - pattern);
        char *rep = g_strdup(arrow + 2);
        char **parts = g_strsplit(old, find, -1);
        char *out = g_strjoinv(rep, parts);

        g_strfreev(parts);

        g_free(find);
        g_free(rep);
        return out;
    }
    const char *dot = strrchr(old, '.');
    char *stem = (dot != NULL && dot != old) ? g_strndup(old, dot - old) : g_strdup(old);
    const char *ext = (dot != NULL && dot != old) ? dot : "";
    GString *o = g_string_new(NULL);

    for (const char *p = pattern; *p != '\0';)
    {
        if (g_str_has_prefix(p, "{nnn}"))
        {
            g_string_append_printf(o, "%03d", index);
            p += 5;
        }
        else if (g_str_has_prefix(p, "{nn}"))
        {
            g_string_append_printf(o, "%02d", index);
            p += 4;
        }
        else if (g_str_has_prefix(p, "{n}"))
        {
            g_string_append_printf(o, "%d", index);
            p += 3;
        }
        else if (g_str_has_prefix(p, "{name}"))
        {
            g_string_append(o, stem);
            p += 6;
        }
        else if (g_str_has_prefix(p, "{ext}"))
        {
            g_string_append(o, ext);
            p += 5;
        }
        else
        {
            g_string_append_c(o, *p);
            p++;
        }
    }
    if (strstr(pattern, "{ext}") == NULL && strchr(pattern, '.') == NULL)
    {
        g_string_append(o, ext);
    }
    g_free(stem);
    return g_string_free(o, FALSE);
}

void fm_ops_rename_many(FmWindow *w, GList *files, const char *pattern)
{
    guint n = g_list_length(files);
    char **names = g_new0(char *, n + 1);
    guint i = 0;

    for (GList *l = files; l != NULL; l = l->next, i++)
    {
        char *old = g_file_get_basename(l->data);

        names[i] = fm_bulk_name(pattern, old, (int)i + 1);
        g_free(old);
        if (names[i][0] == '\0' || strchr(names[i], '/') != NULL)
        {
            say(w, "Invalid name in the result");
            g_strfreev(names);
            return;
        }
    }
    /* refuse collisions before touching anything */
    i = 0;
    for (GList *l = files; l != NULL; l = l->next, i++)
    {
        GFile *parent = g_file_get_parent(l->data);
        GFile *t = parent != NULL ? g_file_get_child(parent, names[i]) : NULL;
        char *old = g_file_get_basename(l->data);
        gboolean clash = t != NULL && strcmp(old, names[i]) != 0 && exists_nofollow(t);

        for (guint j = 0; j < i && !clash; j++)
        {
            clash = strcmp(names[i], names[j]) == 0;
        }
        g_clear_object(&t);
        g_clear_object(&parent);
        g_free(old);
        if (clash)
        {
            char *m = g_strdup_printf("\"%s\" would already exist. Nothing was renamed.", names[i]);

            say(w, m);
            g_free(m);
            g_strfreev(names);
            return;
        }
    }
    GList *a = NULL;
    GList *b = NULL;

    i = 0;
    for (GList *l = files; l != NULL; l = l->next, i++)
    {
        GError *err = NULL;
        GFile *res = g_file_set_display_name(l->data, names[i], NULL, &err);

        if (res == NULL)
        {
            say_error(w, "Could not rename", err);
            g_clear_error(&err);
            break;
        }
        a = g_list_append(a, g_object_ref(l->data));
        b = g_list_append(b, res);
    }
    if (a != NULL)
    {
        undo_push(U_MOVE, a, b);
        select_results(w, b);
        char *m = g_strdup_printf("Renamed %u item%s", g_list_length(a), plural(g_list_length(a)));

        say(w, m);
        g_free(m);
    }
    g_list_free_full(a, g_object_unref);
    g_list_free_full(b, g_object_unref);
    g_strfreev(names);
}

static GFile *make_unique_child(GFile *dir, const char *name)
{
    GFile *c = g_file_get_child(dir, name);

    if (!exists_nofollow(c))
    {
        return c;
    }
    const char *dot = strrchr(name, '.');
    char *stem = (dot != NULL && dot != name) ? g_strndup(name, dot - name) : g_strdup(name);
    const char *ext = (dot != NULL && dot != name) ? dot : "";

    g_object_unref(c);
    for (int n = 2; n < 10000; n++)
    {
        char *nn = g_strdup_printf("%s %d%s", stem, n, ext);

        c = g_file_get_child(dir, nn);
        g_free(nn);
        if (!exists_nofollow(c))
        {
            break;
        }
        g_object_unref(c);
        c = NULL;
    }
    g_free(stem);
    return c;
}

static void created(FmWindow *w, GFile *f)
{
    GList *b = g_list_append(NULL, f);

    undo_push(U_NEWFILE, NULL, b);
    select_results(w, b);
    g_list_free(b);
}

void fm_ops_new_folder(FmWindow *w, GFile *dir, const char *name)
{
    GError *err = NULL;

    if (fm_arch_block(w, dir))
    {
        return;
    }

    if (name == NULL || name[0] == '\0' || strchr(name, '/') != NULL)
    {
        say(w, "Invalid name");
        return;
    }
    GFile *f = make_unique_child(dir, name);

    if (f == NULL || !g_file_make_directory(f, NULL, &err))
    {
        say_error(w, "Could not create folder", err);
        g_clear_error(&err);
        g_clear_object(&f);
        return;
    }
    created(w, f);
    g_object_unref(f);
}

void fm_ops_new_file(FmWindow *w, GFile *dir, const char *name)
{
    GError *err = NULL;

    if (fm_arch_block(w, dir))
    {
        return;
    }

    if (name == NULL || name[0] == '\0' || strchr(name, '/') != NULL)
    {
        say(w, "Invalid name");
        return;
    }
    GFile *f = make_unique_child(dir, name);
    GFileOutputStream *os = f != NULL ? g_file_create(f, G_FILE_CREATE_NONE, NULL, &err) : NULL;

    if (os == NULL)
    {
        say_error(w, "Could not create file", err);
        g_clear_error(&err);
        g_clear_object(&f);
        return;
    }
    g_output_stream_close(G_OUTPUT_STREAM(os), NULL, NULL);
    g_object_unref(os);
    created(w, f);
    g_object_unref(f);
}

void fm_ops_undo(FmWindow *w)
{
    Undo *u = g_queue_pop_head(&undo_stack);

    if (u == NULL)
    {
        say(w, "Nothing to undo");
        return;
    }
    GList *items = NULL;
    Job *j = NULL;

    switch (u->kind)
    {
    case U_MOVE:
        for (GList *a = u->a, *b = u->b; a != NULL && b != NULL; a = a->next, b = b->next)
        {
            items = g_list_append(items, item_new(b->data, a->data));
        }
        j = job_start(w, JOB_TRANSFER, items, TRUE);
        break;
    case U_COPY:
    case U_NEWFILE:
        for (GList *b = u->b; b != NULL; b = b->next)
        {
            items = g_list_append(items, item_new(b->data, NULL));
        }
        j = job_start(w, JOB_TRASH, items, FALSE);
        break;
    case U_TRASH:
        for (GList *a = u->a; a != NULL; a = a->next)
        {
            items = g_list_append(items, item_new(NULL, a->data));
        }
        j = job_start(w, JOB_RESTORE, items, TRUE);
        break;
    }
    if (j != NULL)
    {
        j->no_undo = TRUE;
    }
    undo_free(u);
    say(w, "Undone");
}

/* ------------------------------------------------------------ clipboard */
static GdkClipboard *clipboard(void)
{
    return gdk_display_get_clipboard(gdk_display_get_default());
}

void fm_ops_copy_to_clipboard(GList *files, gboolean cut)
{
    if (files == NULL)
    {
        return;
    }
    g_list_free_full(clip_files, g_object_unref);
    clip_files = ref_list(files);
    clip_cut = cut;

    GString *gn = g_string_new(cut ? "cut" : "copy");
    GString *ul = g_string_new(NULL);
    GString *tx = g_string_new(NULL);
    GSList *sl = NULL;

    for (GList *l = g_list_last(clip_files); l != NULL; l = l->prev)
    {
        sl = g_slist_prepend(sl, l->data);
    }
    for (GList *l = clip_files; l != NULL; l = l->next)
    {
        char *uri = g_file_get_uri(l->data);
        char *p = fm_file_path_or_uri(l->data);

        g_string_append_printf(gn, "\n%s", uri);
        g_string_append_printf(ul, "%s\r\n", uri);
        g_string_append_printf(tx, "%s%s", tx->len > 0 ? "\n" : "", p);
        g_free(uri);
        g_free(p);
    }
    GdkFileList *fl = gdk_file_list_new_from_list(sl);
    GValue v = G_VALUE_INIT;

    g_value_init(&v, GDK_TYPE_FILE_LIST);
    g_value_set_boxed(&v, fl);
    GdkContentProvider *prov[4];

    prov[0] = gdk_content_provider_new_for_value(&v);
    g_value_unset(&v);
    g_boxed_free(GDK_TYPE_FILE_LIST, fl);
    g_slist_free(sl);
    GBytes *b1 = g_bytes_new(gn->str, gn->len);
    GBytes *b2 = g_bytes_new(ul->str, ul->len);

    prov[1] = gdk_content_provider_new_for_bytes("x-special/gnome-copied-files", b1);
    prov[2] = gdk_content_provider_new_for_bytes("text/uri-list", b2);
    prov[3] = gdk_content_provider_new_typed(G_TYPE_STRING, tx->str);
    g_bytes_unref(b1);
    g_bytes_unref(b2);
    g_string_free(gn, TRUE);
    g_string_free(ul, TRUE);
    g_string_free(tx, TRUE);
    GdkContentProvider *u = gdk_content_provider_new_union(prov, 4);

    gdk_clipboard_set_content(clipboard(), u);
    g_object_unref(u);
}

gboolean fm_ops_clipboard_has_files(void)
{
    GdkClipboard *cb = clipboard();

    if (gdk_clipboard_is_local(cb) && clip_files != NULL)
    {
        return TRUE;
    }
    GdkContentFormats *f = gdk_clipboard_get_formats(cb);

    return gdk_content_formats_contain_mime_type(f, "x-special/gnome-copied-files") ||
           gdk_content_formats_contain_mime_type(f, "text/uri-list") ||
           gdk_content_formats_contain_gtype(f, GDK_TYPE_FILE_LIST);
}

typedef struct
{
    FmWindow *w;
    GFile *dest;
    GString *buf;
    GInputStream *stream;
    char *mime;
} PasteReq;

static void paste_free(PasteReq *r)
{
    g_object_unref(r->dest);
    g_string_free(r->buf, TRUE);
    g_clear_object(&r->stream);
    g_free(r->mime);
    g_free(r);
}

static void paste_finish(PasteReq *r)
{
    gboolean move = FALSE;
    GList *files = NULL;
    char **lines = g_strsplit(r->buf->str, "\n", -1);
    gboolean gnome = r->mime != NULL && strcmp(r->mime, "x-special/gnome-copied-files") == 0;

    for (int i = 0; lines[i] != NULL; i++)
    {
        char *line = g_strstrip(lines[i]);

        if (line[0] == '\0' || line[0] == '#')
        {
            continue;
        }
        if (gnome && i == 0)
        {
            move = strcmp(line, "cut") == 0;
            continue;
        }
        files = g_list_append(files, g_file_new_for_uri(line));
    }
    g_strfreev(lines);
    FmWindow *w = alive_window(r->w);

    if (w != NULL && files != NULL)
    {
        fm_ops_transfer(w, files, r->dest, move);
        if (move)
        {
            gdk_clipboard_set_content(clipboard(), NULL);
        }
    }
    g_list_free_full(files, g_object_unref);
    paste_free(r);
}

static void paste_chunk(GObject *src, GAsyncResult *res, gpointer data)
{
    PasteReq *r = data;
    GBytes *b = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, NULL);

    if (b != NULL && g_bytes_get_size(b) > 0 && r->buf->len < (1 << 20))
    {
        gsize n;
        const char *p = g_bytes_get_data(b, &n);

        g_string_append_len(r->buf, p, n);
        g_bytes_unref(b);
        g_input_stream_read_bytes_async(r->stream, 8192, G_PRIORITY_DEFAULT, NULL, paste_chunk, r);
        return;
    }
    if (b != NULL)
    {
        g_bytes_unref(b);
    }
    paste_finish(r);
}

static void paste_opened(GObject *src, GAsyncResult *res, gpointer data)
{
    PasteReq *r = data;
    const char *mime = NULL;
    GInputStream *s = gdk_clipboard_read_finish(GDK_CLIPBOARD(src), res, &mime, NULL);

    if (s == NULL)
    {
        paste_free(r);
        return;
    }
    r->stream = s;
    r->mime = g_strdup(mime);
    g_input_stream_read_bytes_async(s, 8192, G_PRIORITY_DEFAULT, NULL, paste_chunk, r);
}

void fm_ops_paste(FmWindow *w, GFile *dest)
{
    GdkClipboard *cb = clipboard();

    if (dest == NULL || fm_arch_block(w, dest))
    {
        return;
    }
    if (gdk_clipboard_is_local(cb) && clip_files != NULL)
    {
        fm_ops_transfer(w, clip_files, dest, clip_cut);
        if (clip_cut)
        {
            gdk_clipboard_set_content(cb, NULL);
            g_list_free_full(clip_files, g_object_unref);
            clip_files = NULL;
        }
        return;
    }
    static const char *const mimes[] = { "x-special/gnome-copied-files", "text/uri-list", NULL };
    PasteReq *r = g_new0(PasteReq, 1);

    r->w = w;
    r->dest = g_object_ref(dest);
    r->buf = g_string_new(NULL);
    gdk_clipboard_read_async(cb, (const char **)mimes, G_PRIORITY_DEFAULT, NULL, paste_opened, r);
}

/* ------------------------------------------------------- progress widget */
typedef struct
{
    GtkWidget *row;
    GtkWidget *label;
    GtkWidget *bar;
    guint id;
    gboolean seen;
} Row;

typedef struct
{
    GtkWidget *box;
    GtkWidget *empty;
    GList *rows; /* Row* */
    guint timer;
} ProgWidget;

static Job *job_by_id(guint id)
{
    for (GList *l = jobs; l != NULL; l = l->next)
    {
        if (((Job *)l->data)->id == id)
        {
            return l->data;
        }
    }
    return NULL;
}

static void on_cancel_clicked(GtkButton *b, gpointer data)
{
    Job *j = job_by_id(GPOINTER_TO_UINT(data));

    if (j != NULL)
    {
        g_cancellable_cancel(j->cancel);
    }
}

static const char *job_verb(Job *j)
{
    switch (j->kind)
    {
    case JOB_TRANSFER:
        return j->move ? "Moving" : "Copying";
    case JOB_TRASH:
        return "Moving to Trash";
    case JOB_DELETE:
        return "Deleting";
    case JOB_RESTORE:
        return "Restoring";
    case JOB_EMPTY_TRASH:
        return "Emptying Trash";
    }
    return "Working";
}

static gboolean prog_tick(gpointer data)
{
    ProgWidget *p = data;

    for (GList *l = p->rows; l != NULL; l = l->next)
    {
        ((Row *)l->data)->seen = FALSE;
    }
    for (GList *l = jobs; l != NULL; l = l->next)
    {
        Job *j = l->data;
        Row *row = NULL;

        for (GList *r = p->rows; r != NULL; r = r->next)
        {
            if (((Row *)r->data)->id == j->id)
            {
                row = r->data;
            }
        }
        if (row == NULL)
        {
            row = g_new0(Row, 1);
            row->id = j->id;
            row->row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_widget_add_css_class(row->row, "ops-row");
            GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

            row->label = gtk_label_new("");
            gtk_label_set_xalign(GTK_LABEL(row->label), 0);
            gtk_label_set_ellipsize(GTK_LABEL(row->label), PANGO_ELLIPSIZE_MIDDLE);
            gtk_label_set_max_width_chars(GTK_LABEL(row->label), 34);
            gtk_widget_set_hexpand(row->label, TRUE);
            GtkWidget *cancel = gtk_button_new_with_label("Cancel");

            gtk_widget_add_css_class(cancel, "sheet-btn");
            g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel_clicked), GUINT_TO_POINTER(j->id));
            gtk_box_append(GTK_BOX(top), row->label);
            gtk_box_append(GTK_BOX(top), cancel);
            row->bar = gtk_progress_bar_new();
            gtk_widget_add_css_class(row->bar, "ops-bar");
            gtk_box_append(GTK_BOX(row->row), top);
            gtk_box_append(GTK_BOX(row->row), row->bar);
            gtk_box_append(GTK_BOX(p->box), row->row);
            p->rows = g_list_append(p->rows, row);
        }
        row->seen = TRUE;
        g_mutex_lock(&j->lock);
        double frac = -1;

        if (j->total_bytes > 0)
        {
            frac = (double)(j->done_bytes + j->cur_bytes) / (double)j->total_bytes;
        }
        else if (j->total_items > 0)
        {
            frac = (double)j->done_items / (double)j->total_items;
        }
        char *text = g_strdup_printf("%s \"%s\"", job_verb(j), j->cur_name != NULL ? j->cur_name : "...");

        g_mutex_unlock(&j->lock);
        gtk_label_set_text(GTK_LABEL(row->label), text);
        g_free(text);
        if (frac >= 0)
        {
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(row->bar), CLAMP(frac, 0.0, 1.0));
        }
        else
        {
            gtk_progress_bar_pulse(GTK_PROGRESS_BAR(row->bar));
        }
    }
    for (GList *l = p->rows; l != NULL;)
    {
        Row *row = l->data;
        GList *next = l->next;

        if (!row->seen)
        {
            gtk_box_remove(GTK_BOX(p->box), row->row);
            p->rows = g_list_delete_link(p->rows, l);
            g_free(row);
        }
        l = next;
    }
    gtk_widget_set_visible(p->empty, p->rows == NULL);
    return G_SOURCE_CONTINUE;
}

static void prog_destroy(GtkWidget *w, gpointer data)
{
    ProgWidget *p = data;

    if (p->timer != 0)
    {
        g_source_remove(p->timer);
    }
    g_list_free_full(p->rows, g_free);
    g_free(p);
}

GtkWidget *fm_ops_progress_widget(void)
{
    ProgWidget *p = g_new0(ProgWidget, 1);

    p->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p->box, "ops-box");
    gtk_widget_set_size_request(p->box, 320, -1);
    p->empty = gtk_label_new("No active operations");
    gtk_widget_add_css_class(p->empty, "ops-empty");
    gtk_box_append(GTK_BOX(p->box), p->empty);
    g_signal_connect(p->box, "destroy", G_CALLBACK(prog_destroy), p);
    prog_tick(p);
    p->timer = g_timeout_add(150, prog_tick, p);
    return p->box;
}
