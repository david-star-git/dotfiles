/* macglass-control-panel : the Control Center.
 *
 * One resident process, like Spotlight: the first run starts it, later runs
 * toggle it, so it opens instantly.
 *
 *   macglass-control-panel            toggle
 *   macglass-control-panel preload    start hidden (used at login)
 *   macglass-control-panel wifi       open straight on the Wi-Fi page
 *   macglass-control-panel quit
 *
 * Every tile reacts at once (optimistic update); the real work runs in the
 * background through ~/.config/eww/scripts/act.sh and status.sh, and the tile
 * is corrected when the answer comes back.
 */

#include <stdlib.h>
#include <string.h>

#include "panel.h"

#define APP_ID "dev.macglass.ControlPanel"
#define OVERRIDE_MS 5000
#define MAX_BATS 4

typedef struct
{
    const char *key;
    int value; /* -1 none, 0 off, 1 on */
    gint64 until;
} Override;

static Override overrides[] = {
    { "wifi", -1, 0 },   { "bluetooth", -1, 0 }, { "wwan", -1, 0 }, { "airplane", -1, 0 },
    { "dnd", -1, 0 },    { "night", -1, 0 },     { "limit", -1, 0 },
};

typedef struct
{
    GtkWidget *row;
    GtkWidget *name;
    GtkWidget *bar;
    GtkWidget *pct;
} BatRow;

static struct
{
    GtkApplication *app;
    GtkWindow *win;
    GtkWidget *card;
    GtkWidget *stack;
    GtkWidget *main_scroller;

    GQueue *history;
    char *page;
    gboolean visible;
    guint poll;

    Tile *t_wifi, *t_bt, *t_wwan, *t_air, *t_dnd, *t_night;
    Slider *s_bright, *s_volume;
    Seg *seg_profile;
    GtkWidget *mixer_rev, *mixer_list, *mixer_chev;
    char *mixer_last;

    GtkWidget *media_card, *media_title, *media_artist, *media_play, *media_art;

    GtkWidget *power_head;
    BatRow bats[MAX_BATS];
    GtkWidget *limit_row, *limit_title, *limit_sub, *limit_switch;
    gboolean limit_syncing;

    /* last known state */
    gboolean wifi_on, wifi_connected, bt_on, air, dnd, night;
    char *wifi_ssid, *bt_device, *usage;
    gboolean wwan_present, wwan_locked, wwan_data, wwan_profile;
    char *wwan_tech;
    gboolean limit_supported, limit_on;
    int limit_value;

    char *profile;
    char *profile_override;
    gint64 profile_until;
} P;

/* -------------------------------------------------------------- overrides */
static Override *override_find(const char *key)
{
    for (guint i = 0; i < G_N_ELEMENTS(overrides); i++)
    {
        if (strcmp(overrides[i].key, key) == 0)
        {
            return &overrides[i];
        }
    }
    return NULL;
}

static gboolean eff(const char *key, gboolean actual)
{
    Override *o = override_find(key);

    if (o != NULL && o->value >= 0 && mg_now_ms() < o->until)
    {
        return o->value == 1;
    }
    return actual;
}

static gboolean overridden(const char *key)
{
    Override *o = override_find(key);

    return o != NULL && o->value >= 0 && mg_now_ms() < o->until;
}

static void override_clear(const char *key)
{
    Override *o = override_find(key);

    if (o != NULL)
    {
        o->value = -1;
    }
}

/* ----------------------------------------------------------------- render */
static void render_tiles(void)
{
    gboolean wifi = eff("wifi", P.wifi_on);
    gboolean bt = eff("bluetooth", P.bt_on);
    gboolean data = eff("wwan", P.wwan_data) && P.wwan_present;
    char *sub;

    sub = !wifi ? g_strdup("Off")
                : (overridden("wifi") ? g_strdup("On")
                                      : g_strdup(P.wifi_connected ? P.wifi_ssid : "Not connected"));
    tile_set(P.t_wifi, wifi, sub, wifi ? MG_G_WIFI : MG_G_WIFI_OFF);
    g_free(sub);

    sub = !bt ? g_strdup("Off")
              : g_strdup(!overridden("bluetooth") && P.bt_device[0] != '\0' ? P.bt_device : "On");
    tile_set(P.t_bt, bt, sub, NULL);
    g_free(sub);

    if (!P.wwan_present)
    {
        sub = g_strdup("No modem");
    }
    else if (P.wwan_locked)
    {
        sub = g_strdup("Enter SIM PIN");
    }
    else if (!P.wwan_profile && !data)
    {
        sub = g_strdup("Set APN");
    }
    else if (data && P.usage[0] != '\0')
    {
        sub = g_strdup(P.usage);
    }
    else
    {
        sub = g_strdup(data ? (P.wwan_tech[0] != '\0' ? P.wwan_tech : "On") : "Off");
    }
    tile_set(P.t_wwan, data, sub, NULL);
    g_free(sub);

    gboolean air = eff("airplane", P.air);

    tile_set(P.t_air, air, air ? "On" : "Off", NULL);
    gboolean dnd = eff("dnd", P.dnd);

    tile_set(P.t_dnd, dnd, dnd ? "On" : "Off", NULL);
    gboolean night = eff("night", P.night);

    tile_set(P.t_night, night, night ? "On" : "Off", NULL);
}

