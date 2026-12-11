/* pages.c : the Wi-Fi, Bluetooth and Mobile sub pages of the Control Panel.
 * Real text inputs live here (Wi-Fi password, hidden SSID, SIM PIN, APN). */

#include <string.h>

#include "panel.h"

static void status_set(GtkWidget *label, const char *msg, gboolean error)
{
    gtk_label_set_text(GTK_LABEL(label), msg);
    if (error)
    {
        gtk_widget_add_css_class(label, "error");
    }
    else
    {
        gtk_widget_remove_css_class(label, "error");
    }
    gtk_widget_set_visible(label, msg[0] != '\0');
}

static void list_clear(GtkWidget *box)
{
    GtkWidget *child;

    while ((child = gtk_widget_get_first_child(box)) != NULL)
    {
        gtk_box_remove(GTK_BOX(box), child);
    }
}

static GtkWidget *scroller_new(GtkWidget *child, int max_height)
{
    GtkWidget *sw = gtk_scrolled_window_new();

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), max_height);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), child);
    return sw;
}

static GtkWidget *pill_button(const char *text, GCallback fn, gpointer user)
{
    GtkWidget *b = gtk_label_new(text);

    gtk_widget_add_css_class(b, "pill-btn");
    click_connect(b, fn, user);
    return b;
}

/* =================================================================== Wi-Fi */
static struct
{
    GtkWidget *root;
    GtkWidget *list;
    GtkWidget *status;
    GtkWidget *off_note;
    GtkWidget *hidden_rev;
    GtkWidget *hidden_ssid;
    GtkWidget *hidden_pw;
    GtkWidget *open_rev;     /* revealer of the row whose password prompt is open */
    char *last;
    char *deferred;          /* list that arrived while a prompt was open */
    guint poll;
    gboolean active;
    gboolean enabled;
} W;

static void wifi_poll(void);

static const char *wifi_glyph(int signal)
{
    if (signal >= 75)
    {
        return MG_G_WIFI_4;
    }
    if (signal >= 50)
    {
        return MG_G_WIFI_3;
    }
    if (signal >= 25)
    {
        return MG_G_WIFI_2;
    }
    return MG_G_WIFI_1;
}

typedef struct
{
    char *ssid;
} SsidCtx;

static void wifi_connect_done(gboolean ok, const char *out, gpointer user)
{
    SsidCtx *ctx = user;
    char *msg = g_strdup(out);

    g_strstrip(msg);
    if (msg[0] == '\0')
    {
        g_free(msg);
        msg = g_strdup(ok ? "Done" : "Failed");
    }
    status_set(W.status, msg, !ok);
    g_free(msg);
    panel_refresh("wifi");
    wifi_poll();
    g_free(ctx->ssid);
    g_free(ctx);
}

static void wifi_connect(const char *ssid, const char *pw, gboolean hidden)
{
    char *msg = g_strdup_printf("Connecting to %s...", ssid);
    SsidCtx *ctx = g_new0(SsidCtx, 1);

    ctx->ssid = g_strdup(ssid);
    status_set(W.status, msg, FALSE);
    g_free(msg);
    mg_script(wifi_connect_done, ctx, "act.sh", "wifi-connect", ssid, pw != NULL ? pw : "",
              hidden ? "hidden" : "", NULL);
}

static void wifi_simple_done(gboolean ok, const char *out, gpointer user)
{
    char *msg = g_strdup(out);

    g_strstrip(msg);
    status_set(W.status, ok ? "" : msg, !ok);
    g_free(msg);
    panel_refresh("wifi");
    wifi_poll();
}

static void on_pw_activate(GtkWidget *entry, gpointer data)
{
    GtkWidget *row = data;
    const char *pw = gtk_editable_get_text(GTK_EDITABLE(entry));

    if (pw[0] == '\0')
    {
        return;
    }
    wifi_connect(g_object_get_data(G_OBJECT(row), "ssid"), pw, FALSE);
    gtk_editable_set_text(GTK_EDITABLE(entry), "");
    if (W.open_rev != NULL)
    {
        gtk_revealer_set_reveal_child(GTK_REVEALER(W.open_rev), FALSE);
        W.open_rev = NULL;
    }
}

static void on_join_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *entry = data;

    on_pw_activate(entry, g_object_get_data(G_OBJECT(entry), "row"));
}

