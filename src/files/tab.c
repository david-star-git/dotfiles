/* tab.c : one folder view. A tab owns the directory model (GtkDirectoryList ->
 * filter -> sort -> selection) and three ways to look at it: list, icons and
 * Miller columns. History lives here too. */
#include "fm.h"

#include <string.h>

struct FmTab
{
    FmWindow *win;
    GtkWidget *root;       /* overlay: stack + empty label */
    GtkWidget *stack;
    GtkWidget *empty;
    GtkWidget *empty_box;
    GtkWidget *empty_btn;
    GtkWidget *colview;
    GtkWidget *gridview;
    GtkWidget *columns;
    GtkColumnViewColumn *cols[4];

    GtkDirectoryList *dl;
    GtkFilterListModel *filtered;
    GtkCustomFilter *filter;
    GtkSortListModel *sorted;
    GtkCustomSorter *sorter;
    GtkMultiSelection *sel;

    GFile *dir;
    GPtrArray *history;
    int hpos;
    char *filter_text;
    GList *select_after;
    gboolean syncing;
    int grid_size;
    guint status_idle;
    FmGit *git;
    guint git_timer;
};

/* ------------------------------------------------------------- helpers */
static const char *lckey(GFileInfo *info)
{
    const char *key = g_object_get_data(G_OBJECT(info), "fm-lckey");

    if (key == NULL)
    {
        const char *name = g_file_info_get_display_name(info);
        char *k = g_utf8_strdown(name != NULL ? name : "", -1);

        g_object_set_data_full(G_OBJECT(info), "fm-lckey", k, g_free);
        key = k;
    }
    return key;
}

gboolean fm_filter_visible(GFileInfo *info, const char *lc_filter)
{
    FmPrefs *p = fm_prefs();

    if (!p->show_hidden)
    {
        const char *name = g_file_info_get_name(info);

        if (fm_info_hidden(info) || (name != NULL && name[0] == '.'))
        {
            return FALSE;
        }
    }
    if (lc_filter != NULL && lc_filter[0] != '\0')
    {
        return strstr(lckey(info), lc_filter) != NULL;
    }
    return TRUE;
}

static gboolean filter_func(gpointer item, gpointer data)
{
    FmTab *t = data;

    return fm_filter_visible(item, t->filter_text);
}

int fm_sort_compare(gconstpointer a, gconstpointer b, gpointer data);

static int sort_func(gconstpointer a, gconstpointer b, gpointer data)
{
    return fm_sort_compare(a, b, data);
}

int fm_sort_compare(gconstpointer a, gconstpointer b, gpointer data)
{
    GFileInfo *ia = (GFileInfo *)a, *ib = (GFileInfo *)b;
    FmPrefs *p = fm_prefs();
    gboolean da = fm_info_is_dir(ia), db = fm_info_is_dir(ib);

    if (p->folders_first && da != db)
    {
        return da ? -1 : 1;
    }
    int r = 0;

    switch (p->sort)
    {
    case FM_SORT_MODIFIED:
    {
        guint64 ta = g_file_info_get_attribute_uint64(ia, "time::modified");
        guint64 tb = g_file_info_get_attribute_uint64(ib, "time::modified");

        r = ta < tb ? -1 : (ta > tb ? 1 : 0);
        break;
    }
    case FM_SORT_SIZE:
    {
        gint64 sa = da ? 0 : g_file_info_get_size(ia);
        gint64 sb = db ? 0 : g_file_info_get_size(ib);

        r = sa < sb ? -1 : (sa > sb ? 1 : 0);
        break;
    }
    case FM_SORT_KIND:
    {
        const char *ka = g_file_info_get_content_type(ia);
        const char *kb = g_file_info_get_content_type(ib);

        r = g_strcmp0(ka, kb);
        break;
    }
    default:
        break;
    }
    if (r != 0)
    {
        return p->ascending ? r : -r;
    }
    r = strcmp(fm_ckey(ia), fm_ckey(ib));
    if (p->sort == FM_SORT_NAME && !p->ascending)
    {
        r = -r;
    }
    return r;
}

static int dummy_cmp(gconstpointer a, gconstpointer b, gpointer data)
{
    return 0;
}

FmWindow *fm_tab_window(FmTab *t)
{
    return t->win;
}

GtkWidget *fm_tab_widget(FmTab *t)
{
    return t->root;
}

GFile *fm_tab_dir(FmTab *t)
{
    return t->dir;
}

gboolean fm_tab_loading(FmTab *t)
{
    return t->dl != NULL && gtk_directory_list_is_loading(t->dl);
}

