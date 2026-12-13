/* macglass-calendar : month calendar popover with Google Calendar sync.
 *
 * Reads secret iCal addresses from ~/.config/macglass/calendar.conf, keeps a
 * copy of each feed in ~/.cache/macglass/calendar (so it works offline) and
 * shows colored dots under days plus the selected day's events underneath.
 * Read only. Colors come from palette.css and calendar.css. */
#include <locale.h>
#include <string.h>

#include "../common/mg.h"
#include "ics.h"
#include "remind.h"
#include "store.h"

#define APP_ID "dev.macglass.Calendar"
#define GRID_DAYS 42

typedef struct
{
    GtkWidget *box;
    GtkWidget *num;
    GtkWidget *dots[3];
    char dot_class[3][24];
} Cell;

static struct
{
    GtkApplication *app;
    GtkWindow *win;
    GtkWidget *card;
    gboolean visible;

    CalStore store;
    GTimeZone *tz;
    GtkCssProvider *cal_css;
    int view_year, view_month;
    int sel_jd, today_jd, grid_start;
    GArray *events; /* IcsEvent, sorted */
    GArray *day[GRID_DAYS]; /* guint indices into events */

    Cell cells[GRID_DAYS];
    GtkWidget *week[6];
    GtkWidget *weekday[7];
    GtkWidget *month_label;
    GtkWidget *agenda_title;
    GtkWidget *agenda_list;
    GtkWidget *status;
    guint tick;
    guint refresh;
} C;

static void rebuild(void);
static void sync_all(void);
static gboolean reload_conf_if_changed(void);
static void write_startpage_snapshot(void);

/* ---------------------------------------------------------------- helpers */
static int now_jd(void)
{
    return ics_jd_of_unix(g_get_real_time() / G_USEC_PER_SEC, C.tz);
}

static char *fmt_unix(gint64 t, const char *format)
{
    GDateTime *utc = g_date_time_new_from_unix_utc(t);
    GDateTime *loc = g_date_time_to_timezone(utc, C.tz);
    char *s = g_date_time_format(loc, format);

    g_date_time_unref(utc);
    g_date_time_unref(loc);
    return s;
}

static char *fmt_jd(int jd, const char *format)
{
    int y, m, d;

    ics_jd_ymd(jd, &y, &m, &d);
    GDateTime *dt = g_date_time_new(C.tz, y, m, d, 12, 0, 0);
    char *s = g_date_time_format(dt, format);

    g_date_time_unref(dt);
    return s;
}

static int iso_week(int jd)
{
    GDate d;

    g_date_clear(&d, 1);
    g_date_set_julian(&d, (guint32)jd);
    return (int)g_date_get_iso8601_week_of_year(&d);
}

static int event_cmp(gconstpointer a, gconstpointer b)
{
    const IcsEvent *x = a, *y = b;

    if (x->all_day != y->all_day)
    {
        return x->all_day ? -1 : 1;
    }
    if (x->start != y->start)
    {
        return x->start < y->start ? -1 : 1;
    }
    return x->jd_start - y->jd_start;
}

static void clear_events(void)
{
    for (guint i = 0; i < C.events->len; i++)
    {
        ics_event_clear(&g_array_index(C.events, IcsEvent, i));
    }
    g_array_set_size(C.events, 0);
    for (int i = 0; i < GRID_DAYS; i++)
    {
        g_array_set_size(C.day[i], 0);
    }
}

/* ------------------------------------------------------------------ style */
static void apply_calendar_colors(void)
{
    GString *css = g_string_new(NULL);

    for (guint i = 0; i < C.store.cals->len; i++)
    {
        const CalSource *src = C.store.cals->pdata[i];

        g_string_append_printf(css, ".cal-c%u { background-color: %s; }\n", i,
                               store_color(src, (int)i));
    }
    if (C.cal_css == NULL)
    {
        C.cal_css = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                                                   GTK_STYLE_PROVIDER(C.cal_css),
                                                   GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
    }
    gtk_css_provider_load_from_string(C.cal_css, css->str);
    g_string_free(css, TRUE);
}

/* ------------------------------------------------------------- the agenda */
static GtkWidget *label_new(const char *text, const char *css)
{
    GtkWidget *l = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 42);
    if (css != NULL)
    {
        gtk_widget_add_css_class(l, css);
    }
    return l;
}