static void on_wifi_row_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *head = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    GtkWidget *row = g_object_get_data(G_OBJECT(head), "row");
    GtkWidget *forget = g_object_get_data(G_OBJECT(row), "forget");
    GtkWidget *hit = gtk_widget_pick(head, x, y, GTK_PICK_DEFAULT);
    const char *ssid = g_object_get_data(G_OBJECT(row), "ssid");

    if (forget != NULL && hit != NULL && (hit == forget || gtk_widget_is_ancestor(hit, forget)))
    {
        mg_script(wifi_simple_done, NULL, "act.sh", "wifi-forget", ssid, NULL);
        return;
    }
    if (g_object_get_data(G_OBJECT(row), "active") != NULL)
    {
        status_set(W.status, "Disconnecting...", FALSE);
        mg_script(wifi_simple_done, NULL, "act.sh", "wifi-disconnect", NULL);
        return;
    }
    if (g_object_get_data(G_OBJECT(row), "saved") != NULL ||
        g_object_get_data(G_OBJECT(row), "secure") == NULL)
    {
        wifi_connect(ssid, "", FALSE);
        return;
    }

    GtkWidget *rev = g_object_get_data(G_OBJECT(row), "rev");
    gboolean was_open = gtk_revealer_get_reveal_child(GTK_REVEALER(rev));

    if (W.open_rev != NULL)
    {
        gtk_revealer_set_reveal_child(GTK_REVEALER(W.open_rev), FALSE);
        W.open_rev = NULL;
    }
    if (!was_open)
    {
        GtkWidget *entry = g_object_get_data(G_OBJECT(row), "entry");

        gtk_revealer_set_reveal_child(GTK_REVEALER(rev), TRUE);
        W.open_rev = rev;
        gtk_widget_grab_focus(entry);
    }
}

static GtkWidget *wifi_row(JsonObject *o)
{
    const char *ssid = pj_str(o, "ssid");
    gboolean secure = pj_bool(o, "secure", FALSE);
    gboolean active = pj_bool(o, "active", FALSE);
    gboolean saved = pj_bool(o, "saved", FALSE);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *name = gtk_label_new(ssid);

    gtk_widget_add_css_class(row, "net");
    gtk_widget_add_css_class(head, "net-head");
    if (active)
    {
        gtk_widget_add_css_class(row, "active");
    }
    gtk_box_append(GTK_BOX(head), mg_glyph(wifi_glyph(pj_int(o, "signal", 0)), "net-glyph"));
    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_box_append(GTK_BOX(head), name);
    if (secure)
    {
        gtk_box_append(GTK_BOX(head), mg_glyph(MG_G_LOCK, "net-lock"));
    }
    if (active)
    {
        gtk_box_append(GTK_BOX(head), mg_glyph(MG_G_CHECK, "net-check"));
    }
    GtkWidget *forget = NULL;

    if (saved && !active)
    {
        forget = mg_glyph(MG_G_CLOSE, "net-forget");
        gtk_widget_set_tooltip_text(forget, "Forget this network");
        gtk_box_append(GTK_BOX(head), forget);
    }
    gtk_box_append(GTK_BOX(row), head);

    GtkWidget *rev = gtk_revealer_new();
    GtkWidget *prompt = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *entry = gtk_password_entry_new();

    gtk_revealer_set_transition_type(GTK_REVEALER(rev), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(rev), 180);
    gtk_widget_add_css_class(prompt, "net-prompt");
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), TRUE);
    gtk_widget_set_hexpand(entry, TRUE);
    g_object_set(entry, "placeholder-text", "Password", NULL);
    g_object_set_data(G_OBJECT(entry), "row", row);
    g_signal_connect(entry, "activate", G_CALLBACK(on_pw_activate), row);
    gtk_box_append(GTK_BOX(prompt), entry);
    gtk_box_append(GTK_BOX(prompt), pill_button("Join", G_CALLBACK(on_join_click), entry));
    gtk_revealer_set_child(GTK_REVEALER(rev), prompt);
    gtk_box_append(GTK_BOX(row), rev);

    g_object_set_data_full(G_OBJECT(row), "ssid", g_strdup(ssid), g_free);
    g_object_set_data(G_OBJECT(row), "rev", rev);
    g_object_set_data(G_OBJECT(row), "entry", entry);
    g_object_set_data(G_OBJECT(row), "forget", forget);
    if (secure)
    {
        g_object_set_data(G_OBJECT(row), "secure", GINT_TO_POINTER(1));
    }
    if (saved)
    {
        g_object_set_data(G_OBJECT(row), "saved", GINT_TO_POINTER(1));
    }
    if (active)
    {
        g_object_set_data(G_OBJECT(row), "active", GINT_TO_POINTER(1));
    }
    click_connect(head, G_CALLBACK(on_wifi_row_click), NULL);
    /* the gesture sits on head, but the handler needs the row */
    g_object_set_data(G_OBJECT(head), "row", row);
    return row;
}