guint fm_tab_n_items(FmTab *t)
{
    return g_list_model_get_n_items(G_LIST_MODEL(t->sel));
}

gint64 fm_tab_total_size(FmTab *t)
{
    gint64 total = 0;
    guint n = fm_tab_n_items(t);

    for (guint i = 0; i < n; i++)
    {
        GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(t->sel), i);

        if (info != NULL && !fm_info_is_dir(info))
        {
            total += g_file_info_get_size(info);
        }
        g_clear_object(&info);
    }
    return total;
}

static gboolean is_columns(FmTab *t)
{
    return fm_prefs()->view == FM_VIEW_COLUMNS;
}

GList *fm_tab_selected_infos(FmTab *t)
{
    if (is_columns(t) && t->columns != NULL)
    {
        return fm_columns_selected_infos(t->columns);
    }
    GList *out = NULL;
    GtkBitset *bits = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
    GtkBitsetIter it;
    guint pos;

    if (gtk_bitset_iter_init_first(&it, bits, &pos))
    {
        do
        {
            GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(t->sel), pos);

            if (info != NULL)
            {
                out = g_list_prepend(out, info);
            }
        } while (gtk_bitset_iter_next(&it, &pos));
    }
    gtk_bitset_unref(bits);
    return g_list_reverse(out);
}

GList *fm_tab_selected(FmTab *t)
{
    GList *infos = fm_tab_selected_infos(t);
    GList *out = NULL;

    for (GList *l = infos; l != NULL; l = l->next)
    {
        GFile *f = fm_info_file(l->data);

        if (f != NULL)
        {
            out = g_list_prepend(out, g_object_ref(f));
        }
    }
    g_list_free_full(infos, g_object_unref);
    return g_list_reverse(out);
}

GFileInfo *fm_tab_info_for(FmTab *t, GFile *f)
{
    guint n = fm_tab_n_items(t);

    for (guint i = 0; i < n; i++)
    {
        GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(t->sel), i);
        GFile *g = info != NULL ? fm_info_file(info) : NULL;

        if (g != NULL && g_file_equal(g, f))
        {
            return info;
        }
        g_clear_object(&info);
    }
    return NULL;
}

/* ------------------------------------------------------------ selection */
static void scroll_and_select(FmTab *t, guint pos)
{
    if (t->colview != NULL)
    {
        gtk_column_view_scroll_to(GTK_COLUMN_VIEW(t->colview), pos, NULL,
                                  GTK_LIST_SCROLL_FOCUS | GTK_LIST_SCROLL_SELECT, NULL);
    }
    if (t->gridview != NULL)
    {
        gtk_grid_view_scroll_to(GTK_GRID_VIEW(t->gridview), pos,
                                GTK_LIST_SCROLL_FOCUS | GTK_LIST_SCROLL_SELECT, NULL);
    }
}

void fm_tab_select_files(FmTab *t, GList *files)
{
    if (is_columns(t))
    {
        return;
    }
    guint n = fm_tab_n_items(t);
    gboolean first = TRUE;

    for (guint i = 0; i < n; i++)
    {
        GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(t->sel), i);
        GFile *f = info != NULL ? fm_info_file(info) : NULL;

        for (GList *l = files; f != NULL && l != NULL; l = l->next)
        {
            if (g_file_equal(f, l->data))
            {
                if (first)
                {
                    scroll_and_select(t, i);
                    first = FALSE;
                }
                else
                {
                    gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), i, FALSE);
                }
                break;
            }
        }
        g_clear_object(&info);
    }
}

static void apply_pending_selection(FmTab *t)
{
    if (t->select_after == NULL)
    {
        return;
    }
    GList *files = t->select_after;

    t->select_after = NULL;
    fm_tab_select_files(t, files);
    g_list_free_full(files, g_object_unref);
}

/* Select FILES now if the folder is loaded, otherwise as soon as it finishes loading. */
void fm_tab_select_when_loaded(FmTab *t, GList *files)
{
    if (!fm_tab_loading(t) && fm_tab_n_items(t) > 0)
    {
        fm_tab_select_files(t, files);
        return;
    }
    g_list_free_full(t->select_after, g_object_unref);
    t->select_after = NULL;
    for (GList *l = files; l != NULL; l = l->next)
    {
        t->select_after = g_list_append(t->select_after, g_object_ref(l->data));
    }
}

void fm_tab_select_all(FmTab *t)
{
    if (is_columns(t) && t->columns != NULL)
    {
        fm_columns_select_all(t->columns);
        return;
    }
    gtk_selection_model_select_all(GTK_SELECTION_MODEL(t->sel));
}

