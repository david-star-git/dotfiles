/* sidebar.c : places on the left. Favorites (XDG folders and the GTK bookmarks
 * file, so other apps share them), devices (GVfs volumes and mounts, with
 * mount on click and eject) and the trash. */
#include "fm.h"

#include <string.h>

typedef struct
{
    GtkWidget *w;
    GFile *file;       /* where a click goes (NULL until a volume is mounted) */
    GVolume *volume;   /* unmounted volume to mount on click */
    GMount *mount;
    gboolean bookmark; /* removable from the sidebar */
    gboolean trash;
    gboolean fav;   /* a Favorites row: can be dragged to reorder */
    gboolean add;   /* the "Add Server..." row */
    char *sid;      /* saved network server id */
    char *furi;
    char *title;
} Row;

typedef struct
{
    FmWindow *win;
    GtkWidget *box;
    GPtrArray *rows; /* Row* */
    GVolumeMonitor *vm;
    GFileMonitor *bm_monitor;
    GFile *current;
    guint rebuild_id;
    gboolean dead; /* the window is gone: the struct stays (async callbacks may still hold it) */
} Side;

static GPtrArray *all_sides; /* live Side*, so a changed server list refreshes every window */

static Side *side_of(GtkWidget *w)
{
    return g_object_get_data(G_OBJECT(w), "fm-side");
}

static void row_free(gpointer data)
{
    Row *r = data;

    g_clear_object(&r->file);
    g_clear_object(&r->volume);
    g_clear_object(&r->mount);
    g_free(r->title);
    g_free(r->furi);
    g_free(r->sid);
    g_free(r);
}

static char *bookmarks_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
}

/* ---------------------------------------------------------------- rows */
static void mount_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Side *s = data;
    GError *err = NULL;

    if (!g_volume_mount_finish(G_VOLUME(src), res, &err))
    {
        if (err != NULL && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED) &&
            !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED))
        {
            char *msg = g_strdup_printf("Could not mount: %s", err->message);

            fm_toast(s->win, msg);
            g_free(msg);
        }
        g_clear_error(&err);
        return;
    }
    GMount *m = g_volume_get_mount(G_VOLUME(src));

    if (m != NULL)
    {
        GFile *root = g_mount_get_default_location(m);

        fm_window_open_dir(s->win, root, FALSE);
        g_object_unref(root);
        g_object_unref(m);
    }
}

static void activate_row(Side *s, Row *r, gboolean new_tab)
{
    if (r->add)
    {
        fm_server_dialog(s->win, NULL);
    }
    else if (r->sid != NULL)
    {
        fm_server_connect(s->win, r->sid, new_tab);
    }
    else if (r->file != NULL)
    {
        fm_window_open_dir(s->win, r->file, new_tab);
    }
    else if (r->volume != NULL)
    {
        GMountOperation *op = gtk_mount_operation_new(fm_window_gtk(s->win));

        g_volume_mount(r->volume, G_MOUNT_MOUNT_NONE, op, NULL, mount_done, s);
        g_object_unref(op);
    }
}

static void on_row_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Row *r = data;
    Side *s = g_object_get_data(G_OBJECT(r->w), "fm-side");
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
    GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));

    if (button == GDK_BUTTON_PRIMARY)
    {
        activate_row(s, r, (m & GDK_CONTROL_MASK) != 0);
    }
    else if (button == GDK_BUTTON_MIDDLE)
    {
        activate_row(s, r, TRUE);
    }
}

static void unmount_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Side *s = data;
    GError *err = NULL;
    gboolean ok;

    if (G_IS_MOUNT(src))
    {
        ok = g_mount_eject_with_operation_finish(G_MOUNT(src), res, &err);
    }
    else
    {
        ok = FALSE;
    }
    if (!ok && err != NULL && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
    {
        char *msg = g_strdup_printf("Could not eject: %s", err->message);

        fm_toast(s->win, msg);
        g_free(msg);
    }
    else if (ok)
    {
        fm_toast(s->win, "Safe to remove");
    }
    g_clear_error(&err);
}