static void render_limit(void)
{
    gboolean on = eff("limit", P.limit_on);
    char *title = g_strdup_printf("Charge limit %d%%", P.limit_value);

    gtk_widget_set_visible(P.limit_row, P.limit_supported);
    gtk_label_set_text(GTK_LABEL(P.limit_title), title);
    g_free(title);
    gtk_label_set_text(GTK_LABEL(P.limit_sub), on ? "Protects battery health" : "Charging to full");
    P.limit_syncing = TRUE;
    gtk_switch_set_active(GTK_SWITCH(P.limit_switch), on);
    P.limit_syncing = FALSE;
}

/* ------------------------------------------------------------ status apply */
static void set_str(char **dst, const char *value)
{
    g_free(*dst);
    *dst = g_strdup(value != NULL ? value : "");
}

static void apply_wifi(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_OBJECT(n))
    {
        goto done;
    }
    JsonObject *o = json_node_get_object(n);

    P.wifi_on = pj_bool(o, "enabled", FALSE);
    P.wifi_connected = pj_bool(o, "connected", FALSE);
    set_str(&P.wifi_ssid, pj_str(o, "ssid"));
    page_wifi_state(P.wifi_on);
    render_tiles();
done:
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void apply_bluetooth(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_OBJECT(n))
    {
        goto done;
    }
    JsonObject *o = json_node_get_object(n);

    P.bt_on = pj_bool(o, "on", FALSE);
    set_str(&P.bt_device, pj_str(o, "device"));
    page_bluetooth_state(P.bt_on);
    render_tiles();
done:
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void apply_wwan(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_OBJECT(n))
    {
        goto done;
    }
    JsonObject *o = json_node_get_object(n);

    P.wwan_present = pj_bool(o, "present", FALSE);
    P.wwan_locked = pj_bool(o, "locked", FALSE);
    P.wwan_data = pj_bool(o, "data", FALSE);
    P.wwan_profile = pj_bool(o, "profile", FALSE);
    set_str(&P.wwan_tech, pj_str(o, "tech"));
    page_mobile_apply(o);
    render_tiles();
done:
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void apply_usage(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n != NULL && JSON_NODE_HOLDS_OBJECT(n))
    {
        set_str(&P.usage, pj_str(json_node_get_object(n), "text"));
        page_mobile_usage(P.usage);
        render_tiles();
    }
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static gboolean is_true(const char *out)
{
    return strncmp(out, "true", 4) == 0;
}

static void apply_airplane(const char *out)
{
    P.air = is_true(out);
    render_tiles();
}

static void apply_dnd(const char *out)
{
    P.dnd = is_true(out);
    render_tiles();
}

static void apply_night(const char *out)
{
    P.night = is_true(out);
    render_tiles();
}

static void apply_power(const char *out)
{
    char *p = g_strstrip(g_strdup(out));

    set_str(&P.profile, p);
    g_free(p);
    if (P.profile_override == NULL || mg_now_ms() >= P.profile_until)
    {
        seg_set(P.seg_profile, P.profile);
    }
}

