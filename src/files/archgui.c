/* archgui.c : archives as folders. Double click opens an archive: it is
 * extracted into a staging tree (see arcore.c) and the tab shows that tree.
 * Changes are written back by an autosave that works on a worker thread and
 * never touches the archive before the new copy is verified.
 *
 * Text files inside an archive open in Neovim, anything else previews with
 * Quick Look. */
#include "fm.h"

#include "arcore.h"

#include <glib-unix.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
    ST_CLEAN,
    ST_DIRTY,
    ST_SAVING,
    ST_FAILED
};

typedef struct
{
    ArcSession *s;
    gint64 sig;
    int state;
    gboolean busy;
    gint64 idle_since; /* ms, clean and unused */
    gint64 retry_at;
    gboolean gone;
} Held;

static GPtrArray *held;
static guint tick_id;

static Held *held_find(ArcSession *s)
{
    for (guint i = 0; held != NULL && i < held->len; i++)
    {
        Held *h = g_ptr_array_index(held, i);

        if (h->s == s)
        {
            return h;
        }
    }
    return NULL;
}

static gboolean window_alive(FmWindow *w)
{
    return g_list_find(fm_windows(), w) != NULL;
}

static void refresh_status_all(void)
{
    for (GList *l = fm_windows(); l != NULL; l = l->next)
    {
        fm_window_status_refresh(l->data);
    }
}

static char *native_path(GFile *f)
{
    return g_file_is_native(f) ? g_file_get_path(f) : NULL;
}

/* ------------------------------------------------------------ lookups */
static ArcSession *session_for(GFile *f)
{
    char *p = native_path(f);
    ArcSession *s = p != NULL ? arc_live_for_tree(p) : NULL;

    g_free(p);
    return s;
}

gboolean fm_arch_in_archive(GFile *f)
{
    return session_for(f) != NULL;
}

gboolean fm_arch_block(FmWindow *w, GFile *f)
{
    ArcSession *s = f != NULL ? session_for(f) : NULL;

    if (s != NULL && !s->editable)
    {
        char *m = g_strdup_printf("%s is read only: %s", s->name, s->ro_reason != NULL ? s->ro_reason : "");

        fm_toast(w, m);
        g_free(m);
        return TRUE;
    }
    return FALSE;
}