static void plain_unmount_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Side *s = data;
    GError *err = NULL;

    if (g_mount_unmount_with_operation_finish(G_MOUNT(src), res, &err))
    {
        fm_toast(s->win, "Unmounted");
    }
    else if (err != NULL && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
    {
        char *msg = g_strdup_printf("Could not unmount: %s", err->message);

        fm_toast(s->win, msg);
        g_free(msg);
    }
    g_clear_error(&err);
}

static void eject_mount(Side *s, GMount *m)
{
    GMountOperation *op = gtk_mount_operation_new(fm_window_gtk(s->win));

    if (g_mount_can_eject(m))
    {
        g_mount_eject_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, unmount_done, s);
    }
    else
    {
        g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, plain_unmount_done, s);
    }
    g_object_unref(op);
}

static void on_eject_clicked(GtkButton *b, gpointer data)
{
    Row *r = data;
    Side *s = g_object_get_data(G_OBJECT(r->w), "fm-side");

    if (r->mount != NULL)
    {
        eject_mount(s, r->mount);
    }
}

typedef struct
{
    Side *s;
    Row *r;
} RowCtx;

static void ctx_open_tab(gpointer d)
{
    RowCtx *c = d;

    activate_row(c->s, c->r, TRUE);
}

static void ctx_eject(gpointer d)
{
    RowCtx *c = d;

    if (c->r->mount != NULL)
    {
        eject_mount(c->s, c->r->mount);
    }
}

static void ctx_remove_bookmark(gpointer d)
{
    RowCtx *c = d;
    char *path = bookmarks_path();
    char *text = NULL;

    if (c->r->file != NULL && g_file_get_contents(path, &text, NULL, NULL))
    {
        char *uri = g_file_get_uri(c->r->file);
        GString *out = g_string_new(NULL);
        char **lines = g_strsplit(text, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            gboolean same = g_str_has_prefix(lines[i], uri) &&
                            (lines[i][strlen(uri)] == '\0' || lines[i][strlen(uri)] == ' ');

            if (!same && lines[i][0] != '\0')
            {
                g_string_append_printf(out, "%s\n", lines[i]);
            }
        }
        g_file_set_contents(path, out->str, (gssize)out->len, NULL);
        g_string_free(out, TRUE);
        g_strfreev(lines);
        g_free(uri);
        g_free(text);
    }
    g_free(path);
}

static void ctx_server_connect(gpointer d)
{
    RowCtx *c = d;

    fm_server_connect(c->s->win, c->r->sid, FALSE);
}

static void ctx_server_edit(gpointer d)
{
    RowCtx *c = d;

    fm_server_dialog(c->s->win, c->r->sid);
}

static void on_server_remove_answer(int button, const char *text, gboolean checked, gpointer data)
{
    char *id = data;

    if (button == 1)
    {
        fm_server_delete(id);
    }
    g_free(id);
}

static void ctx_server_remove(gpointer d)
{
    RowCtx *c = d;
    static const char *const btns[] = { "Cancel", "Remove", NULL };
    char *title = g_strdup_printf("Remove \"%s\"?", c->r->title);

    fm_sheet(c->s->win, title, "The saved login and its encrypted password are deleted. Files on the server are not touched.",
             NULL, FALSE, NULL, btns, 1, on_server_remove_answer, g_strdup(c->r->sid));
    g_free(title);
}

static void ctx_empty_trash(gpointer d)
{
    RowCtx *c = d;

    fm_ops_empty_trash(c->s->win);
}