static void apply_limit(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n != NULL && JSON_NODE_HOLDS_OBJECT(n))
    {
        JsonObject *o = json_node_get_object(n);

        P.limit_supported = pj_bool(o, "supported", FALSE);
        P.limit_on = pj_bool(o, "on", FALSE);
        P.limit_value = pj_int(o, "limit", 100);
        render_limit();
    }
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void apply_battery(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_OBJECT(n))
    {
        goto done;
    }
    JsonObject *o = json_node_get_object(n);
    const char *eta = pj_str(o, "eta");
    char *head = g_strdup_printf("%d%%%s%s", pj_int(o, "pct", 0), eta[0] != '\0' ? "  " : "", eta);

    gtk_label_set_text(GTK_LABEL(P.power_head), head);
    g_free(head);

    JsonArray *arr = json_object_get_array_member(o, "bats");
    guint count = arr != NULL ? json_array_get_length(arr) : 0;

    for (guint i = 0; i < MAX_BATS; i++)
    {
        gtk_widget_set_visible(P.bats[i].row, i < count);
        if (i >= count)
        {
            continue;
        }
        JsonObject *b = json_array_get_object_element(arr, i);
        int pct = pj_int(b, "pct", 0);
        const char *status = pj_str(b, "status");
        const char *name = count == 1 ? "Battery" : (i == 0 ? "Internal" : (i == 1 ? "External" : pj_str(b, "name")));
        char *label = g_strdup_printf("%d%%", pct);

        gtk_label_set_text(GTK_LABEL(P.bats[i].name), name);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(P.bats[i].bar), pct / 100.0);
        gtk_label_set_text(GTK_LABEL(P.bats[i].pct), label);
        g_free(label);
        if (pct <= 15 && strcmp(status, "Discharging") == 0)
        {
            gtk_widget_add_css_class(P.bats[i].bar, "low");
        }
        else
        {
            gtk_widget_remove_css_class(P.bats[i].bar, "low");
        }
    }
done:
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static const char *volume_glyph(int vol, gboolean muted)
{
    if (muted || vol == 0)
    {
        return MG_G_VOL_OFF;
    }
    if (vol < 34)
    {
        return MG_G_VOL_LOW;
    }
    if (vol < 67)
    {
        return MG_G_VOL_MED;
    }
    return MG_G_VOL_HIGH;
}

static void apply_volume(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n != NULL && JSON_NODE_HOLDS_OBJECT(n))
    {
        JsonObject *o = json_node_get_object(n);
        int vol = pj_int(o, "vol", 0);
        gboolean muted = pj_bool(o, "muted", FALSE);

        slider_set(P.s_volume, vol);
        gtk_label_set_text(GTK_LABEL(P.s_volume->icon), volume_glyph(vol, muted));
    }
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void apply_brightness(const char *out)
{
    slider_set(P.s_bright, atoi(out));
}

static void apply_media(const char *out)
{
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_OBJECT(n))
    {
        goto done;
    }
    JsonObject *o = json_node_get_object(n);
    gboolean active = pj_bool(o, "active", FALSE);

    gtk_widget_set_visible(P.media_card, active);
    if (!active)
    {
        goto done;
    }
    const char *art = pj_str(o, "art");

    gtk_label_set_text(GTK_LABEL(P.media_title), pj_str(o, "title"));
    gtk_label_set_text(GTK_LABEL(P.media_artist), pj_str(o, "artist"));
    gtk_label_set_text(GTK_LABEL(P.media_play),
                       strcmp(pj_str(o, "status"), "Playing") == 0 ? MG_G_PAUSE : MG_G_PLAY);
    if (art[0] != '\0' && g_file_test(art, G_FILE_TEST_EXISTS))
    {
        gtk_picture_set_filename(GTK_PICTURE(P.media_art), art);
    }
    else
    {
        gtk_picture_set_filename(GTK_PICTURE(P.media_art), NULL);
    }
done:
    if (n != NULL)
    {
        json_node_unref(n);
    }
}

static void on_mixer_slider(double value, gpointer user);

