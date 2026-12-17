/* columns.c : Miller columns. One list per folder along the selected path, and
 * a preview pane at the end when a file is selected. */
#include "fm.h"

#include <string.h>

typedef struct
{
    GtkWidget *outer; /* scrolled window, one per pane */
    GtkWidget *list;
    GtkDirectoryList *dl;
    GtkFilterListModel *filtered;
    GtkCustomFilter *filter;
    GtkSortListModel *sorted;
    GtkMultiSelection *sel;
    GFile *dir;
    int index;
    gboolean preview;
} Pane;

typedef struct
{
    FmTab *tab;
    GtkWidget *scroller;
    GtkWidget *box;
    GPtrArray *panes; /* Pane*, owned */
    char *filter_text;
    GFile *root;
    int focus; /* pane index that last had focus */
} Cols;

#define PANE_WIDTH 250

static Cols *cols_of(GtkWidget *w)
{
    return g_object_get_data(G_OBJECT(w), "fm-cols");
}

static gboolean pane_filter(gpointer item, gpointer data)
{
    Cols *c = data;

    return fm_filter_visible(item, c->filter_text);
}

static void pane_free(Pane *p)
{
    if (p->outer != NULL)
    {
        gtk_box_remove(GTK_BOX(gtk_widget_get_parent(p->outer)), p->outer);
    }
    g_clear_object(&p->dir);
    g_clear_object(&p->sel);
    g_free(p);
}

static void trim_panes(Cols *c, guint keep)
{
    while (c->panes->len > keep)
    {
        Pane *p = g_ptr_array_index(c->panes, c->panes->len - 1);

        g_ptr_array_remove_index(c->panes, c->panes->len - 1);
        pane_free(p);
    }
}

static gboolean scroll_end_cb(gpointer data)
{
    Cols *c = data;
    GtkAdjustment *adj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(c->scroller));

    gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
    return G_SOURCE_REMOVE;
}

static void scroll_to_end(Cols *c)
{
    g_timeout_add(60, scroll_end_cb, c);
}

/* ----------------------------------------------------------- list items */
static void item_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    Pane *p = data;
    Cols *c = g_object_get_data(G_OBJECT(f), "fm-cols");
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *name = fm_name_cell_new(FALSE);
    GtkWidget *chev = mg_glyph(MG_G_CHEV_RIGHT, "chev");

    gtk_widget_set_hexpand(name, TRUE);
    gtk_box_append(GTK_BOX(row), name);
    gtk_box_append(GTK_BOX(row), chev);
    gtk_widget_add_css_class(row, "fm-cell");
    gtk_widget_add_css_class(name, "fm-cell");
    g_object_set_data(G_OBJECT(row), "fm-chev", chev);
    g_object_set_data(G_OBJECT(row), "fm-name", name);
    gtk_list_item_set_child(item, row);
    fm_cell_attach_input(row, c->tab, item, GTK_SELECTION_MODEL(p->sel));
}

static void item_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    GtkWidget *row = gtk_list_item_get_child(item);
    GFileInfo *info = gtk_list_item_get_item(item);

    fm_name_cell_bind(g_object_get_data(G_OBJECT(row), "fm-name"), info, 20, FALSE, NULL);
    gtk_widget_set_visible(g_object_get_data(G_OBJECT(row), "fm-chev"), fm_info_is_dir(info));
}

static void item_unbind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    GtkWidget *row = gtk_list_item_get_child(item);

    fm_name_cell_unbind(g_object_get_data(G_OBJECT(row), "fm-name"));
}

