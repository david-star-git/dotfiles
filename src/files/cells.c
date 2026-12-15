/* cells.c : the item widget shared by the list, icon and column views, and the
 * pointer input that every item needs (context menu, middle click, drag). */
#include "fm.h"

#include <string.h>

typedef struct
{
    GtkWidget *image;
    GtkWidget *label;
    GtkWidget *badge;
    GFileInfo *info; /* strong ref while bound */
    gboolean big;
    guint thumb;     /* pending thumbnail request */
    FmGit *git;      /* borrowed, cleared by fm_cells_drop_git */
    const char *badge_css;
} Cell;

static GPtrArray *all_cells;

static void cell_free(gpointer data)
{
    Cell *c = data;

    fm_thumb_cancel(c->thumb);
    g_clear_object(&c->info);
    g_ptr_array_remove(all_cells, c);
    g_free(c);
}

GtkWidget *fm_name_cell_new(gboolean big)
{
    Cell *c = g_new0(Cell, 1);
    GtkWidget *box = gtk_box_new(big ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL,
                                 big ? 4 : 8);

    if (all_cells == NULL)
    {
        all_cells = g_ptr_array_new();
    }
    g_ptr_array_add(all_cells, c);
    c->big = big;
    c->image = gtk_image_new();
    c->label = gtk_label_new("");
    c->badge = gtk_label_new("");
    gtk_widget_add_css_class(box, big ? "cell-big" : "cell-row");
    gtk_widget_add_css_class(c->badge, "git-tag");
    gtk_widget_set_visible(c->badge, FALSE);
    gtk_widget_add_css_class(c->image, "file-icon");

    if (big)
    {
        GtkWidget *name_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);

        gtk_widget_set_halign(c->image, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(box), c->image);
        gtk_label_set_wrap(GTK_LABEL(c->label), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(c->label), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_lines(GTK_LABEL(c->label), 2);
        gtk_label_set_ellipsize(GTK_LABEL(c->label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_justify(GTK_LABEL(c->label), GTK_JUSTIFY_CENTER);
        gtk_label_set_max_width_chars(GTK_LABEL(c->label), 14);
        gtk_widget_set_valign(c->badge, GTK_ALIGN_END);
        gtk_widget_set_halign(name_box, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(name_box), c->label);
        gtk_box_append(GTK_BOX(box), name_box);
        /* icon cells are only as wide as the icon: the tag lives inside the name label (see update_badge) */
    }
    else
    {
        gtk_widget_set_halign(c->label, GTK_ALIGN_START);
        gtk_label_set_ellipsize(GTK_LABEL(c->label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_valign(c->badge, GTK_ALIGN_CENTER);
        gtk_label_set_xalign(GTK_LABEL(c->label), 0.0f);
        gtk_box_append(GTK_BOX(box), c->image);
        gtk_box_append(GTK_BOX(box), c->label);
        gtk_box_append(GTK_BOX(box), c->badge);
    }
    g_object_set_data_full(G_OBJECT(box), "fm-cell", c, cell_free);
    return box;
}

static void on_thumb(GdkTexture *tex, gpointer data)
{
    Cell *c = data;

    c->thumb = 0;
    gtk_image_set_from_paintable(GTK_IMAGE(c->image), GDK_PAINTABLE(tex));
    gtk_widget_add_css_class(c->image, "thumb");
}

static void update_badge(Cell *c)
{
    const char *text;
    const char *css;
    gboolean has;

    if (c->badge_css != NULL)
    {
        gtk_widget_remove_css_class(c->badge, c->badge_css);
        c->badge_css = NULL;
    }
    if (c->info == NULL)
    {
        return;
    }
    has = c->git != NULL && fm_git_badge(c->git, c->info, &text, &css);
    if (has)
    {
        gtk_widget_add_css_class(c->badge, css);
        c->badge_css = css;
    }
    if (!c->big)
    {
        if (has)
        {
            char *tag = g_strdup_printf("[%s]", text);

            gtk_label_set_text(GTK_LABEL(c->badge), tag);
            g_free(tag);
        }
        gtk_widget_set_visible(c->badge, has);
        return;
    }
    /* big cell: same colored tag, but as markup at the end of the name */
    const char *name = g_file_info_get_display_name(c->info);

    if (has)
    {
        GdkRGBA col;
        char *esc = g_markup_escape_text(name, -1);
        char *markup;

        gtk_widget_get_color(c->badge, &col);
        markup = g_strdup_printf("%s <span foreground=\"#%02x%02x%02x\" weight=\"bold\">[%s]</span>", esc,
                                 (guint)(col.red * 255.0f + 0.5f), (guint)(col.green * 255.0f + 0.5f),
                                 (guint)(col.blue * 255.0f + 0.5f), text);
        gtk_label_set_markup(GTK_LABEL(c->label), markup);
        g_free(markup);
        g_free(esc);
    }
    else
    {
        gtk_label_set_text(GTK_LABEL(c->label), name);
    }
}

void fm_cells_refresh_git(FmGit *g)
{
    for (guint i = 0; all_cells != NULL && i < all_cells->len; i++)
    {
        Cell *c = g_ptr_array_index(all_cells, i);

        if (c->git == g)
        {
            update_badge(c);
        }
    }
}

void fm_cells_drop_git(FmGit *g)
{
    for (guint i = 0; all_cells != NULL && i < all_cells->len; i++)
    {
        Cell *c = g_ptr_array_index(all_cells, i);

        if (c->git == g)
        {
            c->git = NULL;
        }
    }
}

void fm_name_cell_bind(GtkWidget *cell, GFileInfo *info, int icon_size, gboolean big, FmGit *git)
{
    Cell *c = g_object_get_data(G_OBJECT(cell), "fm-cell");
    GIcon *icon = g_file_info_get_icon(info);

    fm_thumb_cancel(c->thumb);
    c->thumb = 0;
    gtk_widget_remove_css_class(c->image, "thumb");
    g_clear_object(&c->info);
    c->info = g_object_ref(info);
    gtk_image_set_pixel_size(GTK_IMAGE(c->image), icon_size);
    if (icon != NULL)
    {
        gtk_image_set_from_gicon(GTK_IMAGE(c->image), icon);
    }
    else
    {
        gtk_image_set_from_icon_name(GTK_IMAGE(c->image), "text-x-generic");
    }
    gtk_label_set_text(GTK_LABEL(c->label), g_file_info_get_display_name(info));
    if (g_file_info_get_is_hidden(info) || g_file_info_get_is_backup(info))
    {
        gtk_widget_add_css_class(cell, "dimmed");
    }
    else
    {
        gtk_widget_remove_css_class(cell, "dimmed");
    }
    c->git = git;
    update_badge(c);
    (void)big;
    c->thumb = fm_thumb_get(info, icon_size, on_thumb, c);
}

void fm_name_cell_unbind(GtkWidget *cell)
{
    Cell *c = g_object_get_data(G_OBJECT(cell), "fm-cell");

    if (c != NULL)
    {
        fm_thumb_cancel(c->thumb);
        c->thumb = 0;
        g_clear_object(&c->info);
    }
}

/* ------------------------------------------------------------- input */
typedef struct
{
    FmTab *tab;
    GtkListItem *item;
    GtkSelectionModel *sel;
    GtkWidget *cell;
} Input;

static GFileInfo *item_info(Input *in)
{
    return gtk_list_item_get_item(in->item);
}

static GList *selection_files(GtkSelectionModel *sel)
{
    GList *out = NULL;
    GtkBitset *bits = gtk_selection_model_get_selection(sel);
    GtkBitsetIter it;
    guint pos;

    if (gtk_bitset_iter_init_first(&it, bits, &pos))
    {
        do
        {
            GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(sel), pos);
            GFile *f = info != NULL ? fm_info_file(info) : NULL;

            if (f != NULL)
            {
                out = g_list_prepend(out, g_object_ref(f));
            }
            g_clear_object(&info);
        } while (gtk_bitset_iter_next(&it, &pos));
    }
    gtk_bitset_unref(bits);
    return g_list_reverse(out);
}

static void on_right_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Input *in = data;
    guint pos = gtk_list_item_get_position(in->item);

    if (!gtk_selection_model_is_selected(in->sel, pos))
    {
        gtk_selection_model_select_item(in->sel, pos, TRUE);
    }
    double tx = x, ty = y;
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y), out;

    if (gtk_widget_compute_point(in->cell, fm_tab_widget(in->tab), &p, &out))
    {
        tx = out.x;
        ty = out.y;
    }
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    fm_window_context_menu(fm_tab_window(in->tab), in->tab, fm_tab_widget(in->tab), tx, ty, TRUE);
}

static void on_middle_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Input *in = data;
    GFileInfo *info = item_info(in);

    if (info != NULL && fm_info_is_dir(info))
    {
        fm_window_activate_info(fm_tab_window(in->tab), in->tab, info, TRUE);
    }
}