gboolean fm_arch_block_list(FmWindow *w, GList *files)
{
    for (GList *l = files; l != NULL; l = l->next)
    {
        if (fm_arch_block(w, l->data))
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* ------------------------------------------------- path bar, title, status */
GList *fm_arch_path_chain(GFile *dir)
{
    ArcSession *s = session_for(dir);
    GList *chain = NULL;
    char *p;
    GFile *f;
    GFile *home;

    if (s == NULL)
    {
        return NULL;
    }
    p = g_file_get_path(dir);
    f = g_file_new_for_path(p);
    g_free(p);
    /* inside the archive, deepest first, until the tree root */
    for (;;)
    {
        char *fp = g_file_get_path(f);
        gboolean root = strcmp(fp, s->tree) == 0;

        g_free(fp);
        if (root)
        {
            g_object_set_data_full(G_OBJECT(f), "fm-label", g_strdup(s->name), g_free);
            g_object_set_data(G_OBJECT(f), "fm-glyph", (gpointer) "\U000f05c4");
            chain = g_list_prepend(chain, f);
            break;
        }
        chain = g_list_prepend(chain, f);
        f = g_file_get_parent(f);
        if (f == NULL)
        {
            g_list_free_full(chain, g_object_unref);
            return NULL;
        }
    }
    /* the folders the archive lies in */
    home = g_file_new_for_path(g_get_home_dir());
    {
        GFile *src = g_file_new_for_path(s->source);

        f = g_file_get_parent(src);
        g_object_unref(src);
    }
    while (f != NULL)
    {
        chain = g_list_prepend(chain, f);
        if (g_file_equal(f, home))
        {
            break;
        }
        f = g_file_get_parent(f);
    }
    g_object_unref(home);
    return chain;
}

char *fm_arch_title(GFile *dir)
{
    ArcSession *s = session_for(dir);
    char *p;
    char *res = NULL;

    if (s == NULL)
    {
        return NULL;
    }
    p = g_file_get_path(dir);
    if (p != NULL && strcmp(p, s->tree) == 0)
    {
        res = g_strdup(s->name);
    }
    g_free(p);
    return res;
}

GFile *fm_arch_root_source(GFile *dir)
{
    ArcSession *s = session_for(dir);
    char *p;
    GFile *res = NULL;

    if (s == NULL)
    {
        return NULL;
    }
    p = g_file_get_path(dir);
    if (p != NULL && strcmp(p, s->tree) == 0)
    {
        res = g_file_new_for_path(s->source);
    }
    g_free(p);
    return res;
}

char *fm_arch_display_path(GFile *f)
{
    ArcSession *s = session_for(f);
    char *p;
    char *inner;
    char *res = NULL;

    if (s == NULL)
    {
        return NULL;
    }
    p = g_file_get_path(f);
    inner = arc_inner_path(s, p);
    if (inner != NULL)
    {
        GFile *src = g_file_new_for_path(s->source);
        char *base = fm_display_path(src);

        res = inner[0] != '\0' ? g_strdup_printf("%s/%s", base, inner) : g_strdup(base);
        g_free(base);
        g_object_unref(src);
    }
    g_free(inner);
    g_free(p);
    return res;
}

char *fm_arch_status(GFile *dir)
{
    ArcSession *s = session_for(dir);
    Held *h;

    if (s == NULL)
    {
        return NULL;
    }
    if (!s->editable)
    {
        return g_strdup_printf("archive, read only: %s", s->ro_reason != NULL ? s->ro_reason : "");
    }
    h = held_find(s);
    if (h == NULL || h->state == ST_CLEAN)
    {
        return g_strdup("archive, all changes saved");
    }
    if (h->state == ST_DIRTY)
    {
        return g_strdup("archive, saving soon");
    }
    if (h->state == ST_SAVING)
    {
        return g_strdup("archive, saving...");
    }
    return g_strdup("archive, could not save (edits are kept)");
}

/* ------------------------------------------------------------ autosave */
typedef struct
{
    Held *h;
    ArcDiff diff;
    gboolean editors;
    gboolean ok;
    char *err;
    ArcSaved saved;
    ArcErr code;
    GTaskThreadFunc fn;
} Job;

static void job_free(Job *j)
{
    g_free(j->diff.example);
    g_free(j->err);
    arc_saved_clear(&j->saved);
    g_free(j);
}

static void scan_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    Job *j = data;
    GError *err = NULL;

    j->ok = arc_scan(j->h->s, &j->diff, &err);
    if (j->ok && !j->diff.dirty)
    {
        j->editors = arc_editors_active(j->h->s);
    }
    if (err != NULL)
    {
        j->err = g_strdup(err->message);
        g_error_free(err);
    }
    g_task_return_boolean(task, TRUE);
}

static void save_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    Job *j = data;
    GError *err = NULL;

    j->ok = arc_save(j->h->s, &j->saved, &err);
    if (err != NULL)
    {
        j->code = err->code;
        j->err = g_strdup(err->message);
        g_error_free(err);
    }
    g_task_return_boolean(task, TRUE);
}

static void release_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    Job *j = data;

    j->ok = arc_release_tree(j->h->s);
    g_task_return_boolean(task, TRUE);
}

static void on_job_done(GObject *src, GAsyncResult *res, gpointer data);

static void start_job(Held *h, GTaskThreadFunc fn)
{
    Job *j = g_new0(Job, 1);
    GTask *t = g_task_new(NULL, NULL, on_job_done, j);

    j->h = h;
    j->fn = fn;
    h->busy = TRUE;
    g_task_set_task_data(t, j, NULL);
    g_task_set_check_cancellable(t, FALSE);
    g_task_run_in_thread(t, fn);
    g_object_unref(t);
}

