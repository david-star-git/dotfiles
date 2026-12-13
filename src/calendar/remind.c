/* remind.c : see remind.h
 *
 * Every 20 seconds the next three days of events are checked against the
 * reminder list (minutes before the start). A reminder that was already
 * shown is remembered in ~/.cache/macglass/calendar/reminded so a restart
 * never repeats it. Notifications go through notify-send, so mako decides
 * about do-not-disturb. All-day events never remind. */
#include "remind.h"

#include <glib/gstdio.h>
#include <string.h>

#include "../common/mg.h"
#include "ics.h"

#define TICK_SECONDS 20
#define LOOKAHEAD_DAYS 3
#define KEEP_SECONDS (2 * 86400)
#define LATE_SECONDS 120 /* "at start" reminders still fire this long after */

static struct
{
    CalStore *store;
    GTimeZone *tz;
    GHashTable *done; /* key -> GINT_TO_POINTER-free: value is the start time */
    char *path;
    gboolean dirty;
    gboolean saved_dirty;
    int built_jd;
    GArray *events;
    guint timer;
} R;

static void load_done(void)
{
    gchar *text = NULL;

    if (!g_file_get_contents(R.path, &text, NULL, NULL))
    {
        return;
    }
    char **lines = g_strsplit(text, "\n", -1);

    for (int i = 0; lines[i] != NULL; i++)
    {
        char *sp = strchr(lines[i], ' ');

        if (sp != NULL && sp > lines[i])
        {
            gint64 *start = g_new(gint64, 1);

            *start = g_ascii_strtoll(sp + 1, NULL, 10);
            *sp = '\0';
            g_hash_table_replace(R.done, g_strdup(lines[i]), start);
        }
    }
    g_strfreev(lines);
    g_free(text);
}

static void save_done(gint64 now)
{
    GString *out = g_string_new(NULL);
    GHashTableIter it;
    gpointer k, v;

    g_hash_table_iter_init(&it, R.done);
    while (g_hash_table_iter_next(&it, &k, &v))
    {
        if (*(gint64 *)v < now - KEEP_SECONDS)
        {
            g_hash_table_iter_remove(&it);
            continue;
        }
        g_string_append_printf(out, "%s %" G_GINT64_FORMAT "\n", (const char *)k, *(gint64 *)v);
    }
    g_file_set_contents(R.path, out->str, (gssize)out->len, NULL);
    g_string_free(out, TRUE);
    R.saved_dirty = FALSE;
}

static void clear_events(void)
{
    for (guint i = 0; i < R.events->len; i++)
    {
        ics_event_clear(&g_array_index(R.events, IcsEvent, i));
    }
    g_array_set_size(R.events, 0);
}

static void rebuild_events(int today)
{
    clear_events();
    for (guint i = 0; i < R.store->cals->len; i++)
    {
        const CalSource *src = R.store->cals->pdata[i];

        if (src->ics != NULL)
        {
            ics_expand(src->ics, R.tz, today, today + LOOKAHEAD_DAYS, (int)i, R.events);
        }
    }
    R.built_jd = today;
    R.dirty = FALSE;
}

static char *fmt_unix(gint64 t, const char *format)
{
    GDateTime *utc = g_date_time_new_from_unix_utc(t);
    GDateTime *loc = g_date_time_to_timezone(utc, R.tz);
    char *s = g_date_time_format(loc, format);

    g_date_time_unref(utc);
    g_date_time_unref(loc);
    return s;
}

static char *lead_text(gint64 until)
{
    if (until <= 30)
    {
        return g_strdup("Starting now");
    }
    int mins = (int)((until + 30) / 60);

    if (mins < 60)
    {
        return g_strdup_printf("In %d min", mins);
    }
    if (mins % 60 == 0)
    {
        return g_strdup_printf("In %d h", mins / 60);
    }
    return g_strdup_printf("In %d h %d min", mins / 60, mins % 60);
}

