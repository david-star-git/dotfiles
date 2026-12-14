/* chooser.c : "Open With > Other". A native sheet that lists the apps for a
 * file type first, then every installed app, with search, and can run any
 * command typed into the search field. */
#include "fm.h"

#include <string.h>

typedef struct
{
    FmWindow *w;
    GtkWidget *backdrop;
    GtkWidget *entry;
    GtkWidget *list;
    GtkWidget *sw;
    GtkWidget *check;
    GtkWidget *open_btn;
    GtkWidget *custom_row; /* "Run command" row, shown when nothing matches */
    GtkWidget *custom_label;
    FmAppChosenCb cb;
    gpointer data;
    gboolean done;
} Chooser;

typedef struct
{
    GAppInfo *app; /* NULL for the custom command row */
    char *key;     /* lowercase name for filtering */
    gboolean recommended;
} RowData;

static void row_data_free(gpointer p)
{
    RowData *r = p;

    g_clear_object(&r->app);
    g_free(r->key);
    g_free(r);
}

static void finish(Chooser *c, GAppInfo *app, gboolean always)
{
    if (c->done)
    {
        return;
    }
    c->done = TRUE;
    FmWindow *w = c->w;
    FmAppChosenCb cb = c->cb;
    gpointer data = c->data;
    GtkWidget *back = c->backdrop;

    if (app != NULL)
    {
        g_object_ref(app);
    }
    gtk_overlay_remove_overlay(GTK_OVERLAY(fm_window_overlay(w)), back); /* c is freed with the backdrop */
    if (fm_window_current_tab(w) != NULL)
    {
        fm_tab_grab_focus(fm_window_current_tab(w));
    }
    cb(app, always, data);
    g_clear_object(&app);
}

static RowData *selected_data(Chooser *c)
{
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(c->list));

    return row != NULL ? g_object_get_data(G_OBJECT(row), "fm-rd") : NULL;
}

static void accept(Chooser *c)
{
    RowData *rd = selected_data(c);
    gboolean always = gtk_check_button_get_active(GTK_CHECK_BUTTON(c->check));

    if (rd == NULL)
    {
        return;
    }
    if (rd->app != NULL)
    {
        finish(c, rd->app, always);
        return;
    }
    const char *cmd = gtk_editable_get_text(GTK_EDITABLE(c->entry));
    GError *err = NULL;
    GAppInfo *app = g_app_info_create_from_commandline(cmd, NULL, G_APP_INFO_CREATE_NONE, &err);

    if (app == NULL)
    {
        fm_toast(c->w, err != NULL ? err->message : "Not a valid command");
        g_clear_error(&err);
        return;
    }
    finish(c, app, FALSE); /* a typed command is never remembered */
    g_object_unref(app);
}

static void on_cancel(GtkButton *b, gpointer data)
{
    finish(data, NULL, FALSE);
}

static void on_open(GtkButton *b, gpointer data)
{
    accept(data);
}

static void on_row_activated(GtkListBox *l, GtkListBoxRow *row, gpointer data)
{
    gtk_list_box_select_row(l, row);
    accept(data);
}

static void on_selected(GtkListBox *l, GtkListBoxRow *row, gpointer data)
{
    Chooser *c = data;

    gtk_widget_set_sensitive(c->open_btn, row != NULL);
}

static gboolean filter_func(GtkListBoxRow *row, gpointer data)
{
    Chooser *c = data;
    RowData *rd = g_object_get_data(G_OBJECT(row), "fm-rd");
    const char *q = gtk_editable_get_text(GTK_EDITABLE(c->entry));

    if (rd == NULL)
    {
        return TRUE;
    }
    if (rd->app == NULL)
    {
        return q[0] != '\0' && g_object_get_data(G_OBJECT(c->list), "fm-nomatch") != NULL;
    }
    if (q[0] == '\0')
    {
        return TRUE;
    }
    char *lq = g_utf8_strdown(q, -1);
    gboolean hit = strstr(rd->key, lq) != NULL;

    g_free(lq);
    return hit;
}