static char *time_text(const IcsEvent *ev, int jd)
{
    if (ev->all_day)
    {
        if (ev->jd_end - ev->jd_start > 1)
        {
            char *a = fmt_jd(ev->jd_start, "%b %-d");
            char *b = fmt_jd(ev->jd_end - 1, "%b %-d");
            char *s = g_strdup_printf("All day, %s to %s", a, b);

            g_free(a);
            g_free(b);
            return s;
        }
        return g_strdup("All day");
    }
    char *from = fmt_unix(ev->start, "%H:%M");
    char *to = fmt_unix(ev->end, "%H:%M");
    char *s;

    if (ev->jd_start < jd)
    {
        s = g_strdup_printf("Until %s", to);
    }
    else if (ev->jd_end - ev->jd_start > 1)
    {
        char *day = fmt_unix(ev->end, "%b %-d");

        s = g_strdup_printf("%s to %s, %s", from, day, to);
        g_free(day);
    }
    else if (ev->end <= ev->start)
    {
        s = g_strdup(from);
    }
    else
    {
        s = g_strdup_printf("%s - %s", from, to);
    }
    g_free(from);
    g_free(to);
    return s;
}

static void render_agenda(void)
{
    GtkWidget *child;
    int idx = C.sel_jd - C.grid_start;
    char *title = fmt_jd(C.sel_jd, "%A, %-d %B");
    char *full;

    if (C.sel_jd == C.today_jd)
    {
        full = g_strdup_printf("%s  -  Today", title);
    }
    else
    {
        full = g_strdup(title);
    }
    gtk_label_set_text(GTK_LABEL(C.agenda_title), full);
    g_free(title);
    g_free(full);

    while ((child = gtk_widget_get_first_child(C.agenda_list)) != NULL)
    {
        gtk_box_remove(GTK_BOX(C.agenda_list), child);
    }

    if (C.store.cals->len == 0)
    {
        GtkWidget *hint = label_new("No calendar linked yet. In Google Calendar open Settings, "
                                    "pick a calendar, copy the secret address in iCal format and "
                                    "paste it into ~/.config/macglass/calendar.conf",
                                    "dim");

        gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_max_width_chars(GTK_LABEL(hint), 40);
        gtk_box_append(GTK_BOX(C.agenda_list), hint);
        return;
    }

    GArray *list = (idx >= 0 && idx < GRID_DAYS) ? C.day[idx] : NULL;

    if (list == NULL || list->len == 0)
    {
        gtk_box_append(GTK_BOX(C.agenda_list), label_new("Nothing planned", "dim"));
        return;
    }
    for (guint i = 0; i < list->len; i++)
    {
        const IcsEvent *ev = &g_array_index(C.events, IcsEvent, g_array_index(list, guint, i));
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        char cls[24];
        char *when = time_text(ev, C.sel_jd);

        gtk_widget_add_css_class(row, "event");
        gtk_widget_add_css_class(bar, "bar");
        g_snprintf(cls, sizeof cls, "cal-c%d", ev->cal);
        gtk_widget_add_css_class(bar, cls);
        gtk_box_append(GTK_BOX(row), bar);
        gtk_box_append(GTK_BOX(col), label_new(ev->summary, "event-title"));
        gtk_box_append(GTK_BOX(col), label_new(when, "dim"));
        if (ev->location[0] != '\0')
        {
            gtk_box_append(GTK_BOX(col), label_new(ev->location, "dim"));
        }
        gtk_widget_set_hexpand(col, TRUE);
        gtk_box_append(GTK_BOX(row), col);
        gtk_box_append(GTK_BOX(C.agenda_list), row);
        g_free(when);
    }
}

static char *rel_time(gint64 ago)
{
    if (ago < 60)
    {
        return g_strdup("just now");
    }
    if (ago < 3600)
    {
        return g_strdup_printf("%d min ago", (int)(ago / 60));
    }
    if (ago < 86400)
    {
        return g_strdup_printf("%d h ago", (int)(ago / 3600));
    }
    return g_strdup_printf("%d d ago", (int)(ago / 86400));
}