static void apply_mixer(const char *out)
{
    if (!gtk_revealer_get_child_revealed(GTK_REVEALER(P.mixer_rev)) &&
        !gtk_revealer_get_reveal_child(GTK_REVEALER(P.mixer_rev)))
    {
        return;
    }
    if (g_strcmp0(out, P.mixer_last) == 0)
    {
        return;
    }
    JsonNode *n = pj_parse(out);

    if (n == NULL || !JSON_NODE_HOLDS_ARRAY(n))
    {
        if (n != NULL)
        {
            json_node_unref(n);
        }
        return;
    }
    set_str(&P.mixer_last, out);

    GtkWidget *child;

    while ((child = gtk_widget_get_first_child(P.mixer_list)) != NULL)
    {
        gtk_box_remove(GTK_BOX(P.mixer_list), child);
    }
    JsonArray *arr = json_node_get_array(n);

    if (json_array_get_length(arr) == 0)
    {
        GtkWidget *none = gtk_label_new("No apps playing audio");

        gtk_widget_add_css_class(none, "dim");
        gtk_label_set_xalign(GTK_LABEL(none), 0.0f);
        gtk_box_append(GTK_BOX(P.mixer_list), none);
    }
    for (guint i = 0; i < json_array_get_length(arr); i++)
    {
        JsonObject *o = json_array_get_object_element(arr, i);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        GtkWidget *name = gtk_label_new(pj_str(o, "name"));
        Slider *s = slider_new(NULL, TRUE, on_mixer_slider, NULL);

        s->user = s;
        g_object_set_data_full(G_OBJECT(s->scale), "app-id",
                               g_strdup_printf("%d", pj_int(o, "id", 0)), g_free);
        gtk_widget_add_css_class(name, "mixer-name");
        gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
        gtk_range_set_value(GTK_RANGE(s->scale), pj_int(o, "vol", 0));
        gtk_box_append(GTK_BOX(box), name);
        gtk_box_append(GTK_BOX(box), s->root);
        gtk_box_append(GTK_BOX(P.mixer_list), box);
    }
    json_node_unref(n);
}

/* ---------------------------------------------------------------- polling */
typedef struct
{
    const char *key;
    const char *cmd;
    void (*apply)(const char *out);
    gboolean in_poll;
} Source;

static const Source sources[] = {
    { "wifi", "wifi", apply_wifi, TRUE },
    { "bluetooth", "bluetooth", apply_bluetooth, TRUE },
    { "wwan", "wwan", apply_wwan, TRUE },
    { "usage", "usage", apply_usage, FALSE },
    { "airplane", "airplane", apply_airplane, TRUE },
    { "dnd", "dnd", apply_dnd, TRUE },
    { "night", "night", apply_night, TRUE },
    { "power", "power", apply_power, TRUE },
    { "limit", "limit", apply_limit, TRUE },
    { "battery", "battery", apply_battery, TRUE },
    { "volume", "volume", apply_volume, TRUE },
    { "brightness", "brightness", apply_brightness, TRUE },
    { "media", "media", apply_media, TRUE },
    { "mixer", "mixer", apply_mixer, TRUE },
};

static void source_done(gboolean ok, const char *out, gpointer user)
{
    const Source *src = user;

    if (ok && out[0] != '\0')
    {
        src->apply(out);
    }
}

void panel_refresh(const char *key)
{
    for (guint i = 0; i < G_N_ELEMENTS(sources); i++)
    {
        if (strcmp(sources[i].key, key) == 0)
        {
            mg_script(source_done, (gpointer)&sources[i], "status.sh", sources[i].cmd, NULL);
            return;
        }
    }
}

static void refresh_all(void)
{
    for (guint i = 0; i < G_N_ELEMENTS(sources); i++)
    {
        if (sources[i].in_poll)
        {
            panel_refresh(sources[i].key);
        }
    }
}

static gboolean poll_tick(gpointer data)
{
    if (!P.visible)
    {
        P.poll = 0;
        return G_SOURCE_REMOVE;
    }
    refresh_all();
    return G_SOURCE_CONTINUE;
}

/* ---------------------------------------------------------------- actions */
void panel_set_override(const char *key, int value)
{
    Override *o = override_find(key);

    if (o != NULL)
    {
        o->value = value;
        o->until = mg_now_ms() + OVERRIDE_MS;
        render_tiles();
        render_limit();
    }
}

typedef struct
{
    const char *key;
} ToggleCtx;

static void toggle_done(gboolean ok, const char *out, gpointer user)
{
    ToggleCtx *ctx = user;

    override_clear(ctx->key);
    panel_refresh(ctx->key);
    render_tiles();
    g_free(ctx);
}

static void toggle_key(const char *key, gboolean actual)
{
    gboolean want = !eff(key, actual);
    ToggleCtx *ctx = g_new0(ToggleCtx, 1);

    ctx->key = key;
    panel_set_override(key, want ? 1 : 0);
    mg_script(toggle_done, ctx, "act.sh", key, want ? "on" : "off", NULL);
}