static void header_func(GtkListBoxRow *row, GtkListBoxRow *before, gpointer data)
{
    RowData *rd = g_object_get_data(G_OBJECT(row), "fm-rd");
    RowData *bd = before != NULL ? g_object_get_data(G_OBJECT(before), "fm-rd") : NULL;
    const char *title = NULL;

    if (rd == NULL || rd->app == NULL)
    {
        gtk_list_box_row_set_header(row, NULL);
        return;
    }
    if (before == NULL || bd == NULL)
    {
        title = rd->recommended ? "Recommended" : "All applications";
    }
    else if (bd->recommended && !rd->recommended)
    {
        title = "All applications";
    }
    if (title != NULL)
    {
        GtkWidget *l = gtk_label_new(title);

        gtk_widget_add_css_class(l, "chooser-head");
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_list_box_row_set_header(row, l);
    }
    else
    {
        gtk_list_box_row_set_header(row, NULL);
    }
}

static void select_first_visible(Chooser *c)
{
    for (GtkWidget *r = gtk_widget_get_first_child(c->list); r != NULL; r = gtk_widget_get_next_sibling(r))
    {
        if (gtk_widget_get_child_visible(r) && gtk_widget_get_mapped(r) != FALSE &&
            gtk_list_box_row_get_selectable(GTK_LIST_BOX_ROW(r)))
        {
            gtk_list_box_select_row(GTK_LIST_BOX(c->list), GTK_LIST_BOX_ROW(r));
            return;
        }
    }
    gtk_list_box_unselect_all(GTK_LIST_BOX(c->list));
}

static void on_search_changed(GtkEditable *e, gpointer data)
{
    Chooser *c = data;
    const char *q = gtk_editable_get_text(e);
    char *lq = g_utf8_strdown(q, -1);
    gboolean any = FALSE;

    for (GtkWidget *r = gtk_widget_get_first_child(c->list); r != NULL; r = gtk_widget_get_next_sibling(r))
    {
        RowData *rd = g_object_get_data(G_OBJECT(r), "fm-rd");

        if (rd != NULL && rd->app != NULL && (q[0] == '\0' || strstr(rd->key, lq) != NULL))
        {
            any = TRUE;
            break;
        }
    }
    g_free(lq);
    if (!any && q[0] != '\0')
    {
        g_object_set_data(G_OBJECT(c->list), "fm-nomatch", GINT_TO_POINTER(1));
        char *t = g_strdup_printf("Run \"%s\"", q);

        gtk_label_set_text(GTK_LABEL(c->custom_label), t);
        g_free(t);
    }
    else
    {
        g_object_set_data(G_OBJECT(c->list), "fm-nomatch", NULL);
    }
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(c->list));
    gtk_list_box_invalidate_headers(GTK_LIST_BOX(c->list));
    /* the filter runs lazily: pick the first row once it settled */
    select_first_visible(c);
    if (!any && q[0] != '\0')
    {
        gtk_list_box_select_row(GTK_LIST_BOX(c->list), GTK_LIST_BOX_ROW(c->custom_row));
    }
}

static gboolean on_key(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType m, gpointer data)
{
    Chooser *c = data;

    switch (keyval)
    {
    case GDK_KEY_Escape:
        finish(c, NULL, FALSE);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        accept(c);
        return TRUE;
    case GDK_KEY_Up:
    case GDK_KEY_Down:
    {
        GtkListBoxRow *cur = gtk_list_box_get_selected_row(GTK_LIST_BOX(c->list));
        int idx = cur != NULL ? gtk_list_box_row_get_index(cur) : -1;
        int step = keyval == GDK_KEY_Down ? 1 : -1;

        for (int i = idx + step; i >= 0; i += step)
        {
            GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(c->list), i);

            if (r == NULL)
            {
                break;
            }
            RowData *rd = g_object_get_data(G_OBJECT(r), "fm-rd");

            if (rd != NULL && filter_func(r, c))
            {
                gtk_list_box_select_row(GTK_LIST_BOX(c->list), r);
                graphene_rect_t rect;

                if (gtk_widget_compute_bounds(GTK_WIDGET(r), c->list, &rect))
                {
                    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(c->sw));
                    double val = gtk_adjustment_get_value(adj);
                    double page = gtk_adjustment_get_page_size(adj);

                    if (rect.origin.y < val)
                    {
                        gtk_adjustment_set_value(adj, rect.origin.y);
                    }
                    else if (rect.origin.y + rect.size.height > val + page)
                    {
                        gtk_adjustment_set_value(adj, rect.origin.y + rect.size.height - page);
                    }
                }
                break;
            }
        }
        return TRUE;
    }
    default:
        return FALSE;
    }
}

