#include "panel.h"

/* ------------------------------------------------------------------ json */
JsonNode *pj_parse(const char *text)
{
    JsonParser *parser = json_parser_new();
    JsonNode *root = NULL;

    if (json_parser_load_from_data(parser, text, -1, NULL))
    {
        JsonNode *r = json_parser_get_root(parser);

        if (r != NULL)
        {
            root = json_node_copy(r);
        }
    }
    g_object_unref(parser);
    return root;
}

gboolean pj_bool(JsonObject *o, const char *key, gboolean fallback)
{
    return json_object_get_boolean_member_with_default(o, key, fallback);
}

int pj_int(JsonObject *o, const char *key, int fallback)
{
    return (int)json_object_get_int_member_with_default(o, key, fallback);
}

const char *pj_str(JsonObject *o, const char *key)
{
    return json_object_get_string_member_with_default(o, key, "");
}

/* --------------------------------------------------------------- gestures */
void click_connect(GtkWidget *widget, GCallback fn, gpointer user)
{
    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "released", fn, user);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(click));
    gtk_widget_set_cursor_from_name(widget, "pointer");
}

/* ------------------------------------------------------------------ tiles */
static void tile_main_clicked(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    gpointer *pair = data;
    TileClick fn = (TileClick)pair[0];

    fn(pair[1], pair[2]);
}

Tile *tile_new(const char *glyph, const char *title, TileClick on_click, TileClick on_chev,
               gpointer user)
{
    Tile *t = g_new0(Tile, 1);
    GtkWidget *main_area = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    t->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(t->root, "tile");

    t->ib = gtk_center_box_new();
    gtk_widget_add_css_class(t->ib, "ib");
    gtk_widget_set_valign(t->ib, GTK_ALIGN_CENTER);
    t->icon = mg_glyph(glyph, "ib-glyph");
    gtk_center_box_set_center_widget(GTK_CENTER_BOX(t->ib), t->icon);

    t->title = gtk_label_new(title);
    gtk_widget_add_css_class(t->title, "tile-title");
    gtk_label_set_xalign(GTK_LABEL(t->title), 0.0f);
    t->sub = gtk_label_new("");
    gtk_widget_add_css_class(t->sub, "tile-sub");
    gtk_label_set_xalign(GTK_LABEL(t->sub), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(t->sub), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(t->sub), 14);

    gtk_box_append(GTK_BOX(texts), t->title);
    gtk_box_append(GTK_BOX(texts), t->sub);
    gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(texts, TRUE);

    gtk_box_append(GTK_BOX(main_area), t->ib);
    gtk_box_append(GTK_BOX(main_area), texts);
    gtk_widget_set_hexpand(main_area, TRUE);
    gtk_widget_add_css_class(main_area, "tile-main");
    gtk_box_append(GTK_BOX(t->root), main_area);

    gpointer *pair = g_new0(gpointer, 3);

    pair[0] = (gpointer)on_click;
    pair[1] = t;
    pair[2] = user;
    click_connect(main_area, G_CALLBACK(tile_main_clicked), pair);

    if (on_chev != NULL)
    {
        gpointer *pair2 = g_new0(gpointer, 3);

        t->chev = mg_glyph(MG_G_CHEV_RIGHT, "tile-chev");
        gtk_widget_add_css_class(t->chev, "tile-chev-hit");
        pair2[0] = (gpointer)on_chev;
        pair2[1] = t;
        pair2[2] = user;
        click_connect(t->chev, G_CALLBACK(tile_main_clicked), pair2);
        gtk_box_append(GTK_BOX(t->root), t->chev);
    }
    return t;
}

void tile_set(Tile *tile, gboolean on, const char *sub, const char *glyph)
{
    tile->on = on;
    if (on)
    {
        gtk_widget_add_css_class(tile->root, "on");
    }
    else
    {
        gtk_widget_remove_css_class(tile->root, "on");
    }
    if (sub != NULL)
    {
        gtk_label_set_text(GTK_LABEL(tile->sub), sub);
    }
    if (glyph != NULL)
    {
        gtk_label_set_text(GTK_LABEL(tile->icon), glyph);
    }
}

/* ---------------------------------------------------------------- sliders */
static gboolean slider_send(gpointer data)
{
    Slider *s = data;

    s->timer = 0;
    if (s->changed != NULL)
    {
        s->changed(s->pending, s->user);
    }
    return G_SOURCE_REMOVE;
}

