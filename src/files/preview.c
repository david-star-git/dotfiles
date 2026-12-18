/* preview.c : Quick Look. Space opens a large preview of the selected item
 * over the window, arrows move through the folder, Space or Escape closes. */
#include "fm.h"

#include "arcore.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <string.h>

#define QL_TEXT_MAX 65536

typedef struct
{
    FmWindow *w;
    GtkWidget *backdrop;
    GtkWidget *title;
    GtkWidget *subtitle;
    GtkWidget *body; /* GtkBox that holds the current content */
    GFileInfo *info;
    guint thumb;
    GCancellable *cancel;
    guint gen; /* bumped on every change so late async results are ignored */
} Ql;

static Ql *ql_of(FmWindow *w)
{
    return g_object_get_data(G_OBJECT(fm_window_overlay(w)), "fm-ql");
}

gboolean fm_quicklook_active(FmWindow *w)
{
    return ql_of(w) != NULL;
}

static void ql_stop_work(Ql *q)
{
    fm_thumb_cancel(q->thumb);
    q->thumb = 0;
    if (q->cancel != NULL)
    {
        g_cancellable_cancel(q->cancel);
        g_clear_object(&q->cancel);
    }
    q->gen++;
}

static void ql_free(gpointer data)
{
    Ql *q = data;

    ql_stop_work(q);
    g_clear_object(&q->info);
    g_free(q);
}

void fm_quicklook_close(FmWindow *w)
{
    Ql *q = ql_of(w);

    if (q == NULL)
    {
        return;
    }
    GtkWidget *back = q->backdrop;

    g_object_set_data(G_OBJECT(fm_window_overlay(w)), "fm-ql", NULL); /* frees q */
    gtk_overlay_remove_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);
    if (fm_window_current_tab(w) != NULL)
    {
        fm_tab_grab_focus(fm_window_current_tab(w));
    }
}

/* ------------------------------------------------------------ content */
static void body_set(Ql *q, GtkWidget *child)
{
    fm_clear_children(q->body);
    gtk_widget_set_hexpand(child, TRUE);
    gtk_widget_set_vexpand(child, TRUE);
    gtk_box_append(GTK_BOX(q->body), child);
}

static void show_icon(Ql *q, const char *note)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *img = gtk_image_new();
    GIcon *icon = q->info != NULL ? g_file_info_get_icon(q->info) : NULL;

    if (icon != NULL)
    {
        gtk_image_set_from_gicon(GTK_IMAGE(img), icon);
    }
    else
    {
        gtk_image_set_from_icon_name(GTK_IMAGE(img), "text-x-generic");
    }
    gtk_image_set_pixel_size(GTK_IMAGE(img), 128);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), img);
    if (note != NULL)
    {
        GtkWidget *l = gtk_label_new(note);

        gtk_widget_add_css_class(l, "ql-note");
        gtk_box_append(GTK_BOX(box), l);
    }
    body_set(q, box);
}

static void on_big_thumb(GdkTexture *tex, gpointer data)
{
    Ql *q = data;
    GtkWidget *pic = gtk_picture_new_for_paintable(GDK_PAINTABLE(tex));

    q->thumb = 0;
    gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
    gtk_widget_add_css_class(pic, "ql-picture");
    body_set(q, pic);
}

typedef struct
{
    Ql *q;
    guint gen;
    GCancellable *cancel; /* cancelled whenever q changes or is freed: check before touching q */
} TextReq;