static void render_status(void)
{
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    gint64 oldest = 0;
    int failed = 0;
    gboolean syncing = FALSE;
    char *text;

    if (C.store.cals->len == 0)
    {
        gtk_label_set_text(GTK_LABEL(C.status), "Edit calendar.conf to add a calendar");
        return;
    }
    for (guint i = 0; i < C.store.cals->len; i++)
    {
        const CalSource *c = C.store.cals->pdata[i];

        failed += c->error != NULL ? 1 : 0;
        syncing = syncing || c->syncing;
        if (c->last_ok != 0 && (oldest == 0 || c->last_ok < oldest))
        {
            oldest = c->last_ok;
        }
    }
    if (syncing)
    {
        text = g_strdup("Syncing...");
    }
    else if (failed > 0)
    {
        char *rel = oldest != 0 ? rel_time(now - oldest) : NULL;

        text = rel != NULL ? g_strdup_printf("Offline (%d), saved copy from %s. Click to retry",
                                             failed, rel)
                           : g_strdup_printf("Offline (%d), nothing saved yet. Click to retry",
                                             failed);
        g_free(rel);
    }
    else if (oldest == 0)
    {
        text = g_strdup("Not synced yet");
    }
    else
    {
        char *rel = rel_time(now - oldest);

        text = g_strdup_printf("Synced %s", rel);
        g_free(rel);
    }
    gtk_label_set_text(GTK_LABEL(C.status), text);
    g_free(text);
}

/* ------------------------------------------------------------- the months */
static void set_dot(Cell *cell, int slot, int cal)
{
    GtkWidget *dot = cell->dots[slot];

    if (cell->dot_class[slot][0] != '\0')
    {
        gtk_widget_remove_css_class(dot, cell->dot_class[slot]);
        cell->dot_class[slot][0] = '\0';
    }
    if (cal < 0)
    {
        gtk_widget_set_visible(dot, FALSE);
        return;
    }
    g_snprintf(cell->dot_class[slot], sizeof cell->dot_class[slot], "cal-c%d", cal);
    gtk_widget_add_css_class(dot, cell->dot_class[slot]);
    gtk_widget_set_visible(dot, TRUE);
}

static void render_grid(void)
{
    char *label = fmt_jd(ics_jd(C.view_year, C.view_month, 1), "%B %Y");

    gtk_label_set_text(GTK_LABEL(C.month_label), label);
    g_free(label);

    for (int i = 0; i < 7; i++)
    {
        /* Any week will do: 2024-01-01 was a Monday. */
        int jd = ics_jd(2024, 1, 1) + ((C.store.week_start == 7 ? 6 : 0) + i) % 7;
        char *name = fmt_jd(jd, "%a");
        char *cut = g_utf8_offset_to_pointer(name, MIN(2, (int)g_utf8_strlen(name, -1)));

        *cut = '\0';
        gtk_label_set_text(GTK_LABEL(C.weekday[i]), name);
        g_free(name);
    }

    for (int r = 0; r < 6; r++)
    {
        int row_start = C.grid_start + r * 7;
        int thursday = row_start + ((4 - ics_jd_weekday(row_start)) + 7) % 7;
        char buf[8];

        g_snprintf(buf, sizeof buf, "%d", iso_week(thursday));
        gtk_label_set_text(GTK_LABEL(C.week[r]), buf);
    }

    for (int i = 0; i < GRID_DAYS; i++)
    {
        Cell *cell = &C.cells[i];
        int jd = C.grid_start + i, y, m, d;
        char buf[8];
        GArray *list = C.day[i];
        int shown = 0, last_cal = -1;

        ics_jd_ymd(jd, &y, &m, &d);
        g_snprintf(buf, sizeof buf, "%d", d);
        gtk_label_set_text(GTK_LABEL(cell->num), buf);

        if (m == C.view_month && y == C.view_year)
        {
            gtk_widget_remove_css_class(cell->box, "other");
        }
        else
        {
            gtk_widget_add_css_class(cell->box, "other");
        }
        if (jd == C.today_jd)
        {
            gtk_widget_add_css_class(cell->box, "today");
        }
        else
        {
            gtk_widget_remove_css_class(cell->box, "today");
        }
        if (jd == C.sel_jd)
        {
            gtk_widget_add_css_class(cell->box, "sel");
        }
        else
        {
            gtk_widget_remove_css_class(cell->box, "sel");
        }

        /* One dot per calendar that has something that day, at most three. */
        for (int cal = 0; cal < (int)C.store.cals->len && shown < 3; cal++)
        {
            for (guint k = 0; k < list->len; k++)
            {
                const IcsEvent *ev = &g_array_index(C.events, IcsEvent, g_array_index(list, guint, k));

                if (ev->cal == cal && cal != last_cal)
                {
                    set_dot(cell, shown++, cal);
                    last_cal = cal;
                    break;
                }
            }
        }
        for (int s = shown; s < 3; s++)
        {
            set_dot(cell, s, -1);
        }
    }
}