static void wifi_apply(const char *json)
{
    JsonNode *root = pj_parse(json);

    if (root == NULL || !JSON_NODE_HOLDS_ARRAY(root))
    {
        if (root != NULL)
        {
            json_node_unref(root);
        }
        return;
    }
    list_clear(W.list);
    W.open_rev = NULL;

    JsonArray *arr = json_node_get_array(root);

    for (guint i = 0; i < json_array_get_length(arr); i++)
    {
        JsonObject *o = json_array_get_object_element(arr, i);

        gtk_box_append(GTK_BOX(W.list), wifi_row(o));
    }
    if (json_array_get_length(arr) == 0)
    {
        GtkWidget *none = gtk_label_new(W.enabled ? "No networks found" : "");

        gtk_widget_add_css_class(none, "none");
        gtk_box_append(GTK_BOX(W.list), none);
    }
    json_node_unref(root);
}

static void wifi_list_done(gboolean ok, const char *out, gpointer user)
{
    if (!ok || !W.active)
    {
        return;
    }
    if (g_strcmp0(out, W.last) == 0)
    {
        return;
    }
    g_free(W.last);
    W.last = g_strdup(out);
    /* Do not rebuild under the user's fingers while a password prompt is open. */
    if (W.open_rev != NULL && gtk_revealer_get_reveal_child(GTK_REVEALER(W.open_rev)))
    {
        g_free(W.deferred);
        W.deferred = g_strdup(out);
        return;
    }
    g_clear_pointer(&W.deferred, g_free);
    wifi_apply(out);
}

static void wifi_poll(void)
{
    if (W.enabled)
    {
        mg_script(wifi_list_done, NULL, "status.sh", "wifilist", NULL);
    }
}

static gboolean wifi_poll_tick(gpointer data)
{
    wifi_poll();
    return W.active ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static gboolean wifi_after_scan(gpointer data)
{
    wifi_poll();
    return G_SOURCE_REMOVE;
}

static void wifi_turn_on_done(gboolean ok, const char *out, gpointer user)
{
    panel_refresh("wifi");
    g_timeout_add(1500, wifi_after_scan, NULL);
}

static void on_wifi_turn_on(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    panel_set_override("wifi", 1);
    mg_script(wifi_turn_on_done, NULL, "act.sh", "wifi", "on", NULL);
}

static void on_hidden_toggle(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    gboolean open = gtk_revealer_get_reveal_child(GTK_REVEALER(W.hidden_rev));

    gtk_revealer_set_reveal_child(GTK_REVEALER(W.hidden_rev), !open);
    if (!open)
    {
        gtk_widget_grab_focus(W.hidden_ssid);
    }
}

static void on_hidden_join(GtkWidget *w, gpointer data)
{
    const char *ssid = gtk_editable_get_text(GTK_EDITABLE(W.hidden_ssid));
    const char *pw = gtk_editable_get_text(GTK_EDITABLE(W.hidden_pw));

    if (ssid[0] == '\0')
    {
        gtk_widget_grab_focus(W.hidden_ssid);
        return;
    }
    wifi_connect(ssid, pw, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(W.hidden_pw), "");
    gtk_revealer_set_reveal_child(GTK_REVEALER(W.hidden_rev), FALSE);
}

static void on_hidden_join_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    on_hidden_join(NULL, NULL);
}

static void on_hidden_ssid_activate(GtkWidget *w, gpointer data)
{
    gtk_widget_grab_focus(W.hidden_pw);
}

static void on_wifi_rescan(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    status_set(W.status, "Scanning...", FALSE);
    mg_script(NULL, NULL, "act.sh", "wifi-scan", NULL);
    g_timeout_add(2000, wifi_after_scan, NULL);
}