static GdkContentProvider *on_drag_prepare(GtkDragSource *src, double x, double y, gpointer data)
{
    Input *in = data;
    guint pos = gtk_list_item_get_position(in->item);
    GList *files;

    if (gtk_selection_model_is_selected(in->sel, pos))
    {
        files = selection_files(in->sel);
    }
    else
    {
        GFile *f = fm_info_file(item_info(in));

        files = f != NULL ? g_list_append(NULL, g_object_ref(f)) : NULL;
    }
    if (files == NULL)
    {
        return NULL;
    }
    GSList *sl = NULL;

    for (GList *l = g_list_last(files); l != NULL; l = l->prev)
    {
        sl = g_slist_prepend(sl, l->data);
    }
    GdkFileList *fl = gdk_file_list_new_from_list(sl);
    GValue v = G_VALUE_INIT;

    g_value_init(&v, GDK_TYPE_FILE_LIST);
    g_value_set_boxed(&v, fl);
    GdkContentProvider *cp = gdk_content_provider_new_for_value(&v);

    g_value_unset(&v);
    g_boxed_free(GDK_TYPE_FILE_LIST, fl);
    g_slist_free(sl);
    g_list_free_full(files, g_object_unref);
    return cp;
}

static void on_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data)
{
    Input *in = data;
    GdkPaintable *p = gtk_widget_paintable_new(in->cell);

    gtk_drag_source_set_icon(src, p, 8, 8);
    g_object_unref(p);
}