static void rebuild(void)
{
    int first = ics_jd(C.view_year, C.view_month, 1);
    int offset = (ics_jd_weekday(first) - C.store.week_start + 7) % 7;

    C.grid_start = first - offset;
    clear_events();
    for (guint i = 0; i < C.store.cals->len; i++)
    {
        const CalSource *src = C.store.cals->pdata[i];

        if (src->ics != NULL)
        {
            ics_expand(src->ics, C.tz, C.grid_start, C.grid_start + GRID_DAYS, (int)i, C.events);
        }
    }
    g_array_sort(C.events, event_cmp);
    for (guint e = 0; e < C.events->len; e++)
    {
        const IcsEvent *ev = &g_array_index(C.events, IcsEvent, e);
        int from = MAX(ev->jd_start, C.grid_start), to = MIN(ev->jd_end, C.grid_start + GRID_DAYS);

        for (int jd = from; jd < to; jd++)
        {
            g_array_append_val(C.day[jd - C.grid_start], e);
        }
    }
    render_grid();
    render_agenda();
    render_status();
}

static void select_day(int jd)
{
    int y, m, d;

    C.sel_jd = jd;
    ics_jd_ymd(jd, &y, &m, &d);
    C.view_year = y;
    C.view_month = m;
    rebuild();
}

static void shift_month(int delta)
{
    int idx = C.view_year * 12 + (C.view_month - 1) + delta;
    int y = idx / 12, m = idx % 12 + 1;
    int dim = g_date_get_days_in_month((GDateMonth)m, (GDateYear)y);
    int d;
    int sy, sm, sd;

    ics_jd_ymd(C.sel_jd, &sy, &sm, &sd);
    d = MIN(sd, dim);
    select_day(ics_jd(y, m, d));
}

/* ------------------------------------------------------- start page data */
/* The LibreWolf start page cannot read the iCal cache, so after every sync the
 * next days are written to ~/.config/macglass/startpage/events.js. The file is
 * only written when that folder exists (the page is installed). */
static void json_str(GString *out, const char *text)
{
    g_string_append_c(out, '"');
    for (const char *p = text != NULL ? text : ""; *p != '\0'; p++)
    {
        unsigned char ch = (unsigned char)*p;

        if (ch == '"' || ch == '\\')
        {
            g_string_append_c(out, '\\');
            g_string_append_c(out, (char)ch);
        }
        else if (ch < 0x20)
        {
            g_string_append_printf(out, "\\u%04x", ch);
        }
        else
        {
            g_string_append_c(out, (char)ch);
        }
    }
    g_string_append_c(out, '"');
}

static int day_key(int jd)
{
    int y, m, d;

    ics_jd_ymd(jd, &y, &m, &d);
    return y * 10000 + m * 100 + d;
}