static gint64 sig_of(const ArcDiff *d)
{
    gint64 sg = (gint64)d->n_added * 1000003 + (gint64)d->n_removed * 10007 + (gint64)d->n_modified * 101;

    if (d->example != NULL)
    {
        sg += g_str_hash(d->example);
    }
    return sg | 1;
}

static void on_job_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Job *j = data;
    Held *h = j->h;
    GTaskThreadFunc fn = j->fn;
    gint64 now = g_get_monotonic_time() / 1000;

    h->busy = FALSE;
    if (fn == scan_thread)
    {
        if (!j->ok)
        {
            h->state = ST_FAILED;
        }
        else if (j->diff.dirty)
        {
            gint64 sg = sig_of(&j->diff);

            h->idle_since = 0;
            if (h->sig == sg && now >= h->retry_at)
            {
                h->state = ST_SAVING;
                start_job(h, save_thread);
            }
            else
            {
                if (h->state != ST_FAILED || h->sig != sg)
                {
                    h->state = ST_DIRTY;
                }
                h->sig = sg;
            }
        }
        else
        {
            h->sig = 0;
            h->state = ST_CLEAN;
            if (fm_window_uses_path(h->s->tree) || j->editors)
            {
                h->idle_since = 0;
            }
            else if (h->idle_since == 0)
            {
                h->idle_since = now;
            }
            else if (now - h->idle_since > 10 * 60 * 1000)
            {
                start_job(h, release_thread);
            }
        }
    }
    else if (fn == save_thread)
    {
        if (j->ok)
        {
            h->state = ST_CLEAN;
            h->sig = 0;
            if (j->saved.copy)
            {
                char *m = g_strdup_printf("%s was changed by something else. Your edits were saved as %s", h->s->name,
                                          j->saved.path != NULL ? strrchr(j->saved.path, '/') + 1 : "a copy");

                fm_toast(fm_windows() != NULL ? fm_windows()->data : NULL, m);
                g_free(m);
            }
        }
        else
        {
            char *m = g_strdup_printf("Could not save changes to %s: %s. Your edits are kept.", h->s->name,
                                      j->err != NULL ? j->err : "error");

            h->state = ST_FAILED;
            h->retry_at = now + 30 * 1000;
            if (fm_windows() != NULL)
            {
                fm_toast(fm_windows()->data, m);
            }
            g_free(m);
        }
        refresh_status_all();
    }
    else
    {
        if (j->ok)
        {
            h->gone = TRUE;
        }
        h->idle_since = 0;
    }
    job_free(j);
}