/* -------------------------------------------------------------- preview */
static GtkWidget *preview_new(GFileInfo *info)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *img = gtk_image_new();
    GIcon *icon = g_file_info_get_icon(info);

    gtk_widget_add_css_class(box, "col-preview");
    gtk_widget_set_margin_top(box, 24);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 112);
    if (icon != NULL)
    {
        gtk_image_set_from_gicon(GTK_IMAGE(img), icon);
    }
    gtk_box_append(GTK_BOX(box), img);

    GtkWidget *name = gtk_label_new(g_file_info_get_display_name(info));

    gtk_label_set_wrap(GTK_LABEL(name), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(name), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_justify(GTK_LABEL(name), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class(name, "pv-name");
    gtk_box_append(GTK_BOX(box), name);

    char *kind = fm_kind_text(info);
    char *size = fm_format_size(g_file_info_get_size(info));
    char *date = fm_format_date(info, "time::modified");
    char *meta = g_strdup_printf("%s, %s\nModified %s", kind, size, date);
    GtkWidget *m = gtk_label_new(meta);

    gtk_label_set_justify(GTK_LABEL(m), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class(m, "pv-meta");
    gtk_box_append(GTK_BOX(box), m);
    g_free(kind);
    g_free(size);
    g_free(date);
    g_free(meta);
    return box;
}

/* ---------------------------------------------------------------- panes */
static void on_pane_selection(GtkSelectionModel *m, guint pos, guint n, gpointer data);
static void on_pane_activate(GtkWidget *view, guint pos, gpointer data);

static void on_pane_focus(GtkEventControllerFocus *fc, gpointer data)
{
    Pane *p = data;
    Cols *c = g_object_get_data(G_OBJECT(p->outer), "fm-cols");

    if (c != NULL)
    {
        c->focus = p->index;
    }
}

static Pane *add_pane(Cols *c, GFile *dir)
{
    Pane *p = g_new0(Pane, 1);

    p->index = (int)c->panes->len;
    p->dir = g_object_ref(dir);
    p->dl = gtk_directory_list_new(FM_ATTRS, dir);
    gtk_directory_list_set_monitored(p->dl, fm_dir_monitorable(dir));
    p->filter = gtk_custom_filter_new(pane_filter, c, NULL);
    p->filtered = gtk_filter_list_model_new(G_LIST_MODEL(p->dl), GTK_FILTER(g_object_ref(p->filter)));
    p->sorted = gtk_sort_list_model_new(G_LIST_MODEL(p->filtered),
                                        GTK_SORTER(gtk_custom_sorter_new(fm_sort_compare, NULL, NULL)));
    p->sel = gtk_multi_selection_new(G_LIST_MODEL(p->sorted));

    GtkListItemFactory *f = gtk_signal_list_item_factory_new();

    g_object_set_data(G_OBJECT(f), "fm-cols", c);
    g_signal_connect(f, "setup", G_CALLBACK(item_setup), p);
    g_signal_connect(f, "bind", G_CALLBACK(item_bind), p);
    g_signal_connect(f, "unbind", G_CALLBACK(item_unbind), p);
    p->list = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(p->sel)), f);
    gtk_widget_add_css_class(p->list, "fm-colpane");
    gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(p->list), FALSE);
    g_signal_connect(p->list, "activate", G_CALLBACK(on_pane_activate), p);
    g_signal_connect(p->sel, "selection-changed", G_CALLBACK(on_pane_selection), p);

    GtkEventController *fc = gtk_event_controller_focus_new();

    g_signal_connect(fc, "enter", G_CALLBACK(on_pane_focus), p);
    gtk_widget_add_controller(p->list, fc);

    p->outer = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p->outer), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p->outer), p->list);
    gtk_widget_set_size_request(p->outer, PANE_WIDTH, -1);
    gtk_widget_add_css_class(p->outer, "col-sep");
    g_object_set_data(G_OBJECT(p->outer), "fm-cols", c);
    gtk_box_append(GTK_BOX(c->box), p->outer);
    g_ptr_array_add(c->panes, p);
    return p;
}

static void add_preview(Cols *c, GFileInfo *info)
{
    Pane *p = g_new0(Pane, 1);

    p->index = (int)c->panes->len;
    p->preview = TRUE;
    p->outer = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p->outer), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p->outer), preview_new(info));
    gtk_widget_set_size_request(p->outer, PANE_WIDTH, -1);
    gtk_box_append(GTK_BOX(c->box), p->outer);
    g_ptr_array_add(c->panes, p);
}

static void on_pane_selection(GtkSelectionModel *m, guint pos, guint n, gpointer data)
{
    Pane *p = data;
    Cols *c = g_object_get_data(G_OBJECT(p->outer), "fm-cols");

    trim_panes(c, (guint)p->index + 1);
    GtkBitset *bits = gtk_selection_model_get_selection(m);

    if (gtk_bitset_get_size(bits) == 1)
    {
        GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(m), gtk_bitset_get_minimum(bits));

        if (info != NULL)
        {
            GFile *f = fm_info_file(info);

            if (f != NULL && fm_info_is_dir(info))
            {
                add_pane(c, f);
            }
            else
            {
                add_preview(c, info);
            }
            g_object_unref(info);
        }
        scroll_to_end(c);
    }
    gtk_bitset_unref(bits);
    fm_window_selection_changed(fm_tab_window(c->tab), c->tab);
}

static void on_pane_activate(GtkWidget *view, guint pos, gpointer data)
{
    Pane *p = data;
    Cols *c = g_object_get_data(G_OBJECT(p->outer), "fm-cols");
    GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(p->sel), pos);

    if (info != NULL)
    {
        fm_window_activate_info(fm_tab_window(c->tab), c->tab, info, FALSE);
        g_object_unref(info);
    }
}

/* ------------------------------------------------------------------ API */
static void on_cols_destroy(gpointer data)
{
    Cols *c = data;

    for (guint i = 0; i < c->panes->len; i++)
    {
        Pane *p = g_ptr_array_index(c->panes, i);

        if (p->filter != NULL)
        {
            gtk_custom_filter_set_filter_func(p->filter, NULL, NULL, NULL);
        }
        g_clear_object(&p->dir);
        g_free(p);
    }
    g_ptr_array_free(c->panes, TRUE);
    g_clear_object(&c->root);
    g_free(c->filter_text);
    g_free(c);
}