static void notify(const IcsEvent *ev, const CalSource *src, gint64 now)
{
    char *lead = lead_text(ev->start - now);
    char *from = fmt_unix(ev->start, "%H:%M");
    char *to = fmt_unix(ev->end, "%H:%M");
    GString *body = g_string_new(NULL);
    char *esc;

    g_string_append_printf(body, "%s, %s", lead, from);
    if (ev->end > ev->start)
    {
        g_string_append_printf(body, " - %s", to);
    }
    if (ev->location != NULL && ev->location[0] != '\0')
    {
        esc = g_markup_escape_text(ev->location, -1);
        g_string_append_printf(body, "\n%s", esc);
        g_free(esc);
    }
    if (src != NULL && src->name != NULL)
    {
        esc = g_markup_escape_text(src->name, -1);
        g_string_append_printf(body, "\n%s", esc);
        g_free(esc);
    }
    esc = g_markup_escape_text(ev->summary != NULL && ev->summary[0] != '\0' ? ev->summary
                                                                              : "(no title)",
                               -1);
    mg_spawn("notify-send", "-a", "Calendar", "-i", "x-office-calendar", "-c", "calendar", "--",
             esc, body->str, NULL);
    g_free(esc);
    g_string_free(body, TRUE);
    g_free(lead);
    g_free(from);
    g_free(to);
}

static char *make_key(const CalSource *src, const IcsEvent *ev, int minutes)
{
    char *raw = g_strdup_printf("%s\n%s\n%" G_GINT64_FORMAT "\n%d", src->id,
                                ev->summary != NULL ? ev->summary : "", ev->start, minutes);
    char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, raw, -1);

    sum[20] = '\0';
    g_free(raw);
    return sum;
}

static gboolean tick(gpointer data)
{
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    int today = ics_jd_of_unix(now, R.tz);

    if (R.dirty || today != R.built_jd)
    {
        rebuild_events(today);
    }
    for (guint i = 0; i < R.events->len; i++)
    {
        const IcsEvent *ev = &g_array_index(R.events, IcsEvent, i);

        if (ev->all_day || ev->start < now - LATE_SECONDS)
        {
            continue;
        }
        const CalSource *src = R.store->cals->pdata[ev->cal];
        int n = 0;
        const int *mins = store_reminders(R.store, src, &n);
        int best = -1;

        /* Several thresholds can be due at once (laptop was asleep): show
         * only the one closest to the start and mark the others as done. */
        for (int k = 0; k < n; k++)
        {
            gint64 fire = ev->start - (gint64)mins[k] * 60;
            gboolean due = now >= fire && (ev->start > now || (mins[k] == 0 && now <= ev->start + LATE_SECONDS));

            if (!due)
            {
                continue;
            }
            char *key = make_key(src, ev, mins[k]);

            if (!g_hash_table_contains(R.done, key))
            {
                gint64 *st = g_new(gint64, 1);

                *st = ev->start;
                g_hash_table_replace(R.done, key, st);
                R.saved_dirty = TRUE;
                if (best < 0 || mins[k] < best)
                {
                    best = mins[k];
                }
            }
            else
            {
                g_free(key);
            }
        }
        if (best >= 0)
        {
            notify(ev, src, now);
        }
    }
    if (R.saved_dirty)
    {
        save_done(now);
    }
    return G_SOURCE_CONTINUE;
}

void remind_dirty(void)
{
    R.dirty = TRUE;
}

void remind_start(CalStore *store, GTimeZone *tz)
{
    if (R.timer != 0)
    {
        return;
    }
    R.store = store;
    R.tz = tz;
    R.events = g_array_new(FALSE, TRUE, sizeof(IcsEvent));
    R.done = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    R.path = g_build_filename(g_get_user_cache_dir(), "macglass", "calendar", "reminded", NULL);
    R.dirty = TRUE;
    load_done();
    R.timer = g_timeout_add_seconds(TICK_SECONDS, tick, NULL);
    tick(NULL);
}