static gboolean tick(gpointer data)
{
    guint i = 0;

    while (held != NULL && i < held->len)
    {
        Held *h = g_ptr_array_index(held, i);

        if (h->gone && !h->busy)
        {
            g_ptr_array_remove_index(held, i);
            arc_unref(h->s);
            g_free(h);
            continue;
        }
        if (!h->busy && h->s->editable)
        {
            start_job(h, scan_thread);
        }
        else if (!h->busy)
        {
            /* read only: nothing to save, but still let the tree go when nobody looks at it */
            gint64 now = g_get_monotonic_time() / 1000;

            if (fm_window_uses_path(h->s->tree))
            {
                h->idle_since = 0;
            }
            else if (h->idle_since == 0)
            {
                h->idle_since = now;
            }
            else if (now - h->idle_since > 10 * 60 * 1000)
            {
                start_job(h, release_thread);
            }
        }
        i++;
    }
    if (held == NULL || held->len == 0)
    {
        tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    refresh_status_all();
    return G_SOURCE_CONTINUE;
}

static void hold(ArcSession *s)
{
    Held *h;

    if (held == NULL)
    {
        held = g_ptr_array_new();
    }
    h = held_find(s);
    if (h != NULL)
    {
        h->gone = FALSE;
        h->idle_since = 0;
        arc_unref(s); /* we already own one reference */
        return;
    }
    h = g_new0(Held, 1);
    h->s = s;
    g_ptr_array_add(held, h);
    if (tick_id == 0)
    {
        tick_id = g_timeout_add(3000, tick, NULL);
    }
}

void fm_arch_flush_all(void)
{
    if (tick_id != 0)
    {
        g_source_remove(tick_id);
        tick_id = 0;
    }
    for (guint i = 0; held != NULL && i < held->len; i++)
    {
        Held *h = g_ptr_array_index(held, i);
        GError *err = NULL;

        if (h->s->editable && !arc_save(h->s, NULL, &err))
        {
            g_printerr("macglass-files: could not save %s: %s (edits kept in %s)\n", h->s->source,
                       err != NULL ? err->message : "?", h->s->tree);
        }
        g_clear_error(&err);
    }
}

/* ------------------------------------------------------------- opening */
typedef struct
{
    FmWindow *w;
    char *path;
    char *inner; /* where to go inside, or NULL */
    gboolean new_tab;
    ArcSession *s;
    char *err;
    ArcErr code;
    GFile *file;
    gint64 last_pct;
    gboolean fallback; /* open normally when it is not an archive */
} OpenReq;

static void open_req_free(OpenReq *r)
{
    g_free(r->path);
    g_free(r->inner);
    g_free(r->err);
    g_clear_object(&r->file);
    g_free(r);
}

typedef struct
{
    OpenReq *r;
    gint64 done;
    gint64 total;
} Prog;

static gboolean prog_idle(gpointer data)
{
    Prog *p = data;

    if (window_alive(p->r->w))
    {
        char *n = g_path_get_basename(p->r->path);
        char *m = g_strdup_printf("Opening %s... %d%%", n, p->total > 0 ? (int)(p->done * 100 / p->total) : 0);

        fm_toast(p->r->w, m);
        g_free(n);
        g_free(m);
    }
    g_free(p);
    return G_SOURCE_REMOVE;
}

static void on_progress(gint64 done, gint64 total, gpointer data)
{
    OpenReq *r = data;
    gint64 pct = total > 0 ? done * 20 / total : 0; /* every 5 percent */

    if (total < 24 * 1024 * 1024 || pct == r->last_pct)
    {
        return;
    }
    r->last_pct = pct;
    Prog *p = g_new0(Prog, 1);

    p->r = r;
    p->done = done;
    p->total = total;
    g_idle_add(prog_idle, p);
}

static void open_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    OpenReq *r = data;
    GError *err = NULL;

    r->s = arc_open(r->path, on_progress, r, NULL, &err);
    if (r->s == NULL && err != NULL)
    {
        r->err = g_strdup(err->message);
        r->code = err->code;
    }
    g_clear_error(&err);
    g_task_return_boolean(task, TRUE);
}

static void on_open_done(GObject *src, GAsyncResult *res, gpointer data)
{
    OpenReq *r = data;

    if (!window_alive(r->w))
    {
        if (r->s != NULL)
        {
            hold(r->s);
        }
        open_req_free(r);
        return;
    }
    if (r->s == NULL)
    {
        if (r->code == ARC_ERR_FORMAT && r->fallback)
        {
            fm_window_launch_default(r->w, r->file);
        }
        else
        {
            char *n = g_path_get_basename(r->path);
            char *m = g_strdup_printf("Could not open %s: %s", n, r->err != NULL ? r->err : "error");

            fm_toast(r->w, m);
            g_free(n);
            g_free(m);
        }
    }
    else
    {
        ArcSession *s = r->s;
        GFile *target;
        char *tp = r->inner != NULL && r->inner[0] != '\0' ? g_build_filename(s->tree, r->inner, NULL) : NULL;

        if (tp != NULL && !g_file_test(tp, G_FILE_TEST_IS_DIR))
        {
            g_free(tp);
            tp = NULL;
        }
        target = g_file_new_for_path(tp != NULL ? tp : s->tree);
        hold(s);
        fm_window_open_dir(r->w, target, r->new_tab);
        if (s->resumed)
        {
            fm_toast(r->w, "Restored your unsaved changes in this archive");
        }
        else if (!s->editable)
        {
            char *m = g_strdup_printf("Read only: %s", s->ro_reason != NULL ? s->ro_reason : "");

            fm_toast(r->w, m);
            g_free(m);
        }
        g_object_unref(target);
        g_free(tp);
    }
    open_req_free(r);
}