static void write_startpage_snapshot(void)
{
    const char *base = g_getenv("MACGLASS_CONFIG");
    char *dir = base != NULL ? g_build_filename(base, "startpage", NULL)
                             : g_build_filename(g_get_user_config_dir(), "macglass", "startpage", NULL);

    if (!g_file_test(dir, G_FILE_TEST_IS_DIR))
    {
        g_free(dir);
        return;
    }

    int today = now_jd();
    gint64 updated = 0;
    GArray *evs = g_array_new(FALSE, TRUE, sizeof(IcsEvent));

    for (guint i = 0; i < C.store.cals->len; i++)
    {
        const CalSource *src = C.store.cals->pdata[i];

        updated = MAX(updated, src->last_ok);
        if (src->ics != NULL)
        {
            ics_expand(src->ics, C.tz, today, today + 8, (int)i, evs);
        }
    }
    g_array_sort(evs, event_cmp);

    GString *js = g_string_new(NULL);

    g_string_append_printf(js, "window.MG_EVENTS = {\"updated\":%" G_GINT64_FORMAT ",\"events\":[",
                           updated != 0 ? updated : g_get_real_time() / G_USEC_PER_SEC);
    for (guint e = 0; e < evs->len; e++)
    {
        const IcsEvent *ev = &g_array_index(evs, IcsEvent, e);
        const CalSource *src = C.store.cals->pdata[ev->cal];

        g_string_append(js, e > 0 ? ",\n{" : "\n{");
        g_string_append(js, "\"t\":");
        json_str(js, ev->summary);
        if (ev->location != NULL && ev->location[0] != '\0')
        {
            g_string_append(js, ",\"l\":");
            json_str(js, ev->location);
        }
        g_string_append_printf(js, ",\"c\":\"%s\"", store_color(src, ev->cal));
        if (ev->all_day)
        {
            g_string_append_printf(js, ",\"ad\":1,\"d0\":%d,\"d1\":%d,\"s\":0,\"e\":0",
                                   day_key(ev->jd_start), day_key(ev->jd_end - 1));
        }
        else
        {
            g_string_append_printf(js, ",\"s\":%" G_GINT64_FORMAT ",\"e\":%" G_GINT64_FORMAT,
                                   ev->start, ev->end);
        }
        g_string_append_c(js, '}');
    }
    g_string_append(js, "\n]};\n");

    char *path = g_build_filename(dir, "events.js", NULL);

    g_file_set_contents(path, js->str, (gssize)js->len, NULL);
    g_free(path);
    g_string_free(js, TRUE);
    for (guint e = 0; e < evs->len; e++)
    {
        ics_event_clear(&g_array_index(evs, IcsEvent, e));
    }
    g_array_free(evs, TRUE);
    g_free(dir);
}

/* ------------------------------------------------------------------- sync */
static void on_sync_done(CalSource *src, gboolean ok, gpointer user)
{
    write_startpage_snapshot();
    remind_dirty();
    if (C.visible)
    {
        rebuild();
    }
}

static void sync_all(void)
{
    for (guint i = 0; i < C.store.cals->len; i++)
    {
        store_sync(C.store.cals->pdata[i], on_sync_done, NULL);
    }
    render_status();
}

static gboolean refresh_tick(gpointer data)
{
    sync_all();
    return G_SOURCE_CONTINUE;
}

static gboolean status_tick(gpointer data)
{
    int today = now_jd();

    if (!C.visible && reload_conf_if_changed())
    {
        write_startpage_snapshot();
        sync_all();
    }

    if (today != C.today_jd)
    {
        C.today_jd = today;
        if (!C.visible)
        {
            return G_SOURCE_CONTINUE;
        }
        rebuild();
    }
    if (C.visible)
    {
        render_status();
    }
    return G_SOURCE_CONTINUE;
}

static void restart_refresh_timer(void)
{
    if (C.refresh != 0)
    {
        g_source_remove(C.refresh);
    }
    C.refresh = g_timeout_add_seconds((guint)C.store.refresh_minutes * 60, refresh_tick, NULL);
}

/* ----------------------------------------------------------------- window */
static void hide_cal(void)
{
    C.visible = FALSE;
    gtk_widget_set_visible(GTK_WIDGET(C.win), FALSE);
}

/* Re-read calendar.conf when it changed. Returns TRUE if it was reloaded. */
static gboolean reload_conf_if_changed(void)
{
    for (guint i = 0; i < C.store.cals->len; i++)
    {
        if (((CalSource *)C.store.cals->pdata[i])->syncing)
        {
            return FALSE;
        }
    }
    if (!store_conf_changed(&C.store))
    {
        return FALSE;
    }
    store_load(&C.store);
    apply_calendar_colors();
    restart_refresh_timer();
    remind_dirty();
    return TRUE;
}

static void show_cal(void)
{
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    gboolean stale = reload_conf_if_changed();

    C.visible = TRUE;
    C.today_jd = now_jd();
    select_day(C.today_jd);
    gtk_window_present(C.win);
    for (guint i = 0; i < C.store.cals->len; i++)
    {
        const CalSource *c = C.store.cals->pdata[i];

        stale = stale || c->last_ok == 0 || now - c->last_ok > 120;
    }
    if (stale)
    {
        sync_all();
    }
}