static void on_tile(Tile *tile, gpointer user)
{
    const char *key = user;

    if (strcmp(key, "wifi") == 0)
    {
        toggle_key(key, P.wifi_on);
    }
    else if (strcmp(key, "bluetooth") == 0)
    {
        toggle_key(key, P.bt_on);
    }
    else if (strcmp(key, "wwan") == 0)
    {
        if (!P.wwan_present || P.wwan_locked || !P.wwan_profile)
        {
            panel_goto("mobile");
            return;
        }
        toggle_key(key, P.wwan_data);
    }
    else if (strcmp(key, "airplane") == 0)
    {
        toggle_key(key, P.air);
    }
    else if (strcmp(key, "dnd") == 0)
    {
        toggle_key(key, P.dnd);
    }
    else if (strcmp(key, "night") == 0)
    {
        toggle_key(key, P.night);
    }
}

static void on_tile_chev(Tile *tile, gpointer user)
{
    const char *key = user;

    if (strcmp(key, "wifi") == 0)
    {
        panel_goto("wifi");
    }
    else if (strcmp(key, "bluetooth") == 0)
    {
        panel_goto("bluetooth");
    }
    else if (strcmp(key, "wwan") == 0)
    {
        panel_goto("mobile");
    }
}

static void on_brightness(double value, gpointer user)
{
    char *v = g_strdup_printf("%d", (int)value);

    mg_script(NULL, NULL, "act.sh", "brightness", v, NULL);
    g_free(v);
}

static void on_volume(double value, gpointer user)
{
    char *v = g_strdup_printf("%d", (int)value);

    mg_script(NULL, NULL, "act.sh", "volume", v, NULL);
    gtk_label_set_text(GTK_LABEL(P.s_volume->icon), volume_glyph((int)value, FALSE));
    g_free(v);
}

static void on_mixer_slider(double value, gpointer user)
{
    Slider *s = user;
    const char *id = g_object_get_data(G_OBJECT(s->scale), "app-id");
    char *v = g_strdup_printf("%d", (int)value);

    mg_script(NULL, NULL, "act.sh", "mixer", id, v, NULL);
    g_free(v);
}

static void profile_done(gboolean ok, const char *out, gpointer user)
{
    g_clear_pointer(&P.profile_override, g_free);
    panel_refresh("power");
}

static void on_profile(const char *id, gpointer user)
{
    set_str(&P.profile_override, id);
    P.profile_until = mg_now_ms() + OVERRIDE_MS;
    seg_set(P.seg_profile, id);
    mg_script(profile_done, NULL, "act.sh", "profile", id, NULL);
}

static void limit_done(gboolean ok, const char *out, gpointer user)
{
    override_clear("limit");
    panel_refresh("limit");
}

static void on_limit_switch(GObject *sw, GParamSpec *pspec, gpointer user)
{
    if (P.limit_syncing)
    {
        return;
    }
    gboolean want = gtk_switch_get_active(GTK_SWITCH(sw));

    panel_set_override("limit", want ? 1 : 0);
    mg_script(limit_done, NULL, "act.sh", "limit", NULL);
}

static void media_refresh_done(gboolean ok, const char *out, gpointer user)
{
    panel_refresh("media");
}

static void on_media(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    mg_script(media_refresh_done, NULL, "act.sh", "media", (const char *)data, NULL);
}

static void on_sound_chev(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    gboolean open = !gtk_revealer_get_reveal_child(GTK_REVEALER(P.mixer_rev));

    gtk_revealer_set_reveal_child(GTK_REVEALER(P.mixer_rev), open);
    if (open)
    {
        gtk_widget_add_css_class(P.mixer_chev, "open");
        g_clear_pointer(&P.mixer_last, g_free);
        panel_refresh("mixer");
    }
    else
    {
        gtk_widget_remove_css_class(P.mixer_chev, "open");
    }
}

/* ------------------------------------------------------------- navigation */
static void page_enter(const char *page)
{
    if (strcmp(page, "wifi") == 0)
    {
        page_wifi_enter();
    }
    else if (strcmp(page, "bluetooth") == 0)
    {
        page_bluetooth_enter();
    }
    else if (strcmp(page, "mobile") == 0)
    {
        page_mobile_enter();
    }
}

static void page_leave(const char *page)
{
    if (page == NULL)
    {
        return;
    }
    if (strcmp(page, "wifi") == 0)
    {
        page_wifi_leave();
    }
    else if (strcmp(page, "bluetooth") == 0)
    {
        page_bluetooth_leave();
    }
    else if (strcmp(page, "mobile") == 0)
    {
        page_mobile_leave();
    }
}

static void show_page(const char *page, GtkStackTransitionType transition)
{
    page_leave(P.page);
    gtk_stack_set_transition_type(GTK_STACK(P.stack), transition);
    gtk_stack_set_visible_child_name(GTK_STACK(P.stack), page);
    set_str(&P.page, page);
    page_enter(page);
}