static void start_open(FmWindow *w, const char *path, const char *inner, gboolean new_tab, gboolean fallback)
{
    OpenReq *r = g_new0(OpenReq, 1);
    GTask *t = g_task_new(NULL, NULL, on_open_done, r);
    char *n = g_path_get_basename(path);
    char *m = g_strdup_printf("Opening %s...", n);

    r->w = w;
    r->path = g_strdup(path);
    r->inner = g_strdup(inner);
    r->new_tab = new_tab;
    r->fallback = fallback;
    r->file = g_file_new_for_path(path);
    r->last_pct = -1;
    fm_toast(w, m);
    g_free(m);
    g_free(n);
    g_task_set_task_data(t, r, NULL);
    g_task_run_in_thread(t, open_thread);
    g_object_unref(t);
}

void fm_arch_open_file(FmWindow *w, GFile *f, gboolean new_tab)
{
    char *p = native_path(f);

    if (p == NULL)
    {
        fm_toast(w, "Archives on servers cannot be browsed directly. Copy it to this computer first.");
        return;
    }
    start_open(w, p, NULL, new_tab, FALSE);
    g_free(p);
}

/* a history entry that points into a tree that was cleaned up: open the archive again */
gboolean fm_arch_stale(FmWindow *w, GFile *dir)
{
    char *p = native_path(dir);
    char *inner = NULL;
    char *src;
    gboolean handled = FALSE;

    if (p == NULL)
    {
        return FALSE;
    }
    if (!g_str_has_prefix(p, arc_state_root()) || g_file_test(p, G_FILE_TEST_EXISTS))
    {
        g_free(p);
        return FALSE;
    }
    src = arc_source_for_path(p, &inner);
    if (src != NULL && g_file_test(src, G_FILE_TEST_IS_REGULAR))
    {
        start_open(w, src, inner, FALSE, FALSE);
        handled = TRUE;
    }
    g_free(src);
    g_free(inner);
    g_free(p);
    return handled;
}

/* ------------------------------------------------------- files inside */
static gboolean sniff_text(GFile *f, gint64 size)
{
    char *p = native_path(f);
    FILE *fp;
    guint8 buf[8192];
    size_t n;
    gboolean ok = TRUE;

    if (p == NULL || size > 8 * 1024 * 1024)
    {
        g_free(p);
        return FALSE;
    }
    fp = fopen(p, "rb");
    g_free(p);
    if (fp == NULL)
    {
        return FALSE;
    }
    n = fread(buf, 1, sizeof buf, fp);
    fclose(fp);
    for (size_t i = 0; i < n; i++)
    {
        if (buf[i] == 0)
        {
            ok = FALSE;
            break;
        }
    }
    if (ok && !g_utf8_validate((char *)buf, (gssize)n, NULL))
    {
        /* a multi byte character cut at the end of the sample is fine */
        const char *end = NULL;

        g_utf8_validate((char *)buf, (gssize)n, &end);
        ok = n == sizeof buf && (char *)buf + n - end < 4;
    }
    return ok;
}

static gboolean is_editable_text(GFile *f, GFileInfo *info)
{
    const char *ct = g_file_info_get_content_type(info);

    if (ct != NULL && (g_content_type_is_a(ct, "image/*") || g_content_type_is_a(ct, "audio/*") ||
                       g_content_type_is_a(ct, "video/*") || g_content_type_is_a(ct, "application/pdf")))
    {
        return FALSE;
    }
    if (fm_file_is_texty(info))
    {
        return TRUE;
    }
    return sniff_text(f, g_file_info_get_size(info));
}