static gboolean looks_binary(const guint8 *d, gsize n)
{
    for (gsize i = 0; i < n; i++)
    {
        if (d[i] == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static void on_text_read(GObject *src, GAsyncResult *res, gpointer data)
{
    TextReq *tr = data;
    GBytes *b = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, NULL);

    if (g_cancellable_is_cancelled(tr->cancel))
    {
        g_clear_pointer(&b, g_bytes_unref);
        g_input_stream_close_async(G_INPUT_STREAM(src), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
        g_object_unref(src);
        g_object_unref(tr->cancel);
        g_free(tr);
        return;
    }
    if (b != NULL && tr->q->gen == tr->gen && tr->q->backdrop != NULL)
    {
        gsize n;
        const guint8 *d = g_bytes_get_data(b, &n);

        if (looks_binary(d, n))
        {
            show_icon(tr->q, "No preview for this file");
        }
        else
        {
            char *txt = g_utf8_make_valid((const char *)d, (gssize)n);
            GtkWidget *tv = gtk_text_view_new();
            GtkWidget *sw = gtk_scrolled_window_new();

            gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
            gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
            gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
            gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 14);
            gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 14);
            gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_widget_set_focusable(tv, FALSE);
            gtk_widget_add_css_class(tv, "ql-text");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), txt, -1);
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
            gtk_widget_set_focusable(sw, FALSE);
            body_set(tr->q, sw);
            g_free(txt);
        }
    }
    else if (tr->q->gen == tr->gen)
    {
        show_icon(tr->q, "Can't read this file");
    }
    g_clear_pointer(&b, g_bytes_unref);
    g_input_stream_close_async(G_INPUT_STREAM(src), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
    g_object_unref(src);
    g_object_unref(tr->cancel);
    g_free(tr);
}

static void on_text_open(GObject *src, GAsyncResult *res, gpointer data)
{
    TextReq *tr = data;
    GFileInputStream *in = g_file_read_finish(G_FILE(src), res, NULL);
    gboolean stale = g_cancellable_is_cancelled(tr->cancel);

    if (in == NULL || stale)
    {
        if (in != NULL)
        {
            g_object_unref(in);
        }
        else if (!stale)
        {
            show_icon(tr->q, "Can't read this file");
        }
        g_object_unref(tr->cancel);
        g_free(tr);
        return;
    }
    g_input_stream_read_bytes_async(G_INPUT_STREAM(in), QL_TEXT_MAX, G_PRIORITY_DEFAULT, tr->q->cancel,
                                    on_text_read, tr);
}

static gboolean is_text_type(const char *ct)
{
    static const char *const extra[] = { "application/json", "application/xml", "application/javascript",
                                         "application/x-shellscript", "application/x-yaml", "application/toml",
                                         "application/x-desktop", "application/x-perl", "application/x-ruby",
                                         "application/sql", "application/x-php", "application/x-subrip",
                                         "application/x-docbook+xml", "application/x-wine-extension-ini", NULL };

    if (ct == NULL)
    {
        return FALSE;
    }
    if (g_content_type_is_a(ct, "text/plain"))
    {
        return TRUE;
    }
    for (int i = 0; extra[i] != NULL; i++)
    {
        if (g_content_type_is_a(ct, extra[i]))
        {
            return TRUE;
        }
    }
    return g_str_has_prefix(ct, "text/");
}

/* ---------------------------------------------- archive and folder listings */
typedef struct
{
    Ql *q;
    guint gen;
    GCancellable *cancel;
    char *path;
    gboolean dir;
    char *text;
} ListReq;

typedef struct
{
    gint64 budget;
    gint64 until;
    gint64 files;
    gint64 dirs;
    gint64 bytes;
    gboolean cut;
} Walk;

static void walk_dir(const char *path, Walk *wk)
{
    DIR *d = opendir(path);
    struct dirent *de;

    if (d == NULL)
    {
        return;
    }
    while ((de = readdir(d)) != NULL)
    {
        struct stat st;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
        {
            continue;
        }
        if (wk->budget-- <= 0 || g_get_monotonic_time() > wk->until)
        {
            wk->cut = TRUE;
            break;
        }
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        {
            continue;
        }
        if (S_ISDIR(st.st_mode))
        {
            char *c = g_build_filename(path, de->d_name, NULL);

            wk->dirs++;
            walk_dir(c, wk);
            g_free(c);
        }
        else
        {
            wk->files++;
            wk->bytes += st.st_size;
        }
        if (wk->cut)
        {
            break;
        }
    }
    closedir(d);
}