void panel_goto(const char *page)
{
    g_queue_push_head(P.history, g_strdup(P.page));
    show_page(page, GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT);
}

void panel_back(void)
{
    if (g_queue_is_empty(P.history))
    {
        return;
    }
    char *prev = g_queue_pop_head(P.history);

    show_page(prev, GTK_STACK_TRANSITION_TYPE_SLIDE_RIGHT);
    g_free(prev);
}

static void reset_to_main(void)
{
    g_queue_clear_full(P.history, g_free);
    if (g_strcmp0(P.page, "main") != 0)
    {
        show_page("main", GTK_STACK_TRANSITION_TYPE_NONE);
    }
}

/* ----------------------------------------------------------------- window */
static void hide_panel(void)
{
    P.visible = FALSE;
    page_leave(P.page);
    gtk_widget_set_visible(GTK_WIDGET(P.win), FALSE);
    reset_to_main();
}

static void show_panel(const char *page)
{
    P.visible = TRUE;
    reset_to_main();
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(P.main_scroller),
                                               mg_monitor_height() - 44 - 12 - 32);
    gtk_window_present(P.win);
    refresh_all();
    panel_refresh("usage");
    if (P.poll == 0)
    {
        P.poll = g_timeout_add_seconds(4, poll_tick, NULL);
    }
    if (page != NULL)
    {
        panel_goto(page);
    }
}

static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode,
                       GdkModifierType state, gpointer data)
{
    if (keyval == GDK_KEY_Escape)
    {
        if (!g_queue_is_empty(P.history))
        {
            panel_back();
        }
        else
        {
            hide_panel();
        }
        return TRUE;
    }
    return FALSE;
}

static void on_root_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    if (mg_point_outside(P.card, GTK_WIDGET(P.win), x, y))
    {
        hide_panel();
    }
}

/* ------------------------------------------------------------------ build */
static GtkWidget *card_new(const char *title, GtkWidget *right)
{
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    gtk_widget_add_css_class(card, "card");
    if (title != NULL)
    {
        GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        GtkWidget *label = gtk_label_new(title);

        gtk_widget_add_css_class(label, "lbl");
        gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
        gtk_widget_set_hexpand(label, TRUE);
        gtk_box_append(GTK_BOX(head), label);
        if (right != NULL)
        {
            gtk_box_append(GTK_BOX(head), right);
        }
        gtk_box_append(GTK_BOX(card), head);
    }
    return card;
}