static gint sort_apps(gconstpointer a, gconstpointer b)
{
    return g_utf8_collate(g_app_info_get_display_name((GAppInfo *)a), g_app_info_get_display_name((GAppInfo *)b));
}

static GtkWidget *make_row(GAppInfo *app, gboolean rec, gboolean is_default)
{
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *img = gtk_image_new();
    GtkWidget *name = gtk_label_new(g_app_info_get_display_name(app));
    RowData *rd = g_new0(RowData, 1);
    GIcon *icon = g_app_info_get_icon(app);

    if (icon != NULL)
    {
        gtk_image_set_from_gicon(GTK_IMAGE(img), icon);
    }
    else
    {
        gtk_image_set_from_icon_name(GTK_IMAGE(img), "application-x-executable");
    }
    gtk_image_set_pixel_size(GTK_IMAGE(img), 28);
    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_box_append(GTK_BOX(box), img);
    gtk_box_append(GTK_BOX(box), name);
    if (is_default)
    {
        GtkWidget *d = gtk_label_new("Default");

        gtk_widget_add_css_class(d, "chooser-default");
        gtk_box_append(GTK_BOX(box), d);
    }
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    rd->app = g_object_ref(app);
    rd->recommended = rec;
    rd->key = g_utf8_strdown(g_app_info_get_display_name(app), -1);
    g_object_set_data_full(G_OBJECT(row), "fm-rd", rd, row_data_free);
    return row;
}