typedef struct
{
    char *name;
    gint64 size;
    gboolean dir;
} Row;

static int cmp_row(gconstpointer a, gconstpointer b)
{
    const Row *x = *(Row *const *)a;
    const Row *y = *(Row *const *)b;

    if (x->dir != y->dir)
    {
        return x->dir ? -1 : 1;
    }
    return g_utf8_collate(x->name, y->name);
}

static void rows_text(GString *out, GPtrArray *rows, guint max)
{
    guint shown = MIN(rows->len, max);
    int width = 0;

    for (guint i = 0; i < shown; i++)
    {
        Row *r = g_ptr_array_index(rows, i);
        int n = (int)g_utf8_strlen(r->name, -1) + (r->dir ? 1 : 0);

        width = MAX(width, MIN(n, 70));
    }
    for (guint i = 0; i < shown; i++)
    {
        Row *r = g_ptr_array_index(rows, i);
        char *sz = r->dir ? g_strdup("") : fm_format_size(r->size);
        int n = (int)g_utf8_strlen(r->name, -1) + (r->dir ? 1 : 0);

        g_string_append_printf(out, "%s%s%*s  %s\n", r->name, r->dir ? "/" : "", MAX(0, width - n), "", sz);
        g_free(sz);
    }
    if (rows->len > shown)
    {
        g_string_append_printf(out, "\n... and %u more not shown\n", rows->len - shown);
    }
}

static void row_free(gpointer p)
{
    Row *r = p;

    g_free(r->name);
    g_free(r);
}

static char *plural(gint64 n, const char *one, const char *many)
{
    return g_strdup_printf("%" G_GINT64_FORMAT " %s", n, n == 1 ? one : many);
}

static char *build_dir_text(const char *path)
{
    GPtrArray *rows = g_ptr_array_new_with_free_func(row_free);
    GDir *d = g_dir_open(path, 0, NULL);
    const char *n;
    Walk wk = { .budget = 30000, .until = g_get_monotonic_time() + 1200 * 1000 };
    GString *out = g_string_new(NULL);
    char *a;
    char *b;
    char *sz;

    if (d == NULL)
    {
        g_ptr_array_free(rows, TRUE);
        g_string_free(out, TRUE);
        return g_strdup("Can't read this folder");
    }
    while ((n = g_dir_read_name(d)) != NULL)
    {
        struct stat st;
        char *full = g_build_filename(path, n, NULL);
        Row *r;

        if (lstat(full, &st) == 0)
        {
            r = g_new0(Row, 1);
            r->name = g_filename_display_name(n);
            r->dir = S_ISDIR(st.st_mode);
            r->size = st.st_size;
            g_ptr_array_add(rows, r);
        }
        g_free(full);
    }
    g_dir_close(d);
    walk_dir(path, &wk);
    a = plural(wk.files, "file", "files");
    b = plural(wk.dirs, "folder", "folders");
    sz = fm_format_size(wk.bytes);
    g_string_append_printf(out, "%s%s, %s\n%s in total%s\n\n", wk.cut ? "At least " : "", a, b, sz,
                           wk.cut ? " so far (large folder, scan stopped early)" : "");
    g_free(a);
    g_free(b);
    g_free(sz);
    g_ptr_array_sort(rows, cmp_row);
    if (rows->len == 0)
    {
        g_string_append(out, "Empty folder\n");
    }
    rows_text(out, rows, 400);
    g_ptr_array_free(rows, TRUE);
    return g_string_free(out, FALSE);
}