static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode,
                       GdkModifierType state, gpointer data)
{
    switch (keyval)
    {
    case GDK_KEY_Escape: hide_cal(); return TRUE;
    case GDK_KEY_Left:
    case GDK_KEY_h: select_day(C.sel_jd - 1); return TRUE;
    case GDK_KEY_Right:
    case GDK_KEY_l: select_day(C.sel_jd + 1); return TRUE;
    case GDK_KEY_Up:
    case GDK_KEY_k: select_day(C.sel_jd - 7); return TRUE;
    case GDK_KEY_Down:
    case GDK_KEY_j: select_day(C.sel_jd + 7); return TRUE;
    case GDK_KEY_Page_Up: shift_month(-1); return TRUE;
    case GDK_KEY_Page_Down: shift_month(1); return TRUE;
    case GDK_KEY_Home:
    case GDK_KEY_t: select_day(C.today_jd); return TRUE;
    case GDK_KEY_r: sync_all(); return TRUE;
    default: return FALSE;
    }
}

static void on_root_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    if (mg_point_outside(C.card, GTK_WIDGET(C.win), x, y))
    {
        hide_cal();
    }
}

static void on_cell_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    select_day(C.grid_start + GPOINTER_TO_INT(data));
}

static void on_prev(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    shift_month(-1);
}

static void on_next(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    shift_month(1);
}

static void on_today(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    select_day(C.today_jd);
}

static void on_status_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    sync_all();
}

static gboolean on_scroll(GtkEventControllerScroll *c, double dx, double dy, gpointer data)
{
    if (dy != 0.0)
    {
        shift_month(dy > 0 ? 1 : -1);
    }
    return TRUE;
}

static void click_connect(GtkWidget *w, GCallback cb, gpointer data)
{
    GtkGesture *g = gtk_gesture_click_new();

    g_signal_connect(g, "pressed", cb, data);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(g));
    gtk_widget_set_cursor_from_name(w, "pointer");
}

static GtkWidget *nav_button(const char *text, gboolean glyph, GCallback cb)
{
    GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *l = glyph ? mg_glyph(text, NULL) : gtk_label_new(text);

    gtk_widget_add_css_class(b, "nav");
    gtk_box_append(GTK_BOX(b), l);
    click_connect(b, cb, NULL);
    return b;
}