GtkWidget *page_wifi_new(void)
{
    W.root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(W.root, "page");

    GtkWidget *scan = mg_glyph(MG_G_REFRESH, "head-action");

    gtk_widget_set_tooltip_text(scan, "Scan again");
    click_connect(scan, G_CALLBACK(on_wifi_rescan), NULL);
    gtk_box_append(GTK_BOX(W.root), page_header("Wi-Fi", scan));

    W.off_note = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(W.off_note, "off-note");
    GtkWidget *note_text = gtk_label_new("Wi-Fi is off");

    gtk_widget_set_hexpand(note_text, TRUE);
    gtk_label_set_xalign(GTK_LABEL(note_text), 0.0f);
    gtk_box_append(GTK_BOX(W.off_note), note_text);
    gtk_box_append(GTK_BOX(W.off_note), pill_button("Turn on", G_CALLBACK(on_wifi_turn_on), NULL));
    gtk_widget_set_visible(W.off_note, FALSE);
    gtk_box_append(GTK_BOX(W.root), W.off_note);

    W.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(W.root), scroller_new(W.list, 300));

    /* Hidden network: inline SSID + password. */
    GtkWidget *other = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *other_text = gtk_label_new("Other network...");

    gtk_widget_add_css_class(other, "net-head");
    gtk_widget_add_css_class(other, "net-other");
    gtk_box_append(GTK_BOX(other), mg_glyph(MG_G_WIFI, "net-glyph"));
    gtk_label_set_xalign(GTK_LABEL(other_text), 0.0f);
    gtk_widget_set_hexpand(other_text, TRUE);
    gtk_box_append(GTK_BOX(other), other_text);
    click_connect(other, G_CALLBACK(on_hidden_toggle), NULL);
    gtk_box_append(GTK_BOX(W.root), other);

    W.hidden_rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(W.hidden_rev),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

    gtk_widget_add_css_class(hbox, "net-prompt");
    W.hidden_ssid = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(W.hidden_ssid), "Network name (SSID)");
    g_signal_connect(W.hidden_ssid, "activate", G_CALLBACK(on_hidden_ssid_activate), NULL);
    gtk_box_append(GTK_BOX(hbox), W.hidden_ssid);
    GtkWidget *pw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    W.hidden_pw = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(W.hidden_pw), TRUE);
    gtk_widget_set_hexpand(W.hidden_pw, TRUE);
    g_object_set(W.hidden_pw, "placeholder-text", "Password (empty if open)", NULL);
    g_signal_connect(W.hidden_pw, "activate", G_CALLBACK(on_hidden_join), NULL);
    gtk_box_append(GTK_BOX(pw_row), W.hidden_pw);
    gtk_box_append(GTK_BOX(pw_row), pill_button("Join", G_CALLBACK(on_hidden_join_click), NULL));
    gtk_box_append(GTK_BOX(hbox), pw_row);
    gtk_revealer_set_child(GTK_REVEALER(W.hidden_rev), hbox);
    gtk_box_append(GTK_BOX(W.root), W.hidden_rev);

    W.status = gtk_label_new("");
    gtk_widget_add_css_class(W.status, "page-status");
    gtk_label_set_xalign(GTK_LABEL(W.status), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(W.status), TRUE);
    gtk_widget_set_visible(W.status, FALSE);
    gtk_box_append(GTK_BOX(W.root), W.status);
    return W.root;
}

void page_wifi_state(gboolean enabled)
{
    W.enabled = enabled;
    if (W.off_note != NULL)
    {
        gtk_widget_set_visible(W.off_note, !enabled);
    }
}

void page_wifi_enter(void)
{
    W.active = TRUE;
    status_set(W.status, "", FALSE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(W.hidden_rev), FALSE);
    g_clear_pointer(&W.last, g_free);
    mg_script(NULL, NULL, "act.sh", "wifi-scan", NULL);
    wifi_poll();
    g_timeout_add(2500, wifi_after_scan, NULL);
    if (W.poll != 0)
    {
        g_source_remove(W.poll);
    }
    W.poll = g_timeout_add_seconds(5, wifi_poll_tick, NULL);
}

void page_wifi_leave(void)
{
    W.active = FALSE;
    if (W.poll != 0)
    {
        g_source_remove(W.poll);
        W.poll = 0;
    }
}