static char *build_archive_text(const char *path)
{
    GError *err = NULL;
    ArcListing *l = arc_list(path, 500, 1500, &err);
    GString *out = g_string_new(NULL);
    GPtrArray *rows;
    char *a;
    char *b;
    char *sz;

    if (l == NULL)
    {
        char *m = g_strdup_printf("Can't read this archive: %s", err != NULL ? err->message : "unknown format");

        g_clear_error(&err);
        g_string_free(out, TRUE);
        return m;
    }
    a = plural(l->n_files, "file", "files");
    b = plural(l->n_dirs, "folder", "folders");
    sz = fm_format_size(l->total_size);
    g_string_append_printf(out, "%s%s%s%s\n%s%s%s, %s unpacked\n", l->format != NULL ? l->format : "archive",
                           l->filter != NULL ? " (" : "", l->filter != NULL ? l->filter : "",
                           l->filter != NULL ? ")" : "", l->complete ? "" : "At least ", a, "", sz);
    g_string_append_printf(out, "%s\n", b);
    if (l->encrypted)
    {
        g_string_append(out, "\nPassword protected: Files cannot open this archive.\n");
    }
    if (!l->complete)
    {
        g_string_append(out, "\nLarge archive, the scan stopped early. Counts are a minimum.\n");
    }
    g_string_append_c(out, '\n');
    rows = g_ptr_array_new_with_free_func(row_free);
    for (guint i = 0; i < l->ents->len; i++)
    {
        ArcListEnt *e = g_ptr_array_index(l->ents, i);
        Row *r = g_new0(Row, 1);

        r->name = g_strdup(e->path);
        r->size = e->size;
        r->dir = e->type == 'd';
        g_ptr_array_add(rows, r);
    }
    rows_text(out, rows, 500);
    if (l->truncated && l->ents->len >= 500)
    {
        g_string_append_printf(out, "\n... and more (the list shows the first 500 entries)\n");
    }
    g_ptr_array_free(rows, TRUE);
    g_free(a);
    g_free(b);
    g_free(sz);
    arc_listing_free(l);
    return g_string_free(out, FALSE);
}

static void list_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
    ListReq *lr = data;

    lr->text = lr->dir ? build_dir_text(lr->path) : build_archive_text(lr->path);
    g_task_return_boolean(task, TRUE);
}

static void on_list_done(GObject *src, GAsyncResult *res, gpointer data)
{
    ListReq *lr = data;

    if (!g_cancellable_is_cancelled(lr->cancel) && lr->q->gen == lr->gen && lr->q->backdrop != NULL)
    {
        GtkWidget *tv = gtk_text_view_new();
        GtkWidget *sw = gtk_scrolled_window_new();

        gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
        gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 14);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 14);
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 10);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 10);
        gtk_widget_set_focusable(tv, FALSE);
        gtk_widget_add_css_class(tv, "ql-text");
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), lr->text, -1);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
        gtk_widget_set_focusable(sw, FALSE);
        body_set(lr->q, sw);
    }
    g_object_unref(lr->cancel);
    g_free(lr->path);
    g_free(lr->text);
    g_free(lr);
}

static void start_list(Ql *q, const char *path, gboolean dir)
{
    ListReq *lr = g_new0(ListReq, 1);
    GTask *t = g_task_new(NULL, NULL, on_list_done, lr);

    lr->q = q;
    lr->gen = q->gen;
    lr->cancel = g_object_ref(q->cancel);
    lr->path = g_strdup(path);
    lr->dir = dir;
    g_task_set_task_data(t, lr, NULL);
    g_task_run_in_thread(t, list_thread);
    g_object_unref(t);
}