static void build_ui(void)
{
    mg_style_init("calendar.css");
    C.tz = g_time_zone_new_local();
    C.events = g_array_new(FALSE, TRUE, sizeof(IcsEvent));
    for (int i = 0; i < GRID_DAYS; i++)
    {
        C.day[i] = g_array_new(FALSE, FALSE, sizeof(guint));
    }
    store_load(&C.store);
    apply_calendar_colors();
    C.today_jd = now_jd();
    C.sel_jd = C.today_jd;
    {
        int y, m, d;

        ics_jd_ymd(C.sel_jd, &y, &m, &d);
        C.view_year = y;
        C.view_month = m;
    }

    C.win = mg_overlay_new(C.app, "macglass-calendar");
    C.card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(C.card, "cal");
    gtk_widget_set_halign(C.card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(C.card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(C.card, 44);
    gtk_widget_set_size_request(C.card, 340, -1);

    /* Header: month, previous, today, next. */
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);

    C.month_label = label_new("", "month");
    gtk_widget_set_hexpand(C.month_label, TRUE);
    gtk_box_append(GTK_BOX(head), C.month_label);
    gtk_box_append(GTK_BOX(head), nav_button(MG_G_CHEV_LEFT, TRUE, G_CALLBACK(on_prev)));
    gtk_box_append(GTK_BOX(head), nav_button("Today", FALSE, G_CALLBACK(on_today)));
    gtk_box_append(GTK_BOX(head), nav_button(MG_G_CHEV_RIGHT, TRUE, G_CALLBACK(on_next)));
    gtk_box_append(GTK_BOX(C.card), head);

    /* Grid: week number column, weekday row, six week rows. */
    GtkWidget *grid = gtk_grid_new();

    gtk_widget_add_css_class(grid, "grid");
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 2);
    {
        GtkWidget *wk = label_new("Wk", "wk");

        gtk_widget_set_size_request(wk, 26, -1);
        gtk_label_set_xalign(GTK_LABEL(wk), 0.5f);
        gtk_grid_attach(GTK_GRID(grid), wk, 0, 0, 1, 1);
    }
    for (int i = 0; i < 7; i++)
    {
        C.weekday[i] = label_new("", "wd");
        gtk_label_set_xalign(GTK_LABEL(C.weekday[i]), 0.5f);
        gtk_widget_set_size_request(C.weekday[i], 40, -1);
        gtk_grid_attach(GTK_GRID(grid), C.weekday[i], i + 1, 0, 1, 1);
    }
    for (int r = 0; r < 6; r++)
    {
        C.week[r] = label_new("", "wk");
        gtk_label_set_xalign(GTK_LABEL(C.week[r]), 0.5f);
        gtk_widget_set_valign(C.week[r], GTK_ALIGN_START);
        gtk_widget_set_margin_top(C.week[r], 8);
        gtk_grid_attach(GTK_GRID(grid), C.week[r], 0, r + 1, 1, 1);
    }
    for (int i = 0; i < GRID_DAYS; i++)
    {
        Cell *cell = &C.cells[i];
        GtkWidget *dots = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);

        cell->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_add_css_class(cell->box, "day");
        gtk_widget_set_size_request(cell->box, 40, 44);
        cell->num = gtk_label_new("");
        gtk_widget_add_css_class(cell->num, "num");
        gtk_widget_set_halign(cell->num, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(cell->box), cell->num);
        gtk_widget_set_halign(dots, GTK_ALIGN_CENTER);
        gtk_widget_set_size_request(dots, -1, 6);
        for (int s = 0; s < 3; s++)
        {
            cell->dots[s] = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            gtk_widget_add_css_class(cell->dots[s], "dot");
            gtk_widget_set_visible(cell->dots[s], FALSE);
            gtk_box_append(GTK_BOX(dots), cell->dots[s]);
        }
        gtk_box_append(GTK_BOX(cell->box), dots);
        click_connect(cell->box, G_CALLBACK(on_cell_click), GINT_TO_POINTER(i));
        gtk_grid_attach(GTK_GRID(grid), cell->box, i % 7 + 1, i / 7 + 1, 1, 1);
    }
    gtk_box_append(GTK_BOX(C.card), grid);

    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);

    gtk_widget_add_css_class(sep, "sep");
    gtk_box_append(GTK_BOX(C.card), sep);

    C.agenda_title = label_new("", "agenda-title");
    gtk_box_append(GTK_BOX(C.card), C.agenda_title);

    C.agenda_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll = gtk_scrolled_window_new();

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 210);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), C.agenda_list);
    gtk_widget_add_css_class(scroll, "agenda");
    gtk_box_append(GTK_BOX(C.card), scroll);

    C.status = label_new("", "status");
    click_connect(C.status, G_CALLBACK(on_status_click), NULL);
    gtk_box_append(GTK_BOX(C.card), C.status);

    gtk_window_set_child(C.win, C.card);

    GtkEventController *keys = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(GTK_WIDGET(C.win), keys);

    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "pressed", G_CALLBACK(on_root_click), NULL);
    gtk_widget_add_controller(GTK_WIDGET(C.win), GTK_EVENT_CONTROLLER(click));

    GtkEventController *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);

    g_signal_connect(wheel, "scroll", G_CALLBACK(on_scroll), NULL);
    gtk_widget_add_controller(C.card, wheel);

    write_startpage_snapshot();
    rebuild();
    restart_refresh_timer();
    remind_start(&C.store, C.tz);
    C.tick = g_timeout_add_seconds(30, status_tick, NULL);
    /* Refresh the saved copies in the background right away. */
    sync_all();
}

/* ------------------------------------------------------------ application */
static void on_startup(GApplication *app, gpointer data)
{
    C.app = GTK_APPLICATION(app);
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
    else if (g_strcmp0(cmd, "sync") == 0)
    {
        sync_all();
    }
    else if (C.visible)
    {
        hide_cal();
    }
    else
    {
        show_cal();
    }
    g_strfreev(argv);
    return 0;
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);

    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);
    return status;
}