static void on_row_right_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Row *r = data;
    Side *s = g_object_get_data(G_OBJECT(r->w), "fm-side");
    RowCtx *ctx = g_new0(RowCtx, 1);
    FmMenuItem items[7];
    guint ni = 0;

    ctx->s = s;
    ctx->r = r;
    g_object_set_data_full(G_OBJECT(r->w), "fm-ctx", ctx, g_free);
    if (r->add)
    {
        return;
    }
    items[ni++] = (FmMenuItem){ .label = "Open in New Tab", .cb = ctx_open_tab, .data = ctx };
    if (r->sid != NULL)
    {
        if (r->mount == NULL)
        {
            items[ni++] = (FmMenuItem){ .label = "Connect", .cb = ctx_server_connect, .data = ctx };
        }
        else
        {
            items[ni++] = (FmMenuItem){ .label = "Disconnect", .cb = ctx_eject, .data = ctx };
        }
        items[ni++] = (FmMenuItem){ .label = "Edit...", .cb = ctx_server_edit, .data = ctx, .separator = TRUE };
        items[ni++] = (FmMenuItem){ .label = "Remove...", .cb = ctx_server_remove, .data = ctx };
    }
    else if (r->mount != NULL)
    {
        items[ni++] = (FmMenuItem){ .label = g_mount_can_eject(r->mount) ? "Eject" : "Unmount",
                                    .cb = ctx_eject, .data = ctx };
    }
    if (r->bookmark)
    {
        items[ni++] = (FmMenuItem){ .label = "Remove from Sidebar", .cb = ctx_remove_bookmark,
                                    .data = ctx };
    }
    if (r->trash)
    {
        items[ni++] = (FmMenuItem){ .label = "Empty Trash", .cb = ctx_empty_trash, .data = ctx,
                                    .separator = TRUE };
    }
    {
        graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y), out;
        double ax = x, ay = y;

        if (gtk_widget_compute_point(r->w, s->box, &p, &out))
        {
            ax = out.x;
            ay = out.y;
        }
        fm_menu_popup(s->box, ax, ay, items, ni);
    }
}

static gboolean on_row_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data)
{
    Row *r = data;
    Side *s = g_object_get_data(G_OBJECT(r->w), "fm-side");
    GFile *dest = r->file;

    if (dest == NULL && r->mount != NULL)
    {
        dest = g_mount_get_default_location(r->mount);
    }
    else if (dest != NULL)
    {
        g_object_ref(dest);
    }
    if (dest == NULL)
    {
        return FALSE;
    }
    GSList *sl = g_value_get_boxed(value);
    GList *files = NULL;

    for (GSList *l = sl; l != NULL; l = l->next)
    {
        files = g_list_append(files, g_object_ref(l->data));
    }
    if (r->trash)
    {
        fm_ops_trash(s->win, files);
    }
    else
    {
        extern GdkDragAction fm_dnd_pick_action(GtkDropTarget *, GList *, GFile *);
        GdkDragAction act = fm_dnd_pick_action(dt, files, dest);

        fm_ops_transfer(s->win, files, dest, act == GDK_ACTION_MOVE);
    }
    g_list_free_full(files, g_object_unref);
    g_object_unref(dest);
    return TRUE;
}

static void schedule_rebuild(Side *s);

/* ------------------------------------------------------- reorder favorites */
static char *order_path(void)
{
    return g_build_filename(g_get_user_state_dir(), "macglass", "favorites-order", NULL);
}

static void save_order(GPtrArray *uris)
{
    char *path = order_path();
    char *dir = g_path_get_dirname(path);
    GString *out = g_string_new(NULL);

    for (guint i = 0; i < uris->len; i++)
    {
        g_string_append_printf(out, "%s\n", (char *)g_ptr_array_index(uris, i));
    }
    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(path, out->str, (gssize)out->len, NULL);
    g_string_free(out, TRUE);
    g_free(dir);
    g_free(path);
}

#define FAV_PREFIX "macglass-fav:"

static GdkContentProvider *on_fav_prepare(GtkDragSource *src, double x, double y, gpointer data)
{
    Row *r = data;
    char *v = g_strconcat(FAV_PREFIX, r->furi, NULL);
    GValue val = G_VALUE_INIT;

    g_value_init(&val, G_TYPE_STRING);
    g_value_take_string(&val, v);
    GdkContentProvider *cp = gdk_content_provider_new_for_value(&val);

    g_value_unset(&val);
    return cp;
}

static void on_fav_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data)
{
    Row *r = data;
    GdkPaintable *p = gtk_widget_paintable_new(r->w);

    gtk_drag_source_set_icon(src, p, 0, 0);
    g_object_unref(p);
}

static const char *fav_value(GtkDropTarget *dt)
{
    const GValue *v = gtk_drop_target_get_value(dt);

    if (v != NULL && G_VALUE_HOLDS_STRING(v) && g_value_get_string(v) != NULL &&
        g_str_has_prefix(g_value_get_string(v), FAV_PREFIX))
    {
        return g_value_get_string(v) + strlen(FAV_PREFIX);
    }
    return NULL;
}