static void ql_load(Ql *q)
{
    GFileInfo *info = q->info;

    ql_stop_work(q);
    q->cancel = g_cancellable_new();
    if (info == NULL)
    {
        gtk_label_set_text(GTK_LABEL(q->title), "Nothing selected");
        gtk_label_set_text(GTK_LABEL(q->subtitle), "");
        show_icon(q, NULL);
        return;
    }
    char *kind = fm_kind_text(info);
    char *size = fm_info_is_dir(info) ? NULL : fm_format_size(g_file_info_get_size(info));
    char *mod = fm_format_date(info, "time::modified");
    GString *sub = g_string_new(kind);
    GFile *f = fm_info_file(info);
    char *path = f != NULL ? g_file_get_path(f) : NULL;

    if (size != NULL)
    {
        g_string_append_printf(sub, "  |  %s", size);
    }
    if (path != NULL && fm_file_is_image(info))
    {
        int w = 0;
        int h = 0;

        if (gdk_pixbuf_get_file_info(path, &w, &h) != NULL)
        {
            g_string_append_printf(sub, "  |  %d x %d", w, h);
        }
    }
    if (mod != NULL)
    {
        g_string_append_printf(sub, "  |  %s", mod);
    }
    gtk_label_set_text(GTK_LABEL(q->title), g_file_info_get_display_name(info));
    gtk_label_set_text(GTK_LABEL(q->subtitle), sub->str);
    g_string_free(sub, TRUE);
    g_free(kind);
    g_free(size);
    g_free(mod);
    g_free(path);

    const char *ct = g_file_info_get_content_type(info);

    show_icon(q, NULL); /* shown until the real preview arrives */
    if (fm_info_is_dir(info))
    {
        char *dp = f != NULL && g_file_is_native(f) ? g_file_get_path(f) : NULL;

        show_icon(q, NULL);
        if (dp != NULL)
        {
            start_list(q, dp, TRUE);
        }
        g_free(dp);
    }
    else if (fm_thumb_possible(info))
    {
        q->thumb = fm_thumb_get(info, 1024, on_big_thumb, q);
    }
    else if (f != NULL && g_file_is_native(f) && fm_file_is_archive(info) &&
             arc_name_browsable(g_file_info_get_name(info)))
    {
        char *ap = g_file_get_path(f);

        start_list(q, ap, FALSE);
        g_free(ap);
    }
    else if (f != NULL && is_text_type(ct))
    {
        TextReq *tr = g_new0(TextReq, 1);

        tr->q = q;
        tr->gen = q->gen;
        tr->cancel = g_object_ref(q->cancel);
        g_file_read_async(f, G_PRIORITY_DEFAULT, q->cancel, on_text_open, tr);
    }
}

static void ql_set_info(Ql *q, GFileInfo *info)
{
    g_clear_object(&q->info);
    if (info != NULL)
    {
        q->info = g_object_ref(info);
    }
    ql_load(q);
}

/* ------------------------------------------------------------ window */
static GFileInfo *first_selected_info(FmWindow *w)
{
    GList *sel = fm_tab_selected_infos(fm_window_current_tab(w));
    GFileInfo *info = sel != NULL ? g_object_ref(sel->data) : NULL;

    g_list_free_full(sel, g_object_unref);
    return info;
}

void fm_quicklook_update(FmWindow *w)
{
    Ql *q = ql_of(w);

    if (q == NULL)
    {
        return;
    }
    GFileInfo *info = first_selected_info(w);

    if (info != NULL && q->info != NULL && fm_info_file(info) != NULL && fm_info_file(q->info) != NULL &&
        g_file_equal(fm_info_file(info), fm_info_file(q->info)))
    {
        g_object_unref(info);
        return;
    }
    ql_set_info(q, info);
    g_clear_object(&info);
}

gboolean fm_quicklook_key(FmWindow *w, guint keyval)
{
    Ql *q = ql_of(w);
    FmTab *t = fm_window_current_tab(w);
    gboolean grid = fm_prefs()->view == FM_VIEW_ICONS;

    if (q == NULL)
    {
        return FALSE;
    }
    switch (keyval)
    {
    case GDK_KEY_space:
    case GDK_KEY_Escape:
    case GDK_KEY_q:
        fm_quicklook_close(w);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        fm_quicklook_close(w);
        fm_window_open_selection(w);
        return TRUE;
    case GDK_KEY_Up:
    case GDK_KEY_k:
        fm_tab_move_focus(t, 0, -1);
        return TRUE;
    case GDK_KEY_Down:
    case GDK_KEY_j:
        fm_tab_move_focus(t, 0, 1);
        return TRUE;
    case GDK_KEY_Left:
    case GDK_KEY_h:
        fm_tab_move_focus(t, grid ? -1 : 0, grid ? 0 : -1);
        return TRUE;
    case GDK_KEY_Right:
    case GDK_KEY_l:
        fm_tab_move_focus(t, grid ? 1 : 0, grid ? 0 : 1);
        return TRUE;
    default:
        break;
    }
    return TRUE; /* swallow everything else while it is open */
}