static gboolean dest_for_drop(Input *in, GFile **dest)
{
    GFileInfo *info = item_info(in);

    if (info != NULL && fm_info_is_dir(info) && fm_info_file(info) != NULL)
    {
        *dest = g_object_ref(fm_info_file(info));
        return TRUE;
    }
    *dest = g_object_ref(fm_tab_dir(in->tab));
    return FALSE;
}

GdkDragAction fm_dnd_pick_action(GtkDropTarget *dt, GList *files, GFile *dest);

static gboolean on_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data)
{
    Input *in = data;
    GFile *dest;

    dest_for_drop(in, &dest);
    GSList *sl = g_value_get_boxed(value);
    GList *files = NULL;

    for (GSList *l = sl; l != NULL; l = l->next)
    {
        files = g_list_append(files, g_object_ref(l->data));
    }
    GdkDragAction act = fm_dnd_pick_action(dt, files, dest);

    fm_ops_transfer(fm_tab_window(in->tab), files, dest, act == GDK_ACTION_MOVE);
    g_list_free_full(files, g_object_unref);
    g_object_unref(dest);
    gtk_widget_remove_css_class(in->cell, "drop-hover");
    return TRUE;
}

static GdkDragAction on_drop_enter(GtkDropTarget *dt, double x, double y, gpointer data)
{
    Input *in = data;
    GFileInfo *info = item_info(in);

    if (info != NULL && fm_info_is_dir(info))
    {
        gtk_widget_add_css_class(in->cell, "drop-hover");
    }
    return GDK_ACTION_COPY | GDK_ACTION_MOVE;
}

static void on_drop_leave(GtkDropTarget *dt, gpointer data)
{
    Input *in = data;

    gtk_widget_remove_css_class(in->cell, "drop-hover");
}