void fm_tab_select_none(FmTab *t)
{
    if (!is_columns(t))
    {
        gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel));
    }
}

static guint first_selected(FmTab *t, gboolean *found)
{
    GtkBitset *bits = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
    gboolean empty = gtk_bitset_is_empty(bits);
    guint pos = empty ? 0 : gtk_bitset_get_minimum(bits);

    gtk_bitset_unref(bits);
    *found = !empty;
    return pos;
}

static guint last_selected(FmTab *t)
{
    GtkBitset *bits = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
    guint pos = gtk_bitset_is_empty(bits) ? 0 : gtk_bitset_get_maximum(bits);

    gtk_bitset_unref(bits);
    return pos;
}

static int grid_columns(FmTab *t)
{
    int w = gtk_widget_get_width(t->gridview);
    int cell = t->grid_size + 28;
    int c = cell > 0 ? w / cell : 1;

    return c < 1 ? 1 : c;
}

void fm_tab_move_focus(FmTab *t, int dx, int dy)
{
    if (is_columns(t) && t->columns != NULL)
    {
        fm_columns_move(t->columns, dx, dy);
        return;
    }
    guint n = fm_tab_n_items(t);

    if (n == 0)
    {
        return;
    }
    gboolean grid = fm_prefs()->view == FM_VIEW_ICONS;

    if (!grid && dx != 0)
    {
        if (dx < 0)
        {
            fm_tab_up(t);
        }
        else
        {
            GList *infos = fm_tab_selected_infos(t);

            if (infos != NULL)
            {
                fm_window_activate_info(t->win, t, infos->data, FALSE);
            }
            g_list_free_full(infos, g_object_unref);
        }
        return;
    }
    gboolean found;
    guint cur = dy > 0 ? last_selected(t) : first_selected(t, &found);
    gint64 delta = grid ? dx + (gint64)dy * grid_columns(t) : dy;
    gint64 next;

    first_selected(t, &found);
    next = found ? (gint64)cur + delta : (delta < 0 ? (gint64)n - 1 : 0);
    if (next < 0)
    {
        next = 0;
    }
    if (next >= (gint64)n)
    {
        next = (gint64)n - 1;
    }
    scroll_and_select(t, (guint)next);
}

void fm_tab_jump(FmTab *t, gboolean end)
{
    guint n = fm_tab_n_items(t);

    if (is_columns(t) || n == 0)
    {
        return;
    }
    scroll_and_select(t, end ? n - 1 : 0);
}

void fm_tab_grab_focus(FmTab *t)
{
    switch (fm_prefs()->view)
    {
    case FM_VIEW_LIST:
        gtk_widget_grab_focus(t->colview);
        break;
    case FM_VIEW_ICONS:
        gtk_widget_grab_focus(t->gridview);
        break;
    default:
        if (t->columns != NULL)
        {
            fm_columns_focus(t->columns);
        }
        break;
    }
}

/* -------------------------------------------------------------- status */
static gboolean status_idle_cb(gpointer data)
{
    FmTab *t = data;

    t->status_idle = 0;
    if (t->empty != NULL)
    {
        gboolean none = fm_tab_n_items(t) == 0 && !fm_tab_loading(t) && !is_columns(t);
        gboolean denied = FALSE;

        if (none)
        {
            const GError *err = gtk_directory_list_get_error(t->dl);

            if (err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED))
            {
                gtk_label_set_text(GTK_LABEL(t->empty), "You don't have permission to open this folder");
                denied = !fm_admin_mode();
            }
            else if (err != NULL)
            {
                char *msg = g_strdup_printf("Can't open this folder\n%s", err->message);

                gtk_label_set_text(GTK_LABEL(t->empty), msg);
                g_free(msg);
            }
            else if (t->filter_text != NULL && t->filter_text[0] != '\0')
            {
                gtk_label_set_text(GTK_LABEL(t->empty), "No matches");
            }
            else
            {
                gtk_label_set_text(GTK_LABEL(t->empty), "This folder is empty");
            }
        }
        gtk_widget_set_visible(t->empty_btn, denied);
        gtk_widget_set_can_target(t->empty_box, denied);
        gtk_widget_set_visible(t->empty_box, none);
    }
    fm_window_status_refresh(t->win);
    return G_SOURCE_REMOVE;
}

static void schedule_status(FmTab *t)
{
    if (t->status_idle == 0)
    {
        t->status_idle = g_idle_add(status_idle_cb, t);
    }
}