static void on_close_clicked(GtkButton *b, gpointer data)
{
    fm_quicklook_close(data);
}

static void on_backdrop_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    FmWindow *w = data;
    Ql *q = ql_of(w);
    graphene_point_t pt = GRAPHENE_POINT_INIT((float)x, (float)y);
    graphene_rect_t r;
    GtkWidget *card = gtk_widget_get_first_child(q->backdrop);

    if (gtk_widget_compute_bounds(card, q->backdrop, &r) && !graphene_rect_contains_point(&r, &pt))
    {
        fm_quicklook_close(w);
    }
}

void fm_quicklook_toggle(FmWindow *w)
{
    if (ql_of(w) != NULL)
    {
        fm_quicklook_close(w);
        return;
    }
    GFileInfo *info = first_selected_info(w);

    if (info == NULL)
    {
        fm_toast(w, "Select something to preview");
        return;
    }
    Ql *q = g_new0(Ql, 1);
    GtkWidget *back = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *close = fm_glyph_button(MG_G_CLOSE, "Close (Space)", "ql-close");
    GtkWidget *foot = gtk_label_new("Space close   |   arrows move   |   Return open");

    q->w = w;
    q->backdrop = back;
    q->title = gtk_label_new("");
    q->subtitle = gtk_label_new("");
    q->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(back, "ql-backdrop");
    gtk_widget_add_css_class(card, "ql-card");
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, TRUE);
    gtk_widget_set_margin_start(card, 56);
    gtk_widget_set_margin_end(card, 56);
    gtk_widget_set_margin_top(card, 40);
    gtk_widget_set_margin_bottom(card, 40);
    gtk_widget_add_css_class(q->title, "ql-title");
    gtk_widget_add_css_class(q->subtitle, "ql-sub");
    gtk_label_set_ellipsize(GTK_LABEL(q->title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_ellipsize(GTK_LABEL(q->subtitle), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(q->title), 0.0f);
    gtk_label_set_xalign(GTK_LABEL(q->subtitle), 0.0f);
    gtk_widget_set_hexpand(titles, TRUE);
    gtk_box_append(GTK_BOX(titles), q->title);
    gtk_box_append(GTK_BOX(titles), q->subtitle);
    gtk_widget_add_css_class(head, "ql-head");
    gtk_box_append(GTK_BOX(head), titles);
    gtk_box_append(GTK_BOX(head), close);
    g_signal_connect(close, "clicked", G_CALLBACK(on_close_clicked), w);
    gtk_widget_add_css_class(q->body, "ql-body");
    gtk_widget_set_vexpand(q->body, TRUE);
    gtk_widget_add_css_class(foot, "ql-foot");
    gtk_box_append(GTK_BOX(card), head);
    gtk_box_append(GTK_BOX(card), q->body);
    gtk_box_append(GTK_BOX(card), foot);
    gtk_box_append(GTK_BOX(back), card);

    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "pressed", G_CALLBACK(on_backdrop_pressed), w);
    gtk_widget_add_controller(back, GTK_EVENT_CONTROLLER(click));
    g_object_set_data_full(G_OBJECT(fm_window_overlay(w)), "fm-ql", q, ql_free);
    gtk_overlay_add_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);
    ql_set_info(q, info);
    g_object_unref(info);
}