void fm_cell_attach_input(GtkWidget *cell, FmTab *t, GtkListItem *item, GtkSelectionModel *sel)
{
    Input *in = g_new0(Input, 1);

    in->tab = t;
    in->item = item;
    in->sel = sel;
    in->cell = cell;
    g_object_set_data_full(G_OBJECT(cell), "fm-input", in, g_free);

    GtkGesture *rc = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rc), GDK_BUTTON_SECONDARY);
    g_signal_connect(rc, "pressed", G_CALLBACK(on_right_click), in);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(rc));

    GtkGesture *mc = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mc), GDK_BUTTON_MIDDLE);
    g_signal_connect(mc, "released", G_CALLBACK(on_middle_click), in);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(mc));

    GtkDragSource *ds = gtk_drag_source_new();

    gtk_drag_source_set_actions(ds, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(ds, "prepare", G_CALLBACK(on_drag_prepare), in);
    g_signal_connect(ds, "drag-begin", G_CALLBACK(on_drag_begin), in);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(ds));

    GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);

    g_signal_connect(dt, "drop", G_CALLBACK(on_drop), in);
    g_signal_connect(dt, "enter", G_CALLBACK(on_drop_enter), in);
    g_signal_connect(dt, "leave", G_CALLBACK(on_drop_leave), in);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(dt));
}

/* Copy or move? The modifiers decide when they say something (Ctrl copies,
 * Shift moves); otherwise moving inside one drive, copying across drives. */
GdkDragAction fm_dnd_pick_action(GtkDropTarget *dt, GList *files, GFile *dest)
{
    GdkDrop *drop = gtk_drop_target_get_current_drop(dt);
    GdkDragAction acts = drop != NULL ? gdk_drop_get_actions(drop) : (GDK_ACTION_COPY | GDK_ACTION_MOVE);

    acts &= (GDK_ACTION_COPY | GDK_ACTION_MOVE);
    if (acts == GDK_ACTION_COPY || acts == GDK_ACTION_MOVE)
    {
        return acts;
    }
    if (files == NULL || dest == NULL)
    {
        return GDK_ACTION_COPY;
    }
    /* Same mount? Compare the filesystem ids. */
    GFileInfo *a = g_file_query_info(files->data, "id::filesystem", G_FILE_QUERY_INFO_NONE, NULL, NULL);
    GFileInfo *b = g_file_query_info(dest, "id::filesystem", G_FILE_QUERY_INFO_NONE, NULL, NULL);
    gboolean same = FALSE;

    if (a != NULL && b != NULL)
    {
        const char *ia = g_file_info_get_attribute_string(a, "id::filesystem");
        const char *ib = g_file_info_get_attribute_string(b, "id::filesystem");

        same = ia != NULL && ib != NULL && strcmp(ia, ib) == 0;
    }
    g_clear_object(&a);
    g_clear_object(&b);
    return same ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
}

/* ----------------------------------------------- drop on empty space */
static gboolean on_view_drop(GtkDropTarget *dt, const GValue *value, double x, double y,
                             gpointer data)
{
    FmTab *t = data;
    GSList *sl = g_value_get_boxed(value);
    GList *files = NULL;

    for (GSList *l = sl; l != NULL; l = l->next)
    {
        files = g_list_append(files, g_object_ref(l->data));
    }
    GFile *dest = fm_tab_dir(t);
    GdkDragAction act = fm_dnd_pick_action(dt, files, dest);

    /* Dropping a file into the folder it already lives in is a no-op. */
    if (files != NULL)
    {
        GFile *parent = g_file_get_parent(files->data);
        gboolean same = parent != NULL && g_file_equal(parent, dest);

        g_clear_object(&parent);
        if (same && act == GDK_ACTION_MOVE)
        {
            g_list_free_full(files, g_object_unref);
            return TRUE;
        }
    }
    fm_ops_transfer(fm_tab_window(t), files, dest, act == GDK_ACTION_MOVE);
    g_list_free_full(files, g_object_unref);
    return TRUE;
}

void fm_dnd_attach_view(GtkWidget *view, FmTab *t)
{
    GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);

    g_signal_connect(dt, "drop", G_CALLBACK(on_view_drop), t);
    gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(dt));
}