/* ================================================================ Bluetooth */
static struct
{
    GtkWidget *root;
    GtkWidget *list;
    GtkWidget *status;
    GtkWidget *off_note;
    GtkWidget *scan_btn;
    char *last;
    guint poll;
    gboolean active;
    gboolean enabled;
    gboolean scanning;
} B;

static void bt_poll(void);

static void bt_done(gboolean ok, const char *out, gpointer user)
{
    char *msg = g_strdup(out);

    g_strstrip(msg);
    status_set(B.status, ok ? msg : (msg[0] != '\0' ? msg : "Failed"), !ok);
    g_free(msg);
    panel_refresh("bluetooth");
    bt_poll();
}

static void on_bt_row_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *head = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    GtkWidget *row = g_object_get_data(G_OBJECT(head), "row");
    GtkWidget *forget = g_object_get_data(G_OBJECT(row), "forget");
    GtkWidget *hit = gtk_widget_pick(head, x, y, GTK_PICK_DEFAULT);
    const char *mac = g_object_get_data(G_OBJECT(row), "mac");
    gboolean paired = g_object_get_data(G_OBJECT(row), "paired") != NULL;
    gboolean connected = g_object_get_data(G_OBJECT(row), "connected") != NULL;

    if (forget != NULL && hit != NULL && (hit == forget || gtk_widget_is_ancestor(hit, forget)))
    {
        mg_script(bt_done, NULL, "act.sh", "bt-forget", mac, NULL);
        return;
    }
    if (connected)
    {
        status_set(B.status, "Disconnecting...", FALSE);
        mg_script(bt_done, NULL, "act.sh", "bt-disconnect", mac, NULL);
    }
    else if (paired)
    {
        status_set(B.status, "Connecting...", FALSE);
        mg_script(bt_done, NULL, "act.sh", "bt-connect", mac, NULL);
    }
    else
    {
        status_set(B.status, "Pairing... keep the device in pairing mode", FALSE);
        mg_script(bt_done, NULL, "act.sh", "bt-pair", mac, NULL);
    }
}

static GtkWidget *bt_row(JsonObject *o)
{
    const char *name = pj_str(o, "name");
    gboolean paired = pj_bool(o, "paired", FALSE);
    gboolean connected = pj_bool(o, "connected", FALSE);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *label = gtk_label_new(name);
    GtkWidget *state = gtk_label_new(connected ? "Connected" : (paired ? "Paired" : "Pair"));

    gtk_widget_add_css_class(row, "net");
    gtk_widget_add_css_class(head, "net-head");
    if (connected)
    {
        gtk_widget_add_css_class(row, "active");
    }
    gtk_box_append(GTK_BOX(head),
                   mg_glyph(connected ? MG_G_BT_CONNECTED : MG_G_BLUETOOTH, "net-glyph"));
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(head), label);
    gtk_widget_add_css_class(state, "net-state");
    gtk_box_append(GTK_BOX(head), state);

    GtkWidget *forget = NULL;

    if (paired && !connected)
    {
        forget = mg_glyph(MG_G_CLOSE, "net-forget");
        gtk_widget_set_tooltip_text(forget, "Remove this device");
        gtk_box_append(GTK_BOX(head), forget);
    }
    gtk_box_append(GTK_BOX(row), head);

    g_object_set_data_full(G_OBJECT(row), "mac", g_strdup(pj_str(o, "mac")), g_free);
    g_object_set_data(G_OBJECT(row), "forget", forget);
    if (paired)
    {
        g_object_set_data(G_OBJECT(row), "paired", GINT_TO_POINTER(1));
    }
    if (connected)
    {
        g_object_set_data(G_OBJECT(row), "connected", GINT_TO_POINTER(1));
    }
    g_object_set_data(G_OBJECT(head), "row", row);
    click_connect(head, G_CALLBACK(on_bt_row_click), NULL);
    return row;
}