static gboolean git_timer_cb(gpointer data)
{
    FmTab *t = data;

    t->git_timer = 0;
    fm_git_load(t->git, t->dir);
    return G_SOURCE_REMOVE;
}

static void on_git_changed(gpointer data)
{
    FmTab *t = data;

    fm_cells_refresh_git(t->git);
    fm_window_status_refresh(t->win);
}

const char *fm_tab_git_branch(FmTab *t, guint *n_changed)
{
    if (n_changed != NULL)
    {
        *n_changed = fm_git_n_changed(t->git);
    }
    return fm_git_branch(t->git);
}

static void on_items_changed(GListModel *m, guint pos, guint removed, guint added, gpointer data)
{
    FmTab *t = data;

    /* files changed on disk inside a repository: refresh the badges, debounced */
    if (t->git != NULL && t->git_timer == 0 && fm_git_branch(t->git) != NULL)
    {
        t->git_timer = g_timeout_add(800, git_timer_cb, t);
    }
    schedule_status(t);
}

static void on_selection_changed(GtkSelectionModel *m, guint pos, guint n, gpointer data)
{
    FmTab *t = data;

    fm_window_selection_changed(t->win, t);
}

static void on_loading_changed(GObject *o, GParamSpec *ps, gpointer data)
{
    FmTab *t = data;

    if (!gtk_directory_list_is_loading(t->dl))
    {
        apply_pending_selection(t);
    }
    schedule_status(t);
}

static void on_error_changed(GObject *o, GParamSpec *ps, gpointer data)
{
    FmTab *t = data;
    const GError *err = gtk_directory_list_get_error(t->dl);

    if (err != NULL && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED))
    {
        char *msg = g_strdup_printf("Can't open this folder: %s", err->message);

        fm_toast(t->win, msg);
        g_free(msg);
    }
    schedule_status(t);
}

/* ------------------------------------------------------------ factories */
static void on_activate(GtkWidget *view, guint pos, gpointer data)
{
    FmTab *t = data;
    GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(t->sel), pos);

    if (info != NULL)
    {
        fm_window_activate_info(t->win, t, info, FALSE);
        g_object_unref(info);
    }
}

static void mark_cell(GtkWidget *w)
{
    gtk_widget_add_css_class(w, "fm-cell");
}

static void name_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    FmTab *t = data;
    GtkWidget *cell = fm_name_cell_new(FALSE);

    mark_cell(cell);
    gtk_list_item_set_child(item, cell);
    fm_cell_attach_input(cell, t, item, GTK_SELECTION_MODEL(t->sel));
}

static void name_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    FmTab *t = data;
    GtkWidget *cell = gtk_list_item_get_child(item);

    fm_name_cell_bind(cell, gtk_list_item_get_item(item), 20, FALSE, t->git);
}

static void name_unbind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    fm_name_cell_unbind(gtk_list_item_get_child(item));
}

typedef enum
{
    COL_DATE,
    COL_SIZE,
    COL_KIND
} ColKind;

static void text_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    FmTab *t = g_object_get_data(G_OBJECT(f), "fm-tab");
    GtkWidget *label = gtk_label_new("");

    gtk_label_set_xalign(GTK_LABEL(label), GPOINTER_TO_INT(data) == COL_SIZE ? 1.0f : 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(label, "col-text");
    mark_cell(label);
    gtk_list_item_set_child(item, label);
    fm_cell_attach_input(label, t, item, GTK_SELECTION_MODEL(t->sel));
}

static void text_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    GtkWidget *label = gtk_list_item_get_child(item);
    GFileInfo *info = gtk_list_item_get_item(item);
    char *s = NULL;

    switch (GPOINTER_TO_INT(data))
    {
    case COL_DATE:
        s = fm_format_date(info, "time::modified");
        break;
    case COL_SIZE:
        s = fm_info_is_dir(info) ? g_strdup("--") : fm_format_size(g_file_info_get_size(info));
        break;
    default:
        s = fm_kind_text(info);
        break;
    }
    gtk_label_set_text(GTK_LABEL(label), s);
    g_free(s);
}

static void grid_setup(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    FmTab *t = data;
    GtkWidget *cell = fm_name_cell_new(TRUE);

    mark_cell(cell);
    gtk_widget_set_size_request(cell, t->grid_size + 20, -1);
    gtk_list_item_set_child(item, cell);
    fm_cell_attach_input(cell, t, item, GTK_SELECTION_MODEL(t->sel));
}