static GtkWidget *build_main(void)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);

    gtk_widget_add_css_class(col, "page");

    /* tiles */
    GtkWidget *grid = gtk_grid_new();

    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    P.t_wifi = tile_new(MG_G_WIFI, "Wi-Fi", on_tile, on_tile_chev, "wifi");
    P.t_bt = tile_new(MG_G_BLUETOOTH, "Bluetooth", on_tile, on_tile_chev, "bluetooth");
    P.t_wwan = tile_new(MG_G_CELL, "Mobile Data", on_tile, on_tile_chev, "wwan");
    P.t_air = tile_new(MG_G_AIRPLANE, "Airplane", on_tile, NULL, "airplane");
    gtk_grid_attach(GTK_GRID(grid), P.t_wifi->root, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), P.t_bt->root, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), P.t_wwan->root, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), P.t_air->root, 1, 1, 1, 1);
    gtk_box_append(GTK_BOX(col), grid);

    /* display */
    GtkWidget *display = card_new("Display", NULL);

    P.s_bright = slider_new(MG_G_BRIGHT, FALSE, on_brightness, NULL);
    gtk_box_append(GTK_BOX(display), P.s_bright->root);
    gtk_box_append(GTK_BOX(col), display);

    /* sound */
    GtkWidget *chev = mg_glyph(MG_G_CHEV_DOWN, "chev");

    P.mixer_chev = chev;
    click_connect(chev, G_CALLBACK(on_sound_chev), NULL);

    GtkWidget *sound = card_new("Sound", chev);

    P.s_volume = slider_new(MG_G_VOL_HIGH, FALSE, on_volume, NULL);
    gtk_box_append(GTK_BOX(sound), P.s_volume->root);
    P.mixer_rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(P.mixer_rev),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    P.mixer_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(P.mixer_list, "mixer");
    gtk_revealer_set_child(GTK_REVEALER(P.mixer_rev), P.mixer_list);
    gtk_box_append(GTK_BOX(sound), P.mixer_rev);
    gtk_box_append(GTK_BOX(col), sound);

    /* now playing */
    P.media_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(P.media_card, "card");
    gtk_widget_add_css_class(P.media_card, "np");
    P.media_art = gtk_picture_new();
    gtk_widget_add_css_class(P.media_art, "art");
    gtk_picture_set_content_fit(GTK_PICTURE(P.media_art), GTK_CONTENT_FIT_COVER);
    gtk_widget_set_size_request(P.media_art, 56, 56);
    gtk_widget_set_valign(P.media_art, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(P.media_card), P.media_art);

    GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);

    P.media_title = gtk_label_new("");
    gtk_widget_add_css_class(P.media_title, "np-title");
    gtk_label_set_xalign(GTK_LABEL(P.media_title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(P.media_title), PANGO_ELLIPSIZE_END);
    P.media_artist = gtk_label_new("");
    gtk_widget_add_css_class(P.media_artist, "np-artist");
    gtk_label_set_xalign(GTK_LABEL(P.media_artist), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(P.media_artist), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(texts, TRUE);
    gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(texts), P.media_title);
    gtk_box_append(GTK_BOX(texts), P.media_artist);
    gtk_box_append(GTK_BOX(P.media_card), texts);

    GtkWidget *prev = mg_glyph(MG_G_PREV, "np-btn");

    P.media_play = mg_glyph(MG_G_PAUSE, "np-btn");
    gtk_widget_add_css_class(P.media_play, "big");
    GtkWidget *next = mg_glyph(MG_G_NEXT, "np-btn");

    click_connect(prev, G_CALLBACK(on_media), "previous");
    click_connect(P.media_play, G_CALLBACK(on_media), "play-pause");
    click_connect(next, G_CALLBACK(on_media), "next");
    gtk_box_append(GTK_BOX(P.media_card), prev);
    gtk_box_append(GTK_BOX(P.media_card), P.media_play);
    gtk_box_append(GTK_BOX(P.media_card), next);
    gtk_widget_set_visible(P.media_card, FALSE);
    gtk_box_append(GTK_BOX(col), P.media_card);

    /* power */
    P.power_head = gtk_label_new("");
    gtk_widget_add_css_class(P.power_head, "dim");

    GtkWidget *power = card_new("Power", P.power_head);
    static const char *const ids[] = { "power-saver", "balanced", "performance", NULL };
    static const char *const labels[] = { "Saver", "Balanced", "Performance", NULL };

    P.seg_profile = seg_new(ids, labels, on_profile, NULL);
    gtk_box_append(GTK_BOX(power), P.seg_profile->root);

    for (int i = 0; i < MAX_BATS; i++)
    {
        BatRow *b = &P.bats[i];

        b->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(b->row, "bat-row");
        b->name = gtk_label_new("");
        gtk_widget_add_css_class(b->name, "bat-name");
        gtk_label_set_xalign(GTK_LABEL(b->name), 0.0f);
        gtk_widget_set_size_request(b->name, 62, -1);
        b->bar = gtk_progress_bar_new();
        gtk_widget_set_hexpand(b->bar, TRUE);
        gtk_widget_set_valign(b->bar, GTK_ALIGN_CENTER);
        b->pct = gtk_label_new("");
        gtk_widget_add_css_class(b->pct, "dim");
        gtk_label_set_xalign(GTK_LABEL(b->pct), 1.0f);
        gtk_widget_set_size_request(b->pct, 34, -1);
        gtk_box_append(GTK_BOX(b->row), b->name);
        gtk_box_append(GTK_BOX(b->row), b->bar);
        gtk_box_append(GTK_BOX(b->row), b->pct);
        gtk_widget_set_visible(b->row, FALSE);
        gtk_box_append(GTK_BOX(power), b->row);
    }

    P.limit_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(P.limit_row, "limit-row");
    GtkWidget *ltexts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    P.limit_title = gtk_label_new("Charge limit");
    gtk_widget_add_css_class(P.limit_title, "limit-title");
    gtk_label_set_xalign(GTK_LABEL(P.limit_title), 0.0f);
    P.limit_sub = gtk_label_new("");
    gtk_widget_add_css_class(P.limit_sub, "dim");
    gtk_label_set_xalign(GTK_LABEL(P.limit_sub), 0.0f);
    gtk_box_append(GTK_BOX(ltexts), P.limit_title);
    gtk_box_append(GTK_BOX(ltexts), P.limit_sub);
    gtk_widget_set_hexpand(ltexts, TRUE);
    P.limit_switch = gtk_switch_new();
    gtk_widget_set_valign(P.limit_switch, GTK_ALIGN_CENTER);
    g_signal_connect(P.limit_switch, "notify::active", G_CALLBACK(on_limit_switch), NULL);
    gtk_box_append(GTK_BOX(P.limit_row), ltexts);
    gtk_box_append(GTK_BOX(P.limit_row), P.limit_switch);
    gtk_widget_set_visible(P.limit_row, FALSE);
    gtk_box_append(GTK_BOX(power), P.limit_row);
    gtk_box_append(GTK_BOX(col), power);

    /* focus and night light */
    GtkWidget *row2 = gtk_grid_new();

    gtk_grid_set_column_spacing(GTK_GRID(row2), 10);
    gtk_grid_set_column_homogeneous(GTK_GRID(row2), TRUE);
    P.t_dnd = tile_new(MG_G_DND, "Focus", on_tile, NULL, "dnd");
    P.t_night = tile_new(MG_G_NIGHT, "Night Light", on_tile, NULL, "night");
    gtk_grid_attach(GTK_GRID(row2), P.t_dnd->root, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(row2), P.t_night->root, 1, 0, 1, 1);
    gtk_box_append(GTK_BOX(col), row2);

    return col;
}