static void bt_list_done(gboolean ok, const char *out, gpointer user)
{
    if (!ok || !B.active || g_strcmp0(out, B.last) == 0)
    {
        return;
    }
    g_free(B.last);
    B.last = g_strdup(out);

    JsonNode *root = pj_parse(out);

    if (root == NULL || !JSON_NODE_HOLDS_ARRAY(root))
    {
        if (root != NULL)
        {
            json_node_unref(root);
        }
        return;
    }
    list_clear(B.list);

    JsonArray *arr = json_node_get_array(root);

    for (guint i = 0; i < json_array_get_length(arr); i++)
    {
        gtk_box_append(GTK_BOX(B.list), bt_row(json_array_get_object_element(arr, i)));
    }
    if (json_array_get_length(arr) == 0)
    {
        GtkWidget *none = gtk_label_new(B.enabled ? "No devices yet. Press Scan." : "");

        gtk_widget_add_css_class(none, "none");
        gtk_box_append(GTK_BOX(B.list), none);
    }
    json_node_unref(root);
}

static void bt_poll(void)
{
    if (B.enabled)
    {
        mg_script(bt_list_done, NULL, "status.sh", "btlist", NULL);
    }
}

static gboolean bt_poll_tick(gpointer data)
{
    bt_poll();
    return B.active ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void bt_scan_done(gboolean ok, const char *out, gpointer user)
{
    B.scanning = FALSE;
    gtk_label_set_text(GTK_LABEL(B.scan_btn), "Scan");
    status_set(B.status, "", FALSE);
    bt_poll();
}

static gboolean bt_scan_refresh(gpointer data)
{
    bt_poll();
    return B.scanning ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void on_bt_scan(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    if (B.scanning || !B.enabled)
    {
        return;
    }
    B.scanning = TRUE;
    gtk_label_set_text(GTK_LABEL(B.scan_btn), "Scanning...");
    status_set(B.status, "Put the device in pairing mode", FALSE);
    mg_script(bt_scan_done, NULL, "act.sh", "bt-scan", NULL);
    g_timeout_add(2000, bt_scan_refresh, NULL);
}

static void bt_turn_on_done(gboolean ok, const char *out, gpointer user)
{
    panel_refresh("bluetooth");
    bt_poll();
}

static void on_bt_turn_on(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    panel_set_override("bluetooth", 1);
    mg_script(bt_turn_on_done, NULL, "act.sh", "bluetooth", "on", NULL);
}

GtkWidget *page_bluetooth_new(void)
{
    B.root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(B.root, "page");

    B.scan_btn = pill_button("Scan", G_CALLBACK(on_bt_scan), NULL);
    gtk_box_append(GTK_BOX(B.root), page_header("Bluetooth", B.scan_btn));

    B.off_note = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(B.off_note, "off-note");
    GtkWidget *note_text = gtk_label_new("Bluetooth is off");

    gtk_widget_set_hexpand(note_text, TRUE);
    gtk_label_set_xalign(GTK_LABEL(note_text), 0.0f);
    gtk_box_append(GTK_BOX(B.off_note), note_text);
    gtk_box_append(GTK_BOX(B.off_note), pill_button("Turn on", G_CALLBACK(on_bt_turn_on), NULL));
    gtk_widget_set_visible(B.off_note, FALSE);
    gtk_box_append(GTK_BOX(B.root), B.off_note);

    B.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(B.root), scroller_new(B.list, 320));

    B.status = gtk_label_new("");
    gtk_widget_add_css_class(B.status, "page-status");
    gtk_label_set_xalign(GTK_LABEL(B.status), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(B.status), TRUE);
    gtk_widget_set_visible(B.status, FALSE);
    gtk_box_append(GTK_BOX(B.root), B.status);
    return B.root;
}

void page_bluetooth_state(gboolean enabled)
{
    B.enabled = enabled;
    if (B.off_note != NULL)
    {
        gtk_widget_set_visible(B.off_note, !enabled);
    }
}

void page_bluetooth_enter(void)
{
    B.active = TRUE;
    status_set(B.status, "", FALSE);
    g_clear_pointer(&B.last, g_free);
    bt_poll();
    if (B.poll != 0)
    {
        g_source_remove(B.poll);
    }
    B.poll = g_timeout_add_seconds(4, bt_poll_tick, NULL);
}

void page_bluetooth_leave(void)
{
    B.active = FALSE;
    if (B.poll != 0)
    {
        g_source_remove(B.poll);
        B.poll = 0;
    }
}

/* =================================================================== Mobile */
static struct
{
    GtkWidget *root;
    GtkWidget *carrier;
    GtkWidget *network;
    GtkWidget *usage;
    GtkWidget *data_switch;
    GtkWidget *pin_box;
    GtkWidget *pin_entry;
    GtkWidget *apn_entry;
    GtkWidget *status;
    gboolean syncing;
    gboolean present;
    gboolean active;
    gboolean apn_dirty;
} M;

static void mobile_done(gboolean ok, const char *out, gpointer user)
{
    char *msg = g_strdup(out);

    g_strstrip(msg);
    status_set(M.status, msg, !ok);
    g_free(msg);
    panel_refresh("wwan");
}

static void mobile_pin_submit(GtkWidget *w, gpointer data)
{
    const char *pin = gtk_editable_get_text(GTK_EDITABLE(M.pin_entry));

    if (pin[0] == '\0')
    {
        return;
    }
    status_set(M.status, "Unlocking...", FALSE);
    mg_script(mobile_done, NULL, "act.sh", "sim-pin", pin, NULL);
    gtk_editable_set_text(GTK_EDITABLE(M.pin_entry), "");
}

static void on_pin_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    mobile_pin_submit(NULL, NULL);
}