static void clear_drop_marks(GtkWidget *w)
{
    gtk_widget_remove_css_class(w, "drop-before");
    gtk_widget_remove_css_class(w, "drop-after");
}

static GdkDragAction on_fav_motion(GtkDropTarget *dt, double x, double y, gpointer data)
{
    Row *r = data;
    const char *uri = fav_value(dt);

    clear_drop_marks(r->w);
    if (uri == NULL || strcmp(uri, r->furi) == 0)
    {
        return 0;
    }
    gtk_widget_add_css_class(r->w, y < gtk_widget_get_height(r->w) / 2.0 ? "drop-before" : "drop-after");
    return GDK_ACTION_MOVE;
}

static void on_fav_leave(GtkDropTarget *dt, gpointer data)
{
    clear_drop_marks(((Row *)data)->w);
}

static gboolean on_fav_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data)
{
    Row *r = data;
    Side *s = g_object_get_data(G_OBJECT(r->w), "fm-side");
    const char *moved = NULL;

    clear_drop_marks(r->w);
    if (G_VALUE_HOLDS_STRING(value) && g_value_get_string(value) != NULL &&
        g_str_has_prefix(g_value_get_string(value), FAV_PREFIX))
    {
        moved = g_value_get_string(value) + strlen(FAV_PREFIX);
    }
    if (moved == NULL || s == NULL || strcmp(moved, r->furi) == 0)
    {
        return FALSE;
    }
    gboolean before = y < gtk_widget_get_height(r->w) / 2.0;
    GPtrArray *order = g_ptr_array_new_with_free_func(g_free);

    for (guint i = 0; i < s->rows->len; i++)
    {
        Row *o = g_ptr_array_index(s->rows, i);

        if (!o->fav || strcmp(o->furi, moved) == 0)
        {
            continue;
        }
        if (o == r && before)
        {
            g_ptr_array_add(order, g_strdup(moved));
        }
        g_ptr_array_add(order, g_strdup(o->furi));
        if (o == r && !before)
        {
            g_ptr_array_add(order, g_strdup(moved));
        }
    }
    save_order(order);
    g_ptr_array_free(order, TRUE);
    schedule_rebuild(s); /* not now: this widget is still in its own signal handler */
    return TRUE;
}

static void setup_fav_dnd(Row *r)
{
    GtkDragSource *src = gtk_drag_source_new();

    gtk_drag_source_set_actions(src, GDK_ACTION_MOVE);
    g_signal_connect(src, "prepare", G_CALLBACK(on_fav_prepare), r);
    g_signal_connect(src, "drag-begin", G_CALLBACK(on_fav_drag_begin), r);
    gtk_widget_add_controller(r->w, GTK_EVENT_CONTROLLER(src));

    GtkDropTarget *dt = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_MOVE);

    gtk_drop_target_set_preload(dt, TRUE);
    g_signal_connect(dt, "motion", G_CALLBACK(on_fav_motion), r);
    g_signal_connect(dt, "leave", G_CALLBACK(on_fav_leave), r);
    g_signal_connect(dt, "drop", G_CALLBACK(on_fav_drop), r);
    gtk_widget_add_controller(r->w, GTK_EVENT_CONTROLLER(dt));
}