static void slider_value_changed(GtkRange *range, gpointer data)
{
    Slider *s = data;

    s->pending = gtk_range_get_value(range);
    s->last_user = mg_now_ms();
    if (s->timer == 0)
    {
        s->timer = g_timeout_add(70, slider_send, s);
    }
}

Slider *slider_new(const char *glyph, gboolean thin, SliderChanged changed, gpointer user)
{
    Slider *s = g_new0(Slider, 1);

    s->changed = changed;
    s->user = user;
    s->scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(s->scale), FALSE);
    gtk_widget_set_hexpand(s->scale, TRUE);
    gtk_widget_add_css_class(s->scale, thin ? "slider-thin" : "slider-pill");
    s->handler = g_signal_connect(s->scale, "value-changed", G_CALLBACK(slider_value_changed), s);

    if (glyph != NULL)
    {
        GtkWidget *overlay = gtk_overlay_new();

        s->icon = mg_glyph(glyph, "slider-icon");
        gtk_widget_set_halign(s->icon, GTK_ALIGN_START);
        gtk_widget_set_valign(s->icon, GTK_ALIGN_CENTER);
        gtk_widget_set_can_target(s->icon, FALSE);
        gtk_overlay_set_child(GTK_OVERLAY(overlay), s->scale);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), s->icon);
        s->root = overlay;
    }
    else
    {
        s->root = s->scale;
    }
    return s;
}

void slider_set(Slider *s, double value)
{
    /* Do not fight the user's thumb: ignore polls right after an edit. */
    if (mg_now_ms() - s->last_user < 1500 || s->timer != 0)
    {
        return;
    }
    g_signal_handler_block(s->scale, s->handler);
    gtk_range_set_value(GTK_RANGE(s->scale), value);
    g_signal_handler_unblock(s->scale, s->handler);
}

/* -------------------------------------------------------------- segmented */
static void seg_clicked(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *label = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    Seg *seg = data;
    const char *id = g_object_get_data(G_OBJECT(label), "seg-id");

    if (seg->picked != NULL)
    {
        seg->picked(id, seg->user);
    }
}

Seg *seg_new(const char *const *ids, const char *const *labels, SegPicked picked, gpointer user)
{
    Seg *seg = g_new0(Seg, 1);

    seg->picked = picked;
    seg->user = user;
    seg->labels = g_ptr_array_new();
    seg->ids = g_ptr_array_new();
    seg->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(seg->root), TRUE);
    gtk_widget_add_css_class(seg->root, "seg");

    for (int i = 0; ids[i] != NULL; i++)
    {
        GtkWidget *label = gtk_label_new(labels[i]);

        gtk_widget_add_css_class(label, "seg-item");
        g_object_set_data(G_OBJECT(label), "seg-id", (gpointer)ids[i]);
        click_connect(label, G_CALLBACK(seg_clicked), seg);
        gtk_box_append(GTK_BOX(seg->root), label);
        g_ptr_array_add(seg->labels, label);
        g_ptr_array_add(seg->ids, (gpointer)ids[i]);
    }
    return seg;
}

void seg_set(Seg *seg, const char *id)
{
    for (guint i = 0; i < seg->labels->len; i++)
    {
        GtkWidget *label = g_ptr_array_index(seg->labels, i);

        if (g_strcmp0(g_ptr_array_index(seg->ids, i), id) == 0)
        {
            gtk_widget_add_css_class(label, "on");
        }
        else
        {
            gtk_widget_remove_css_class(label, "on");
        }
    }
}

/* ------------------------------------------------------------ page header */
static void header_back(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    panel_back();
}

GtkWidget *page_header(const char *title, GtkWidget *extra)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *back = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *label = gtk_label_new(title);

    gtk_widget_add_css_class(row, "page-head");
    gtk_widget_add_css_class(back, "back");
    gtk_widget_add_css_class(label, "page-title");
    gtk_box_append(GTK_BOX(back), mg_glyph(MG_G_CHEV_LEFT, "back-glyph"));
    gtk_box_append(GTK_BOX(back), label);
    click_connect(back, G_CALLBACK(header_back), NULL);
    gtk_box_append(GTK_BOX(row), back);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(row), spacer);
    if (extra != NULL)
    {
        gtk_box_append(GTK_BOX(row), extra);
    }
    return row;
}