static void mobile_apn_submit(GtkWidget *w, gpointer data)
{
    const char *apn = gtk_editable_get_text(GTK_EDITABLE(M.apn_entry));

    if (apn[0] == '\0')
    {
        return;
    }
    M.apn_dirty = FALSE;
    status_set(M.status, "Saving...", FALSE);
    mg_script(mobile_done, NULL, "act.sh", "mobile-apn", apn, NULL);
}

static void on_apn_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    mobile_apn_submit(NULL, NULL);
}

static void on_apn_changed(GtkEditable *e, gpointer data)
{
    if (!M.syncing)
    {
        M.apn_dirty = TRUE;
    }
}

static void on_data_switch(GObject *sw, GParamSpec *pspec, gpointer data)
{
    if (M.syncing)
    {
        return;
    }
    gboolean on = gtk_switch_get_active(GTK_SWITCH(sw));

    panel_set_override("wwan", on ? 1 : 0);
    mg_script(mobile_done, NULL, "act.sh", "wwan", on ? "on" : "off", NULL);
}

GtkWidget *page_mobile_new(void)
{
    M.root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(M.root, "page");
    gtk_box_append(GTK_BOX(M.root), page_header("Mobile Data", NULL));

    GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);

    gtk_widget_add_css_class(info, "mobile-info");
    M.carrier = gtk_label_new("No modem");
    gtk_widget_add_css_class(M.carrier, "mobile-carrier");
    gtk_label_set_xalign(GTK_LABEL(M.carrier), 0.0f);
    M.network = gtk_label_new("");
    gtk_widget_add_css_class(M.network, "dim");
    gtk_label_set_xalign(GTK_LABEL(M.network), 0.0f);
    M.usage = gtk_label_new("");
    gtk_widget_add_css_class(M.usage, "dim");
    gtk_label_set_xalign(GTK_LABEL(M.usage), 0.0f);
    gtk_box_append(GTK_BOX(info), M.carrier);
    gtk_box_append(GTK_BOX(info), M.network);
    gtk_box_append(GTK_BOX(info), M.usage);
    gtk_box_append(GTK_BOX(M.root), info);

    GtkWidget *data_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *data_label = gtk_label_new("Mobile data");

    gtk_widget_add_css_class(data_row, "setting-row");
    gtk_label_set_xalign(GTK_LABEL(data_label), 0.0f);
    gtk_widget_set_hexpand(data_label, TRUE);
    M.data_switch = gtk_switch_new();
    gtk_widget_set_valign(M.data_switch, GTK_ALIGN_CENTER);
    g_signal_connect(M.data_switch, "notify::active", G_CALLBACK(on_data_switch), NULL);
    gtk_box_append(GTK_BOX(data_row), data_label);
    gtk_box_append(GTK_BOX(data_row), M.data_switch);
    gtk_box_append(GTK_BOX(M.root), data_row);

    M.pin_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(M.pin_box, "setting-block");
    GtkWidget *pin_title = gtk_label_new("SIM PIN required");

    gtk_widget_add_css_class(pin_title, "block-title");
    gtk_label_set_xalign(GTK_LABEL(pin_title), 0.0f);
    gtk_box_append(GTK_BOX(M.pin_box), pin_title);
    GtkWidget *pin_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    M.pin_entry = gtk_password_entry_new();
    gtk_widget_set_hexpand(M.pin_entry, TRUE);
    g_object_set(M.pin_entry, "placeholder-text", "PIN", NULL);
    g_signal_connect(M.pin_entry, "activate", G_CALLBACK(mobile_pin_submit), NULL);
    gtk_box_append(GTK_BOX(pin_row), M.pin_entry);
    gtk_box_append(GTK_BOX(pin_row), pill_button("Unlock", G_CALLBACK(on_pin_click), NULL));
    gtk_box_append(GTK_BOX(M.pin_box), pin_row);
    gtk_widget_set_visible(M.pin_box, FALSE);
    gtk_box_append(GTK_BOX(M.root), M.pin_box);

    GtkWidget *apn_block = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

    gtk_widget_add_css_class(apn_block, "setting-block");
    GtkWidget *apn_title = gtk_label_new("Access point name (APN)");

    gtk_widget_add_css_class(apn_title, "block-title");
    gtk_label_set_xalign(GTK_LABEL(apn_title), 0.0f);
    gtk_box_append(GTK_BOX(apn_block), apn_title);
    GtkWidget *apn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    M.apn_entry = gtk_entry_new();
    gtk_widget_set_hexpand(M.apn_entry, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(M.apn_entry), "internet.carrier.com");
    g_signal_connect(M.apn_entry, "activate", G_CALLBACK(mobile_apn_submit), NULL);
    g_signal_connect(M.apn_entry, "changed", G_CALLBACK(on_apn_changed), NULL);
    gtk_box_append(GTK_BOX(apn_row), M.apn_entry);
    gtk_box_append(GTK_BOX(apn_row), pill_button("Save", G_CALLBACK(on_apn_click), NULL));
    gtk_box_append(GTK_BOX(apn_block), apn_row);
    gtk_box_append(GTK_BOX(M.root), apn_block);

    M.status = gtk_label_new("");
    gtk_widget_add_css_class(M.status, "page-status");
    gtk_label_set_xalign(GTK_LABEL(M.status), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(M.status), TRUE);
    gtk_widget_set_visible(M.status, FALSE);
    gtk_box_append(GTK_BOX(M.root), M.status);
    return M.root;
}