static GtkWidget *make_row(Side *s, const char *glyph, const char *title, GFile *file)
{
    Row *r = g_new0(Row, 1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *lab = gtk_label_new(title);

    r->w = box;
    r->title = g_strdup(title);
    r->file = file != NULL ? g_object_ref(file) : NULL;
    gtk_widget_add_css_class(box, "side-row");
    gtk_box_append(GTK_BOX(box), mg_glyph(glyph, "side-glyph"));
    gtk_label_set_xalign(GTK_LABEL(lab), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(lab), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(lab, TRUE);
    gtk_box_append(GTK_BOX(box), lab);
    g_object_set_data(G_OBJECT(box), "fm-side", s);
    g_object_set_data_full(G_OBJECT(box), "fm-row", r, row_free);
    g_ptr_array_add(s->rows, r);

    GtkGesture *g = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), GDK_BUTTON_PRIMARY);
    g_signal_connect(g, "released", G_CALLBACK(on_row_click), r);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(g));
    GtkGesture *g2 = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g2), GDK_BUTTON_MIDDLE);
    g_signal_connect(g2, "released", G_CALLBACK(on_row_click), r);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(g2));
    GtkGesture *g3 = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g3), GDK_BUTTON_SECONDARY);
    g_signal_connect(g3, "pressed", G_CALLBACK(on_row_right_click), r);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(g3));
    GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);

    g_signal_connect(dt, "drop", G_CALLBACK(on_row_drop), r);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(dt));
    gtk_box_append(GTK_BOX(s->box), box);
    return box;
}

static void add_header(Side *s, const char *text)
{
    GtkWidget *l = gtk_label_new(text);

    gtk_widget_add_css_class(l, "side-header");
    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    gtk_box_append(GTK_BOX(s->box), l);
}

static const char *glyph_for_dir(GUserDirectory d)
{
    switch (d)
    {
    case G_USER_DIRECTORY_DESKTOP:
        return "\U000f01c4";
    case G_USER_DIRECTORY_DOCUMENTS:
        return "\U000f0219";
    case G_USER_DIRECTORY_DOWNLOAD:
        return "\U000f01da";
    case G_USER_DIRECTORY_MUSIC:
        return "\U000f0387";
    case G_USER_DIRECTORY_PICTURES:
        return "\U000f02e9";
    case G_USER_DIRECTORY_VIDEOS:
        return "\U000f0567";
    default:
        return MG_G_FOLDER;
    }
}

static const char *device_glyph(GDrive *drive, const char *icon_hint)
{
    if (icon_hint != NULL && (strstr(icon_hint, "sd") != NULL || strstr(icon_hint, "media-flash") != NULL))
    {
        return "\U000f0479";
    }
    if (drive != NULL && g_drive_is_removable(drive))
    {
        return "\U000f129e";
    }
    return "\U000f02ca";
}

static void add_device_row(Side *s, GMount *mount, GVolume *volume)
{
    char *name = mount != NULL ? g_mount_get_name(mount) : g_volume_get_name(volume);
    GDrive *drive = mount != NULL ? g_mount_get_drive(mount) : g_volume_get_drive(volume);
    GIcon *gi = mount != NULL ? g_mount_get_icon(mount) : g_volume_get_icon(volume);
    char *icon_str = gi != NULL ? g_icon_to_string(gi) : NULL;
    GtkWidget *w = make_row(s, device_glyph(drive, icon_str), name, NULL);
    Row *r = g_object_get_data(G_OBJECT(w), "fm-row");

    if (mount != NULL)
    {
        r->mount = g_object_ref(mount);
        r->file = g_mount_get_default_location(mount);
    }
    else
    {
        r->volume = g_object_ref(volume);
    }
    if (mount != NULL && (g_mount_can_unmount(mount) || g_mount_can_eject(mount)))
    {
        GtkWidget *eb = fm_glyph_button("\U000f01ea", "Eject", "side-eject");

        g_signal_connect(eb, "clicked", G_CALLBACK(on_eject_clicked), r);
        gtk_box_append(GTK_BOX(w), eb);
    }
    g_free(name);
    g_free(icon_str);
    g_clear_object(&drive);
    g_clear_object(&gi);
}

static gboolean device_wanted_mount(GMount *m)
{
    if (g_mount_is_shadowed(m))
    {
        return FALSE;
    }
    if (fm_server_owns_mount(m))
    {
        return FALSE; /* shown under Network instead */
    }
    GFile *root = g_mount_get_root(m);
    gboolean ok = TRUE;

    /* Hide system mounts: only show what lives under /run/media, /media, /mnt
     * or comes from a removable drive or network. */
    if (g_file_has_uri_scheme(root, "file"))
    {
        char *p = g_file_get_path(root);

        ok = p != NULL && (g_str_has_prefix(p, "/run/media/") || g_str_has_prefix(p, "/media/") ||
                           g_str_has_prefix(p, "/mnt/"));
        g_free(p);
    }
    g_object_unref(root);
    return ok;
}