gboolean fm_arch_activate(FmWindow *w, GFile *f, GFileInfo *info, gboolean new_tab)
{
    ArcSession *s = session_for(f);

    if (s != NULL)
    {
        if (is_editable_text(f, info))
        {
            char *p = native_path(f);
            char *dir = g_path_get_dirname(p);

            mg_spawn("kitty", "--directory", dir, "-e", "nvim", p, NULL);
            g_free(dir);
            g_free(p);
        }
        else
        {
            /* images and the like: preview only, no external program */
            if (!fm_quicklook_active(w))
            {
                fm_quicklook_toggle(w);
            }
        }
        return TRUE;
    }
    if (g_file_is_native(f) && info != NULL && g_file_info_get_file_type(info) == G_FILE_TYPE_REGULAR)
    {
        const char *name = g_file_info_get_name(info);

        if (name != NULL && arc_name_browsable(name))
        {
            char *p = g_file_get_path(f);

            start_open(w, p, NULL, new_tab, TRUE);
            g_free(p);
            return TRUE;
        }
    }
    return FALSE;
}

/* ------------------------------------------------------------ recovery */
typedef struct
{
    FmWindow *w;
    GPtrArray *orphans;
    guint pos;
} Recovery;

static void recovery_next(Recovery *rc);

typedef struct
{
    Recovery *rc;
    ArcOrphan *o;
    int action; /* 0 discard (kept aside), 1 keep as folder, 2 save */
    gboolean ok;
    char *msg;
    char *path;
} RecAct;

static void rec_act_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    RecAct *a = data;
    GError *err = NULL;
    ArcSession *s = arc_adopt(a->o->id, &err);

    if (s == NULL)
    {
        a->msg = g_strdup(err != NULL ? err->message : "Cannot open the session");
    }
    else if (a->action == 2)
    {
        ArcSaved sv = { 0 };

        a->ok = arc_save(s, &sv, &err);
        if (a->ok)
        {
            a->path = g_strdup(sv.path);
            a->msg = g_strdup_printf("Saved your changes to %s%s", s->name, sv.copy ? " as a copy, because the archive had changed" : "");
        }
        else
        {
            a->msg = g_strdup_printf("Could not save: %s. Nothing was lost; the edits are still kept.",
                                     err != NULL ? err->message : "error");
        }
        arc_saved_clear(&sv);
        arc_unref(s);
    }
    else
    {
        char *dest;
        char *parent;

        if (a->action == 1)
        {
            parent = g_path_get_dirname(s->source);
        }
        else
        {
            parent = g_build_filename(arc_backup_root(), s->id, "discarded", NULL);
            g_mkdir_with_parents(parent, 0700);
        }
        a->ok = arc_keep_tree(s, parent, &dest, &err);
        if (a->ok)
        {
            a->path = dest;
            a->msg = g_strdup(a->action == 1 ? "Your edited files are in a folder next to the archive"
                                             : "Edits were set aside in the backup folder");
        }
        else
        {
            a->msg = g_strdup_printf("Could not move the files: %s", err != NULL ? err->message : "error");
        }
        g_free(parent);
        arc_unref(s);
    }
    g_clear_error(&err);
    g_task_return_boolean(task, TRUE);
}

static void on_rec_act_done(GObject *src, GAsyncResult *res, gpointer data)
{
    RecAct *a = data;
    Recovery *rc = a->rc;

    if (window_alive(rc->w))
    {
        fm_toast(rc->w, a->msg != NULL ? a->msg : "Done");
        if (a->ok && a->action == 1 && a->path != NULL)
        {
            GFile *d = g_file_new_for_path(a->path);

            fm_window_open_dir(rc->w, d, TRUE);
            g_object_unref(d);
        }
    }
    g_free(a->msg);
    g_free(a->path);
    g_free(a);
    rc->pos++;
    recovery_next(rc);
}