void page_mobile_apply(JsonObject *w)
{
    M.syncing = TRUE;
    M.present = pj_bool(w, "present", FALSE);
    if (!M.present)
    {
        gtk_label_set_text(GTK_LABEL(M.carrier), "No modem found");
        gtk_label_set_text(GTK_LABEL(M.network), "Insert a SIM and check ModemManager");
        gtk_label_set_text(GTK_LABEL(M.usage), "");
        gtk_widget_set_sensitive(M.data_switch, FALSE);
        gtk_widget_set_visible(M.pin_box, FALSE);
        M.syncing = FALSE;
        return;
    }
    const char *carrier = pj_str(w, "carrier");
    const char *tech = pj_str(w, "tech");
    char *net = g_strdup_printf("%s%s%d%% signal", tech, tech[0] != '\0' ? ", " : "",
                                pj_int(w, "quality", 0));

    gtk_label_set_text(GTK_LABEL(M.carrier), carrier[0] != '\0' ? carrier : "Searching...");
    gtk_label_set_text(GTK_LABEL(M.network), net);
    g_free(net);
    gtk_widget_set_sensitive(M.data_switch, TRUE);
    gtk_switch_set_active(GTK_SWITCH(M.data_switch), pj_bool(w, "data", FALSE));
    gtk_widget_set_visible(M.pin_box, pj_bool(w, "locked", FALSE));
    if (!M.apn_dirty && !gtk_widget_has_focus(gtk_widget_get_first_child(M.apn_entry)))
    {
        gtk_editable_set_text(GTK_EDITABLE(M.apn_entry), pj_str(w, "apn"));
        M.apn_dirty = FALSE;
    }
    M.syncing = FALSE;
}

void page_mobile_usage(const char *text)
{
    gtk_label_set_text(GTK_LABEL(M.usage), text);
}

void page_mobile_enter(void)
{
    M.active = TRUE;
    status_set(M.status, "", FALSE);
    panel_refresh("wwan");
    panel_refresh("usage");
}

void page_mobile_leave(void)
{
    M.active = FALSE;
}