static void grid_bind(GtkSignalListItemFactory *f, GtkListItem *item, gpointer data)
{
    FmTab *t = data;

    fm_name_cell_bind(gtk_list_item_get_child(item), gtk_list_item_get_item(item), t->grid_size, TRUE, t->git);
}

static void build_grid_factory(FmTab *t)
{
    GtkListItemFactory *f = gtk_signal_list_item_factory_new();

    t->grid_size = fm_prefs()->icon_size;
    g_signal_connect(f, "setup", G_CALLBACK(grid_setup), t);
    g_signal_connect(f, "bind", G_CALLBACK(grid_bind), t);
    g_signal_connect(f, "unbind", G_CALLBACK(name_unbind), t);
    gtk_grid_view_set_factory(GTK_GRID_VIEW(t->gridview), f);
    g_object_unref(f);
}

static void on_header_sort_changed(GtkSorter *s, GtkSorterChange change, gpointer data)
{
    FmTab *t = data;

    if (t->syncing)
    {
        return;
    }
    GtkColumnViewSorter *cs = GTK_COLUMN_VIEW_SORTER(s);
    GtkColumnViewColumn *col = gtk_column_view_sorter_get_primary_sort_column(cs);

    if (col == NULL)
    {
        return;
    }
    FmPrefs *p = fm_prefs();

    p->sort = (FmSort)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(col), "fm-sort"));
    p->ascending = gtk_column_view_sorter_get_primary_sort_order(cs) == GTK_SORT_ASCENDING;
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

/* Empty space: left click clears the selection, right click opens the menu. */
static gboolean click_on_cell(GtkWidget *root, double x, double y)
{
    GtkWidget *w = gtk_widget_pick(root, x, y, GTK_PICK_DEFAULT);

    while (w != NULL && w != root)
    {
        if (gtk_widget_has_css_class(w, "fm-cell") || GTK_IS_SCROLLBAR(w))
        {
            return TRUE;
        }
        w = gtk_widget_get_parent(w);
    }
    return FALSE;
}

static void on_bg_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    FmTab *t = data;
    GtkWidget *root = t->root;
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));

    if (click_on_cell(root, x, y))
    {
        return;
    }
    /* Header row of the list: ignore. */
    GtkWidget *w = gtk_widget_pick(root, x, y, GTK_PICK_DEFAULT);

    for (GtkWidget *p = w; p != NULL; p = gtk_widget_get_parent(p))
    {
        if (g_strcmp0(gtk_widget_get_css_name(p), "header") == 0)
        {
            return;
        }
    }
    if (button == GDK_BUTTON_PRIMARY)
    {
        fm_tab_select_none(t);
    }
    else if (button == GDK_BUTTON_SECONDARY)
    {
        fm_tab_select_none(t);
        fm_window_context_menu(t->win, t, root, x, y, FALSE);
    }
}

static GtkColumnViewColumn *add_col(FmTab *t, const char *title, GtkListItemFactory *f, int fixed,
                                    gboolean expand, FmSort key)
{
    GtkColumnViewColumn *c = gtk_column_view_column_new(title, f);
    GtkSorter *dummy = GTK_SORTER(gtk_custom_sorter_new(dummy_cmp, NULL, NULL));

    gtk_column_view_column_set_sorter(c, dummy);
    g_object_unref(dummy);
    if (fixed > 0)
    {
        gtk_column_view_column_set_fixed_width(c, fixed);
    }
    gtk_column_view_column_set_expand(c, expand);
    gtk_column_view_column_set_resizable(c, TRUE);
    g_object_set_data(G_OBJECT(c), "fm-sort", GINT_TO_POINTER(key));
    gtk_column_view_append_column(GTK_COLUMN_VIEW(t->colview), c);
    t->cols[key] = c;
    g_object_unref(c);
    return c;
}