GtkWidget *fm_columns_new(FmTab *t)
{
    Cols *c = g_new0(Cols, 1);

    c->tab = t;
    c->panes = g_ptr_array_new();
    c->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    c->scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(c->scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(c->scroller), c->box);
    gtk_widget_add_css_class(c->scroller, "fm-columns");
    g_object_set_data_full(G_OBJECT(c->scroller), "fm-cols", c, on_cols_destroy);
    return c->scroller;
}

void fm_columns_set_root(GtkWidget *w, GFile *root)
{
    Cols *c = cols_of(w);

    trim_panes(c, 0);
    g_clear_object(&c->root);
    c->root = g_object_ref(root);
    add_pane(c, root);
    fm_window_selection_changed(fm_tab_window(c->tab), c->tab);
}

GList *fm_columns_selected_infos(GtkWidget *w)
{
    Cols *c = cols_of(w);

    for (int i = (int)c->panes->len - 1; i >= 0; i--)
    {
        Pane *p = g_ptr_array_index(c->panes, (guint)i);

        if (p->preview)
        {
            continue;
        }
        GtkBitset *bits = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(p->sel));

        if (gtk_bitset_is_empty(bits))
        {
            gtk_bitset_unref(bits);
            continue;
        }
        GList *out = NULL;
        GtkBitsetIter it;
        guint pos;

        if (gtk_bitset_iter_init_first(&it, bits, &pos))
        {
            do
            {
                GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(p->sel), pos);

                if (info != NULL)
                {
                    out = g_list_prepend(out, info);
                }
            } while (gtk_bitset_iter_next(&it, &pos));
        }
        gtk_bitset_unref(bits);
        return g_list_reverse(out);
    }
    return NULL;
}

void fm_columns_apply_prefs(GtkWidget *w)
{
    Cols *c = cols_of(w);

    for (guint i = 0; i < c->panes->len; i++)
    {
        Pane *p = g_ptr_array_index(c->panes, i);

        if (!p->preview)
        {
            gtk_filter_changed(GTK_FILTER(p->filter), GTK_FILTER_CHANGE_DIFFERENT);
            gtk_sorter_changed(gtk_sort_list_model_get_sorter(p->sorted), GTK_SORTER_CHANGE_DIFFERENT);
        }
    }
}

void fm_columns_set_filter(GtkWidget *w, const char *text)
{
    Cols *c = cols_of(w);

    g_free(c->filter_text);
    c->filter_text = (text != NULL && text[0] != '\0') ? g_utf8_strdown(text, -1) : NULL;
    fm_columns_apply_prefs(w);
}

static Pane *focus_pane(Cols *c)
{
    if (c->panes->len == 0)
    {
        return NULL;
    }
    int i = c->focus;

    if (i < 0 || i >= (int)c->panes->len)
    {
        i = (int)c->panes->len - 1;
    }
    while (i > 0 && ((Pane *)g_ptr_array_index(c->panes, (guint)i))->preview)
    {
        i--;
    }
    return g_ptr_array_index(c->panes, (guint)i);
}

void fm_columns_focus(GtkWidget *w)
{
    Cols *c = cols_of(w);
    Pane *p = focus_pane(c);

    if (p != NULL)
    {
        gtk_widget_grab_focus(p->list);
    }
}

void fm_columns_select_all(GtkWidget *w)
{
    Pane *p = focus_pane(cols_of(w));

    if (p != NULL)
    {
        gtk_selection_model_select_all(GTK_SELECTION_MODEL(p->sel));
    }
}

static void select_in(Pane *p, guint pos)
{
    gtk_list_view_scroll_to(GTK_LIST_VIEW(p->list), pos, GTK_LIST_SCROLL_FOCUS | GTK_LIST_SCROLL_SELECT, NULL);
}

void fm_columns_move(GtkWidget *w, int dx, int dy)
{
    Cols *c = cols_of(w);
    Pane *p = focus_pane(c);

    if (p == NULL)
    {
        return;
    }
    if (dy != 0)
    {
        guint n = g_list_model_get_n_items(G_LIST_MODEL(p->sel));
        GtkBitset *bits = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(p->sel));
        gint64 cur = gtk_bitset_is_empty(bits) ? (dy > 0 ? -1 : (gint64)n) : (gint64)gtk_bitset_get_minimum(bits);

        gtk_bitset_unref(bits);
        gint64 next = cur + dy;

        if (n > 0)
        {
            next = next < 0 ? 0 : (next >= (gint64)n ? (gint64)n - 1 : next);
            select_in(p, (guint)next);
        }
    }
    else if (dx > 0)
    {
        if (p->index + 1 < (int)c->panes->len)
        {
            Pane *nx = g_ptr_array_index(c->panes, (guint)p->index + 1);

            if (!nx->preview && g_list_model_get_n_items(G_LIST_MODEL(nx->sel)) > 0)
            {
                select_in(nx, 0);
                gtk_widget_grab_focus(nx->list);
            }
        }
    }
    else if (dx < 0 && p->index > 0)
    {
        Pane *pv = g_ptr_array_index(c->panes, (guint)p->index - 1);

        gtk_widget_grab_focus(pv->list);
    }
}