static void build_ui(void)
{
    mg_style_init("control-panel.css");

    P.history = g_queue_new();
    P.profile = g_strdup("balanced");
    P.wifi_ssid = g_strdup("");
    P.bt_device = g_strdup("");
    P.usage = g_strdup("");
    P.wwan_tech = g_strdup("");
    P.limit_value = 100;
    P.page = g_strdup("main");

    P.win = mg_overlay_new(P.app, "macglass-cc");

    P.card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(P.card, "cc");
    gtk_widget_set_halign(P.card, GTK_ALIGN_END);
    gtk_widget_set_valign(P.card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(P.card, 44);
    gtk_widget_set_margin_end(P.card, 12);

    P.stack = gtk_stack_new();
    gtk_stack_set_vhomogeneous(GTK_STACK(P.stack), FALSE);
    gtk_stack_set_hhomogeneous(GTK_STACK(P.stack), TRUE);
    gtk_stack_set_transition_duration(GTK_STACK(P.stack), 240);
    gtk_widget_set_size_request(P.stack, 344, -1);

    P.main_scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(P.main_scroller), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(P.main_scroller), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(P.main_scroller), build_main());

    gtk_stack_add_named(GTK_STACK(P.stack), P.main_scroller, "main");
    gtk_stack_add_named(GTK_STACK(P.stack), page_wifi_new(), "wifi");
    gtk_stack_add_named(GTK_STACK(P.stack), page_bluetooth_new(), "bluetooth");
    gtk_stack_add_named(GTK_STACK(P.stack), page_mobile_new(), "mobile");
    gtk_box_append(GTK_BOX(P.card), P.stack);
    gtk_window_set_child(P.win, P.card);

    GtkEventController *keys = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(GTK_WIDGET(P.win), keys);

    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "pressed", G_CALLBACK(on_root_click), NULL);
    gtk_widget_add_controller(GTK_WIDGET(P.win), GTK_EVENT_CONTROLLER(click));

    /* Fill the tiles once so the first open is already populated. */
    render_tiles();
    refresh_all();
}

/* ------------------------------------------------------------ application */
static void on_startup(GApplication *app, gpointer data)
{
    P.app = GTK_APPLICATION(app);
    g_application_hold(app);
    build_ui();
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
    int argc = 0;
    char **argv = g_application_command_line_get_arguments(cl, &argc);
    const char *cmd = argc > 1 ? argv[1] : "toggle";

    if (g_strcmp0(cmd, "quit") == 0)
    {
        g_application_quit(app);
    }
    else if (g_strcmp0(cmd, "preload") == 0)
    {
        /* stay hidden */
    }
    else if (P.visible)
    {
        hide_panel();
    }
    else if (g_strcmp0(cmd, "wifi") == 0 || g_strcmp0(cmd, "bluetooth") == 0 ||
             g_strcmp0(cmd, "mobile") == 0)
    {
        show_panel(cmd);
    }
    else
    {
        show_panel(NULL);
    }
    g_strfreev(argv);
    return 0;
}

int main(int argc, char **argv)
{
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);

    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);
    return status;
}