static void build_views(FmTab *t)
{
    /* list */
    t->colview = gtk_column_view_new(GTK_SELECTION_MODEL(g_object_ref(t->sel)));
    gtk_widget_add_css_class(t->colview, "fm-list");
    gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(t->colview), TRUE);
    gtk_column_view_set_show_row_separators(GTK_COLUMN_VIEW(t->colview), FALSE);
    gtk_column_view_set_single_click_activate(GTK_COLUMN_VIEW(t->colview), FALSE);
    g_signal_connect(t->colview, "activate", G_CALLBACK(on_activate), t);

    GtkListItemFactory *nf = gtk_signal_list_item_factory_new();

    g_signal_connect(nf, "setup", G_CALLBACK(name_setup), t);
    g_signal_connect(nf, "bind", G_CALLBACK(name_bind), t);
    g_signal_connect(nf, "unbind", G_CALLBACK(name_unbind), t);
    add_col(t, "Name", nf, 0, TRUE, FM_SORT_NAME);

    static const struct
    {
        const char *title;
        int width;
        ColKind kind;
        FmSort key;
    } cols[] = {
        { "Date Modified", 160, COL_DATE, FM_SORT_MODIFIED },
        { "Size", 90, COL_SIZE, FM_SORT_SIZE },
        { "Kind", 170, COL_KIND, FM_SORT_KIND },
    };

    for (guint i = 0; i < G_N_ELEMENTS(cols); i++)
    {
        GtkListItemFactory *f = gtk_signal_list_item_factory_new();

        g_object_set_data(G_OBJECT(f), "fm-tab", t);
        g_signal_connect(f, "setup", G_CALLBACK(text_setup), GINT_TO_POINTER(cols[i].kind));
        g_signal_connect(f, "bind", G_CALLBACK(text_bind), GINT_TO_POINTER(cols[i].kind));
        add_col(t, cols[i].title, f, cols[i].width, FALSE, cols[i].key);
    }
    g_signal_connect(gtk_column_view_get_sorter(GTK_COLUMN_VIEW(t->colview)), "changed",
                     G_CALLBACK(on_header_sort_changed), t);

    GtkWidget *sw1 = gtk_scrolled_window_new();

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw1), t->colview);
    gtk_widget_set_vexpand(sw1, TRUE);

    /* icons */
    t->gridview = gtk_grid_view_new(GTK_SELECTION_MODEL(g_object_ref(t->sel)), NULL);
    gtk_widget_add_css_class(t->gridview, "fm-grid");
    gtk_grid_view_set_enable_rubberband(GTK_GRID_VIEW(t->gridview), TRUE);
    gtk_grid_view_set_single_click_activate(GTK_GRID_VIEW(t->gridview), FALSE);
    gtk_grid_view_set_max_columns(GTK_GRID_VIEW(t->gridview), 40);
    build_grid_factory(t);
    g_signal_connect(t->gridview, "activate", G_CALLBACK(on_activate), t);

    GtkWidget *sw2 = gtk_scrolled_window_new();

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw2), t->gridview);

    t->stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(t->stack), sw1, "list");
    gtk_stack_add_named(GTK_STACK(t->stack), sw2, "icons");
}

/* ------------------------------------------------------------- navigation */
static void history_push(FmTab *t, GFile *dir)
{
    if (t->hpos >= 0 && t->hpos < (int)t->history->len &&
        g_file_equal(g_ptr_array_index(t->history, t->hpos), dir))
    {
        return;
    }
    while ((int)t->history->len > t->hpos + 1)
    {
        g_ptr_array_remove_index(t->history, t->history->len - 1);
    }
    g_ptr_array_add(t->history, g_object_ref(dir));
    t->hpos = (int)t->history->len - 1;
}

static void navigate(FmTab *t, GFile *dir)
{
    if (fm_arch_stale(t->win, dir))
    {
        return; /* the staging folder was cleaned up: the archive opens again instead */
    }
    g_object_ref(dir);
    g_clear_object(&t->dir);
    t->dir = dir;
    g_free(t->filter_text);
    t->filter_text = NULL;
    gtk_filter_changed(GTK_FILTER(t->filter), GTK_FILTER_CHANGE_DIFFERENT);
    gtk_directory_list_set_monitored(t->dl, fm_dir_monitorable(dir)); /* GVfs servers cannot be watched */
    gtk_directory_list_set_file(t->dl, dir);
    if (is_columns(t) && t->columns != NULL)
    {
        fm_columns_set_root(t->columns, dir);
    }
    fm_git_load(t->git, dir);
    fm_window_tab_changed(t->win, t);
    schedule_status(t);
}

void fm_tab_load(FmTab *t, GFile *dir, gboolean push)
{
    if (push)
    {
        history_push(t, dir);
    }
    navigate(t, dir);
}

void fm_tab_reload(FmTab *t)
{
    if (t->dir != NULL)
    {
        gtk_directory_list_set_file(t->dl, NULL);
        gtk_directory_list_set_file(t->dl, t->dir);
        fm_git_load(t->git, t->dir);
        if (is_columns(t) && t->columns != NULL)
        {
            fm_columns_set_root(t->columns, t->dir);
        }
    }
}

void fm_tab_back(FmTab *t)
{
    if (fm_tab_can_back(t))
    {
        t->hpos--;
        navigate(t, g_ptr_array_index(t->history, t->hpos));
    }
}