typedef struct
{
    const char *glyph;
    char *title;
    GFile *file;
    char *uri;
    gboolean bookmark;
    gboolean used;
} Fav;

static void fav_free(gpointer p)
{
    Fav *f = p;

    g_free(f->title);
    g_free(f->uri);
    g_clear_object(&f->file);
    g_free(f);
}

static void fav_add(GPtrArray *a, const char *glyph, const char *title, GFile *file, gboolean bookmark)
{
    Fav *f = g_new0(Fav, 1);

    f->glyph = glyph;
    f->title = g_strdup(title);
    f->file = g_object_ref(file);
    f->uri = g_file_get_uri(file);
    f->bookmark = bookmark;
    g_ptr_array_add(a, f);
}

static void rebuild_sidebar(Side *s)
{
    fm_clear_children(s->box);
    g_ptr_array_set_size(s->rows, 0);

    add_header(s, "Favorites");

    /* collect every favorite first, so the saved order can be applied */
    GPtrArray *favs = g_ptr_array_new_with_free_func(fav_free);
    GFile *home = g_file_new_for_path(g_get_home_dir());

    fav_add(favs, "\U000f02dc", "Home", home, FALSE);
    g_object_unref(home);

    static const GUserDirectory dirs[] = {
        G_USER_DIRECTORY_DESKTOP,  G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD,
        G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_VIDEOS,    G_USER_DIRECTORY_MUSIC,
    };

    for (guint i = 0; i < G_N_ELEMENTS(dirs); i++)
    {
        const char *p = g_get_user_special_dir(dirs[i]);

        if (p == NULL || strcmp(p, g_get_home_dir()) == 0 || !g_file_test(p, G_FILE_TEST_IS_DIR))
        {
            continue;
        }
        GFile *f = g_file_new_for_path(p);
        char *base = g_file_get_basename(f);

        fav_add(favs, glyph_for_dir(dirs[i]), base, f, FALSE);
        g_free(base);
        g_object_unref(f);
    }

    /* GTK bookmarks: "uri label" per line */
    char *bpath = bookmarks_path();
    char *text = NULL;

    if (g_file_get_contents(bpath, &text, NULL, NULL))
    {
        char **lines = g_strsplit(text, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            if (lines[i][0] == '\0')
            {
                continue;
            }
            char *sp = strchr(lines[i], ' ');
            char *uri = sp != NULL ? g_strndup(lines[i], (gsize)(sp - lines[i])) : g_strdup(lines[i]);
            GFile *f = g_file_new_for_uri(uri);
            char *label = sp != NULL ? g_strdup(sp + 1) : g_file_get_basename(f);

            fav_add(favs, MG_G_FOLDER, label, f, TRUE);
            g_free(label);
            g_object_unref(f);
            g_free(uri);
        }
        g_strfreev(lines);
        g_free(text);
    }
    g_free(bpath);

    /* saved order first, anything new keeps its default place after those */
    char *opath = order_path();
    char *otext = NULL;
    GPtrArray *sorted = g_ptr_array_new();

    if (g_file_get_contents(opath, &otext, NULL, NULL))
    {
        char **ol = g_strsplit(otext, "\n", -1);

        for (int i = 0; ol[i] != NULL; i++)
        {
            for (guint k = 0; k < favs->len; k++)
            {
                Fav *fv = g_ptr_array_index(favs, k);

                if (!fv->used && strcmp(fv->uri, ol[i]) == 0)
                {
                    fv->used = TRUE;
                    g_ptr_array_add(sorted, fv);
                    break;
                }
            }
        }
        g_strfreev(ol);
        g_free(otext);
    }
    g_free(opath);
    for (guint k = 0; k < favs->len; k++)
    {
        Fav *fv = g_ptr_array_index(favs, k);

        if (!fv->used)
        {
            g_ptr_array_add(sorted, fv);
        }
    }
    for (guint k = 0; k < sorted->len; k++)
    {
        Fav *fv = g_ptr_array_index(sorted, k);
        GtkWidget *w = make_row(s, fv->glyph, fv->title, fv->file);
        Row *r = g_object_get_data(G_OBJECT(w), "fm-row");

        r->bookmark = fv->bookmark;
        r->fav = TRUE;
        r->furi = g_strdup(fv->uri);
        setup_fav_dnd(r);
    }
    g_ptr_array_free(sorted, TRUE);
    g_ptr_array_free(favs, TRUE);

    add_header(s, "Devices");
    GFile *rootf = g_file_new_for_path("/");

    make_row(s, "\U000f0322", "Computer", rootf);
    g_object_unref(rootf);

    GList *mounts = g_volume_monitor_get_mounts(s->vm);

    for (GList *l = mounts; l != NULL; l = l->next)
    {
        if (device_wanted_mount(l->data))
        {
            add_device_row(s, l->data, NULL);
        }
    }
    g_list_free_full(mounts, g_object_unref);
    GList *vols = g_volume_monitor_get_volumes(s->vm);

    for (GList *l = vols; l != NULL; l = l->next)
    {
        GMount *m = g_volume_get_mount(l->data);

        if (m == NULL && g_volume_can_mount(l->data))
        {
            add_device_row(s, NULL, l->data);
        }
        g_clear_object(&m);
    }
    g_list_free_full(vols, g_object_unref);

    add_header(s, "Network");
    GPtrArray *servers = fm_servers_load();

    for (guint i = 0; i < servers->len; i++)
    {
        FmServer *sv = g_ptr_array_index(servers, i);
        GtkWidget *w = make_row(s, "\U000f048b", sv->name, NULL);
        Row *r = g_object_get_data(G_OBJECT(w), "fm-row");
        GMount *m = fm_server_mount(sv);

        r->sid = g_strdup(sv->id);
        if (m != NULL)
        {
            r->mount = m; /* owns the reference */
            r->file = g_mount_get_root(m);
            GtkWidget *eb = fm_glyph_button("\U000f01ea", "Disconnect", "side-eject");

            g_signal_connect(eb, "clicked", G_CALLBACK(on_eject_clicked), r);
            gtk_box_append(GTK_BOX(w), eb);
        }
    }
    g_ptr_array_free(servers, TRUE);
    GtkWidget *aw = make_row(s, "\U000f0415", "Add Server...", NULL);

    gtk_widget_add_css_class(aw, "side-add");
    ((Row *)g_object_get_data(G_OBJECT(aw), "fm-row"))->add = TRUE;

    add_header(s, "Trash");
    GFile *trash = g_file_new_for_uri("trash:///");
    GtkWidget *tw = make_row(s, "\U000f0a79", "Trash", trash);

    ((Row *)g_object_get_data(G_OBJECT(tw), "fm-row"))->trash = TRUE;
    g_object_unref(trash);

    fm_sidebar_set_current(s->box, s->current);
}