void fm_app_chooser(FmWindow *w, const char *content_type, const char *what, FmAppChosenCb cb, gpointer data)
{
    Chooser *c = g_new0(Chooser, 1);
    GtkWidget *back = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);

    c->w = w;
    c->cb = cb;
    c->data = data;
    c->backdrop = back;
    g_object_set_data_full(G_OBJECT(back), "fm-chooser", c, g_free);
    gtk_widget_add_css_class(back, "sheet-backdrop");
    gtk_widget_add_css_class(card, "sheet");
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(card, 48);
    gtk_widget_set_size_request(card, 440, -1);

    char *title = g_strdup_printf("Open \"%s\" with", what);
    GtkWidget *t = gtk_label_new(title);

    g_free(title);
    gtk_widget_add_css_class(t, "sheet-title");
    gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_append(GTK_BOX(card), t);

    c->entry = gtk_search_entry_new();
    gtk_widget_add_css_class(c->entry, "sheet-entry");
    gtk_editable_set_text(GTK_EDITABLE(c->entry), "");
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(c->entry), "Search apps, or type a command");
    gtk_box_append(GTK_BOX(card), c->entry);

    c->list = gtk_list_box_new();
    gtk_widget_add_css_class(c->list, "chooser-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(c->list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(c->list), FALSE);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(c->list), filter_func, c, NULL);
    gtk_list_box_set_header_func(GTK_LIST_BOX(c->list), header_func, c, NULL);

    GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
    GAppInfo *def = content_type != NULL ? g_app_info_get_default_for_type(content_type, FALSE) : NULL;
    GList *rec = content_type != NULL ? g_app_info_get_all_for_type(content_type) : NULL;
    GList *all = g_app_info_get_all();
    GList *sorted = NULL;

    if (def != NULL)
    {
        gtk_list_box_append(GTK_LIST_BOX(c->list), make_row(def, TRUE, TRUE));
        g_hash_table_add(seen, (gpointer)g_app_info_get_id(def));
    }
    for (GList *l = rec; l != NULL; l = l->next)
    {
        const char *id = g_app_info_get_id(l->data);

        if (id != NULL && !g_hash_table_contains(seen, id) && g_app_info_should_show(l->data))
        {
            gtk_list_box_append(GTK_LIST_BOX(c->list), make_row(l->data, TRUE, FALSE));
            g_hash_table_add(seen, (gpointer)id);
        }
    }
    for (GList *l = all; l != NULL; l = l->next)
    {
        const char *id = g_app_info_get_id(l->data);

        if (id != NULL && !g_hash_table_contains(seen, id) && g_app_info_should_show(l->data))
        {
            sorted = g_list_prepend(sorted, l->data);
        }
    }
    sorted = g_list_sort(sorted, sort_apps);
    for (GList *l = sorted; l != NULL; l = l->next)
    {
        gtk_list_box_append(GTK_LIST_BOX(c->list), make_row(l->data, FALSE, FALSE));
    }
    /* the custom command row is last, hidden until the search matches nothing */
    c->custom_row = gtk_list_box_row_new();
    c->custom_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(c->custom_label), 0.0f);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(c->custom_row), c->custom_label);
    g_object_set_data_full(G_OBJECT(c->custom_row), "fm-rd", g_new0(RowData, 1), row_data_free);
    gtk_list_box_append(GTK_LIST_BOX(c->list), c->custom_row);
    g_list_free(sorted);
    g_list_free_full(all, g_object_unref);
    g_list_free_full(rec, g_object_unref);
    g_clear_object(&def);
    g_hash_table_unref(seen);

    GtkWidget *sw = gtk_scrolled_window_new();

    c->sw = sw;

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), c->list);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 320);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 320);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), FALSE);
    gtk_widget_set_vexpand(sw, FALSE);
    gtk_widget_add_css_class(sw, "chooser-scroll");
    gtk_box_append(GTK_BOX(card), sw);

    c->check = gtk_check_button_new_with_label("Always open this kind of file with the app");
    gtk_widget_add_css_class(c->check, "sheet-check");
    gtk_box_append(GTK_BOX(card), c->check);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");

    c->open_btn = gtk_button_new_with_label("Open");
    gtk_widget_set_halign(row, GTK_ALIGN_END);
    gtk_widget_add_css_class(cancel, "sheet-btn");
    gtk_widget_add_css_class(c->open_btn, "sheet-btn");
    gtk_widget_add_css_class(c->open_btn, "default");
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), c);
    g_signal_connect(c->open_btn, "clicked", G_CALLBACK(on_open), c);
    gtk_box_append(GTK_BOX(row), cancel);
    gtk_box_append(GTK_BOX(row), c->open_btn);
    gtk_box_append(GTK_BOX(card), row);
    gtk_box_append(GTK_BOX(back), card);

    g_signal_connect(c->list, "row-activated", G_CALLBACK(on_row_activated), c);
    g_signal_connect(c->list, "row-selected", G_CALLBACK(on_selected), c);
    g_signal_connect(c->entry, "search-changed", G_CALLBACK(on_search_changed), c);

    GtkEventController *kc = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_key), c);
    gtk_widget_add_controller(back, kc);
    gtk_overlay_add_overlay(GTK_OVERLAY(fm_window_overlay(w)), back);
    gtk_widget_grab_focus(c->entry);
    gtk_widget_set_sensitive(c->open_btn, FALSE);
    GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(c->list), 0);

    if (first != NULL && g_object_get_data(G_OBJECT(first), "fm-rd") != NULL &&
        ((RowData *)g_object_get_data(G_OBJECT(first), "fm-rd"))->app != NULL)
    {
        gtk_list_box_select_row(GTK_LIST_BOX(c->list), first);
    }
}