void fm_tab_forward(FmTab *t)
{
    if (fm_tab_can_forward(t))
    {
        t->hpos++;
        navigate(t, g_ptr_array_index(t->history, t->hpos));
    }
}

void fm_tab_up(FmTab *t)
{
    GFile *asrc = t->dir != NULL ? fm_arch_root_source(t->dir) : NULL;
    GFile *parent;

    if (asrc != NULL)
    {
        /* the top of an archive: up is the folder the archive lies in */
        parent = g_file_get_parent(asrc);
        if (parent != NULL)
        {
            g_list_free_full(t->select_after, g_object_unref);
            t->select_after = g_list_append(NULL, g_object_ref(asrc));
            fm_tab_load(t, parent, TRUE);
            g_object_unref(parent);
        }
        g_object_unref(asrc);
        return;
    }
    parent = t->dir != NULL ? g_file_get_parent(t->dir) : NULL;

    if (parent == NULL)
    {
        return;
    }
    g_list_free_full(t->select_after, g_object_unref);
    t->select_after = g_list_append(NULL, g_object_ref(t->dir));
    fm_tab_load(t, parent, TRUE);
    g_object_unref(parent);
}

gboolean fm_tab_can_back(FmTab *t)
{
    return t->hpos > 0;
}

gboolean fm_tab_can_forward(FmTab *t)
{
    return t->hpos + 1 < (int)t->history->len;
}

char *fm_tab_title(FmTab *t)
{
    if (t->dir == NULL)
    {
        return g_strdup("Files");
    }
    char *uri = g_file_get_uri(t->dir);
    char *title;
    char *atitle = fm_arch_title(t->dir);

    if (atitle != NULL)
    {
        title = atitle;
    }
    else if (g_str_has_prefix(uri, "trash:"))
    {
        title = g_strdup("Trash");
    }
    else if (g_file_has_uri_scheme(t->dir, "file"))
    {
        char *path = g_file_get_path(t->dir);

        if (path != NULL && strcmp(path, g_get_home_dir()) == 0)
        {
            title = g_strdup(g_get_user_name());
        }
        else if (path != NULL && strcmp(path, "/") == 0)
        {
            title = g_strdup("/");
        }
        else
        {
            title = g_file_get_basename(t->dir);
        }
        g_free(path);
    }
    else
    {
        title = g_file_get_basename(t->dir);
    }
    g_free(uri);
    return title;
}

/* ----------------------------------------------------------------- prefs */
void fm_tab_set_filter(FmTab *t, const char *text)
{
    g_free(t->filter_text);
    t->filter_text = (text != NULL && text[0] != '\0') ? g_utf8_strdown(text, -1) : NULL;
    gtk_filter_changed(GTK_FILTER(t->filter), GTK_FILTER_CHANGE_DIFFERENT);
    if (t->columns != NULL)
    {
        fm_columns_set_filter(t->columns, text);
    }
    schedule_status(t);
}

void fm_tab_apply_prefs(FmTab *t)
{
    FmPrefs *p = fm_prefs();

    t->syncing = TRUE;
    gtk_sorter_changed(GTK_SORTER(t->sorter), GTK_SORTER_CHANGE_DIFFERENT);
    gtk_filter_changed(GTK_FILTER(t->filter), GTK_FILTER_CHANGE_DIFFERENT);
    gtk_column_view_sort_by_column(GTK_COLUMN_VIEW(t->colview), t->cols[p->sort],
                                   p->ascending ? GTK_SORT_ASCENDING : GTK_SORT_DESCENDING);
    t->syncing = FALSE;

    if (t->grid_size != p->icon_size)
    {
        build_grid_factory(t);
    }
    if (p->view == FM_VIEW_COLUMNS)
    {
        if (t->columns == NULL)
        {
            t->columns = fm_columns_new(t);
            gtk_stack_add_named(GTK_STACK(t->stack), t->columns, "columns");
            if (t->dir != NULL)
            {
                fm_columns_set_root(t->columns, t->dir);
            }
        }
        else
        {
            fm_columns_apply_prefs(t->columns);
            if (g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(t->stack)), "columns") != 0 &&
                t->dir != NULL)
            {
                fm_columns_set_root(t->columns, t->dir);
            }
        }
        gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "columns");
    }
    else
    {
        gtk_stack_set_visible_child_name(GTK_STACK(t->stack),
                                         p->view == FM_VIEW_ICONS ? "icons" : "list");
    }
    schedule_status(t);
}

/* --------------------------------------------------------------- lifecycle */
static void on_admin_clicked(GtkButton *b, gpointer data)
{
    FmTab *t = data;

    fm_admin_open(t->win, t->dir);
}