static gboolean rebuild_idle(gpointer data)
{
    Side *s = data;

    s->rebuild_id = 0;
    rebuild_sidebar(s);
    return G_SOURCE_REMOVE;
}

static void schedule_rebuild(Side *s)
{
    if (s->rebuild_id == 0)
    {
        s->rebuild_id = g_timeout_add(120, rebuild_idle, s);
    }
}

static void on_monitor_event(GVolumeMonitor *vm, gpointer obj, gpointer data)
{
    schedule_rebuild(data);
}

static void on_bookmarks_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer data)
{
    schedule_rebuild(data);
}

void fm_sidebar_set_current(GtkWidget *sidebar, GFile *dir)
{
    Side *s = side_of(sidebar);

    if (s == NULL)
    {
        /* called with the inner box from rebuild */
        s = g_object_get_data(G_OBJECT(sidebar), "fm-side-box");
    }
    if (s == NULL)
    {
        return;
    }
    if (dir != s->current)
    {
        g_clear_object(&s->current);
        s->current = dir != NULL ? g_object_ref(dir) : NULL;
    }
    Row *best = NULL;

    for (guint i = 0; i < s->rows->len; i++)
    {
        Row *r = g_ptr_array_index(s->rows, i);

        gtk_widget_remove_css_class(r->w, "active"); /* every row, or old highlights stay */
        if (best == NULL && r->file != NULL && dir != NULL && g_file_equal(r->file, dir))
        {
            best = r;
        }
    }
    for (guint i = 0; best == NULL && dir != NULL && i < s->rows->len; i++)
    {
        Row *r = g_ptr_array_index(s->rows, i);

        if (r->sid != NULL && r->file != NULL && g_file_has_prefix(dir, r->file))
        {
            best = r; /* somewhere inside a connected server */
        }
    }
    if (best != NULL)
    {
        gtk_widget_add_css_class(best->w, "active");
    }
}