static void on_rec_choice(int button, const char *text, gboolean checked, gpointer data)
{
    Recovery *rc = data;
    ArcOrphan *o = g_ptr_array_index(rc->orphans, rc->pos);

    if (button < 0)
    {
        /* Escape: decide later, the edits stay where they are */
        rc->pos++;
        recovery_next(rc);
        return;
    }
    RecAct *a = g_new0(RecAct, 1);
    GTask *t = g_task_new(NULL, NULL, on_rec_act_done, a);

    a->rc = rc;
    a->o = o;
    a->action = button == 0 ? 0 : button == 1 ? 1 : 2;
    g_task_set_task_data(t, a, NULL);
    g_task_run_in_thread(t, rec_act_thread);
    g_object_unref(t);
}

static void recovery_next(Recovery *rc)
{
    if (!window_alive(rc->w) || rc->pos >= rc->orphans->len)
    {
        g_ptr_array_free(rc->orphans, TRUE);
        g_free(rc);
        return;
    }
    ArcOrphan *o = g_ptr_array_index(rc->orphans, rc->pos);
    char *name = g_path_get_basename(o->source);
    char *msg = g_strdup_printf(
        "Files closed before your changes to %s were saved (%d added, %d changed, %d removed).%s\n\n"
        "Nothing was lost. Save puts the changes into the archive (a backup of the old one is kept). "
        "Set Aside keeps the edited files in the backup folder.",
        name, o->diff.n_added, o->diff.n_modified, o->diff.n_removed,
        o->source_changed ? "\n\nThe archive itself was changed by something else in the meantime, so saving creates a copy next to it." : "");
    static const char *const buttons[] = { "Set Aside", "Keep as Folder", "Save to Archive", NULL };

    fm_sheet(rc->w, "Unsaved archive changes", msg, NULL, FALSE, NULL, buttons, -1, on_rec_choice, rc);
    g_free(name);
    g_free(msg);
}

static void recover_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    arc_gc(30);
    g_task_return_pointer(task, arc_orphans(), NULL);
}

static void on_recover_done(GObject *src, GAsyncResult *res, gpointer data)
{
    GPtrArray *orphans = g_task_propagate_pointer(G_TASK(res), NULL);
    FmWindow *w = data;

    if (orphans == NULL || orphans->len == 0 || !window_alive(w))
    {
        if (orphans != NULL)
        {
            g_ptr_array_free(orphans, TRUE);
        }
        return;
    }
    Recovery *rc = g_new0(Recovery, 1);

    rc->w = w;
    rc->orphans = orphans;
    recovery_next(rc);
}

void fm_arch_startup(FmWindow *w)
{
    static gboolean done;

    if (done)
    {
        return;
    }
    done = TRUE;
    GTask *t = g_task_new(NULL, NULL, on_recover_done, w);

    g_task_run_in_thread(t, recover_thread);
    g_object_unref(t);
}

static gboolean on_term(gpointer data)
{
    g_application_quit(G_APPLICATION(fm_app()));
    return G_SOURCE_REMOVE;
}

void fm_arch_init(void)
{
    /* a polite kill (pkill, logout) still saves everything */
    g_unix_signal_add(SIGTERM, on_term, NULL);
    g_unix_signal_add(SIGHUP, on_term, NULL);
    g_unix_signal_add(SIGINT, on_term, NULL);
    {
        char *conf = g_build_filename(g_get_user_config_dir(), "macglass", "archive-formats.conf", NULL);
        char *text = NULL;

        if (g_file_get_contents(conf, &text, NULL, NULL))
        {
            char **lines = g_strsplit(text, "\n", -1);

            for (int i = 0; lines[i] != NULL; i++)
            {
                g_strstrip(lines[i]);
                if (lines[i][0] != '\0' && lines[i][0] != '#')
                {
                    arc_add_extension(lines[i]);
                }
            }
            g_strfreev(lines);
            g_free(text);
        }
        g_free(conf);
    }
}