FmTab *fm_tab_new(FmWindow *w)
{
    FmTab *t = g_new0(FmTab, 1);

    t->win = w;
    t->hpos = -1;
    t->git = fm_git_new(on_git_changed, t);
    t->history = g_ptr_array_new_with_free_func(g_object_unref);
    t->dl = gtk_directory_list_new(FM_ATTRS, NULL);
    gtk_directory_list_set_monitored(t->dl, TRUE);
    g_signal_connect(t->dl, "notify::loading", G_CALLBACK(on_loading_changed), t);
    g_signal_connect(t->dl, "notify::error", G_CALLBACK(on_error_changed), t);

    t->filter = gtk_custom_filter_new(filter_func, t, NULL);
    t->filtered = gtk_filter_list_model_new(G_LIST_MODEL(g_object_ref(t->dl)), GTK_FILTER(g_object_ref(t->filter)));
    t->sorter = gtk_custom_sorter_new(sort_func, t, NULL);
    t->sorted = gtk_sort_list_model_new(G_LIST_MODEL(g_object_ref(t->filtered)),
                                        GTK_SORTER(g_object_ref(t->sorter)));
    t->sel = gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(t->sorted)));
    g_signal_connect(t->sel, "items-changed", G_CALLBACK(on_items_changed), t);
    g_signal_connect(t->sel, "selection-changed", G_CALLBACK(on_selection_changed), t);

    build_views(t);

    t->empty = gtk_label_new("");
    gtk_widget_add_css_class(t->empty, "empty-folder");
    gtk_widget_set_halign(t->empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(t->empty, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(t->empty, TRUE);
    t->empty_btn = gtk_button_new_with_label("Open as Administrator");
    gtk_widget_add_css_class(t->empty_btn, "sheet-btn");
    gtk_widget_set_halign(t->empty_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(t->empty_btn, FALSE);
    g_signal_connect(t->empty_btn, "clicked", G_CALLBACK(on_admin_clicked), t);
    t->empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_halign(t->empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(t->empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(t->empty_box, FALSE);
    gtk_widget_set_visible(t->empty_box, FALSE);
    gtk_box_append(GTK_BOX(t->empty_box), t->empty);
    gtk_box_append(GTK_BOX(t->empty_box), t->empty_btn);

    t->root = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(t->root), t->stack);
    gtk_overlay_add_overlay(GTK_OVERLAY(t->root), t->empty_box);
    gtk_widget_set_hexpand(t->root, TRUE);
    gtk_widget_set_vexpand(t->root, TRUE);

    GtkGesture *g = gtk_gesture_click_new();

    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
    g_signal_connect(g, "pressed", G_CALLBACK(on_bg_pressed), t);
    gtk_widget_add_controller(t->root, GTK_EVENT_CONTROLLER(g));
    fm_dnd_attach_view(t->root, t);

    fm_tab_apply_prefs(t);
    return t;
}

static void drop_handlers(gpointer obj, FmTab *t)
{
    if (obj != NULL)
    {
        g_signal_handlers_disconnect_matched(obj, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, t);
    }
}

void fm_tab_free(FmTab *t)
{
    /* widgets outlive the tab for a moment: make sure none calls back into it */
    drop_handlers(t->sel, t);
    drop_handlers(t->dl, t);
    drop_handlers(t->colview, t);
    drop_handlers(t->gridview, t);
    if (t->colview != NULL)
    {
        drop_handlers(gtk_column_view_get_sorter(GTK_COLUMN_VIEW(t->colview)), t);
    }
    for (int i = 0; i < 4; i++)
    {
        if (t->cols[i] != NULL)
        {
            drop_handlers(gtk_column_view_column_get_factory(t->cols[i]), t);
        }
    }
    if (t->gridview != NULL)
    {
        drop_handlers(gtk_grid_view_get_factory(GTK_GRID_VIEW(t->gridview)), t);
    }
    if (t->status_idle != 0)
    {
        g_source_remove(t->status_idle);
    }
    if (t->git_timer != 0)
    {
        g_source_remove(t->git_timer);
    }
    if (t->filter != NULL)
    {
        /* models may still refilter once after the tab is gone */
        gtk_custom_filter_set_filter_func(t->filter, NULL, NULL, NULL);
    }
    fm_git_free(t->git);
    g_list_free_full(t->select_after, g_object_unref);
    g_ptr_array_free(t->history, TRUE);
    g_clear_object(&t->dir);
    g_free(t->filter_text);
    g_free(t);
}