void fm_sidebar_add_bookmark(GFile *dir)
{
    char *path = bookmarks_path();
    char *uri = g_file_get_uri(dir);
    char *text = NULL;
    char *base = g_path_get_dirname(path);

    g_mkdir_with_parents(base, 0700);
    if (g_file_get_contents(path, &text, NULL, NULL) && strstr(text, uri) != NULL)
    {
        goto out;
    }
    char *name = g_file_get_basename(dir);
    char *line = g_strdup_printf("%s%s %s\n", text != NULL ? text : "",
                                 (text != NULL && text[0] != '\0' && g_str_has_suffix(text, "\n")) ? "" : "", name);
    GString *out = g_string_new(text != NULL ? text : "");

    if (out->len > 0 && out->str[out->len - 1] != '\n')
    {
        g_string_append_c(out, '\n');
    }
    g_string_append_printf(out, "%s %s\n", uri, name);
    g_file_set_contents(path, out->str, (gssize)out->len, NULL);
    g_string_free(out, TRUE);
    g_free(line);
    g_free(name);
out:
    g_free(text);
    g_free(uri);
    g_free(base);
    g_free(path);
}

void fm_sidebar_rebuild_all(void)
{
    for (guint i = 0; all_sides != NULL && i < all_sides->len; i++)
    {
        Side *s = g_ptr_array_index(all_sides, i);

        if (!s->dead)
        {
            schedule_rebuild(s);
        }
    }
}

static void side_gone(gpointer data, GObject *where)
{
    Side *s = data;

    s->dead = TRUE;
    if (s->rebuild_id != 0)
    {
        g_source_remove(s->rebuild_id);
        s->rebuild_id = 0;
    }
    g_signal_handlers_disconnect_by_data(s->vm, s);
    g_clear_object(&s->bm_monitor);
    if (all_sides != NULL)
    {
        g_ptr_array_remove(all_sides, s);
    }
}

GtkWidget *fm_sidebar_new(FmWindow *w)
{
    Side *s = g_new0(Side, 1);
    GtkWidget *scroll = gtk_scrolled_window_new();

    s->win = w;
    s->rows = g_ptr_array_new_with_free_func(NULL);
    s->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(s->box, "sidebar-box");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), s->box);
    gtk_widget_add_css_class(scroll, "sidebar");
    g_object_set_data(G_OBJECT(scroll), "fm-side", s);
    g_object_set_data(G_OBJECT(s->box), "fm-side-box", s);
    if (all_sides == NULL)
    {
        all_sides = g_ptr_array_new();
    }
    g_ptr_array_add(all_sides, s);
    g_object_weak_ref(G_OBJECT(scroll), side_gone, s);

    s->vm = g_volume_monitor_get();
    static const char *const sigs[] = {
        "mount-added", "mount-removed", "mount-changed", "volume-added",
        "volume-removed", "volume-changed", "drive-connected", "drive-disconnected",
    };

    for (guint i = 0; i < G_N_ELEMENTS(sigs); i++)
    {
        g_signal_connect(s->vm, sigs[i], G_CALLBACK(on_monitor_event), s);
    }
    char *bp = bookmarks_path();
    GFile *bf = g_file_new_for_path(bp);

    s->bm_monitor = g_file_monitor_file(bf, G_FILE_MONITOR_NONE, NULL, NULL);
    if (s->bm_monitor != NULL)
    {
        g_signal_connect(s->bm_monitor, "changed", G_CALLBACK(on_bookmarks_changed), s);
    }
    g_object_unref(bf);
    g_free(bp);
    rebuild_sidebar(s);
    return scroll;
}
