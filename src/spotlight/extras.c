/* extras.c : see extras.h */
#include "extras.h"

#include <glib/gstdio.h>
#include <string.h>
#include <time.h>

#include "../common/mg.h"
#include "convert.h"

#define RATES_URL "https://open.er-api.com/v6/latest/USD"
#define RATES_MAX_AGE (24 * 3600)
#define RATES_RETRY (10 * 60)

typedef struct
{
    char *keyword;
    char *name;
    char *url; /* contains %s */
} Engine;

static const ExAction ACTIONS[] = {
    { "Lock screen", "lock|lock screen", MG_G_LOCK, "pidof hyprlock >/dev/null || hyprlock", FALSE },
    { "Sleep", "sleep|suspend", MG_G_SLEEP, "systemctl suspend", FALSE },
    { "Log out", "log out|logout|sign out", MG_G_LOGOUT,
      "loginctl terminate-session \"${XDG_SESSION_ID:-self}\"", TRUE },
    { "Restart", "restart|reboot", MG_G_RESTART, "systemctl reboot", TRUE },
    { "Shut down", "shut down|shutdown|power off|poweroff", MG_G_POWER, "systemctl poweroff", TRUE },
    { "Power menu", "power menu|power", MG_G_POWER, "bash \"$HOME/.config/rofi/scripts/powermenu.sh\"",
      FALSE },
    { "Toggle Do Not Disturb", "dnd|do not disturb|focus|notifications", MG_G_DND,
      "\"$HOME/.config/eww/scripts/act.sh\" dnd", FALSE },
    { "Toggle Night Light", "night light|nightlight|night", MG_G_NIGHT,
      "\"$HOME/.config/eww/scripts/act.sh\" night", FALSE },
};

static struct
{
    gboolean loaded;
    gboolean currency;
    GPtrArray *engines; /* Engine */
    char *fallback;     /* keyword, NULL = off */
    char *rates_path;
    gint64 fetched_at;
    gint64 last_try;
    gboolean fetching;
    void (*changed)(void);
} E;

static void engine_free(gpointer data)
{
    Engine *e = data;

    g_free(e->keyword);
    g_free(e->name);
    g_free(e->url);
    g_free(e);
}

static void engine_set(const char *keyword, const char *name, const char *url)
{
    if (strstr(url, "%s") == NULL)
    {
        return;
    }
    for (guint i = 0; i < E.engines->len; i++)
    {
        Engine *e = g_ptr_array_index(E.engines, i);

        if (strcmp(e->keyword, keyword) == 0)
        {
            g_free(e->name);
            g_free(e->url);
            e->name = g_strdup(name);
            e->url = g_strdup(url);
            return;
        }
    }
    Engine *e = g_new0(Engine, 1);

    e->keyword = g_strdup(keyword);
    e->name = g_strdup(name);
    e->url = g_strdup(url);
    g_ptr_array_add(E.engines, e);
}

static const Engine *engine_find(const char *keyword)
{
    for (guint i = 0; i < E.engines->len; i++)
    {
        Engine *e = g_ptr_array_index(E.engines, i);

        if (strcmp(e->keyword, keyword) == 0)
        {
            return e;
        }
    }
    return NULL;
}

static char *engine_url(const Engine *e, const char *query)
{
    char *esc = g_uri_escape_string(query, NULL, FALSE);
    char **parts = g_strsplit(e->url, "%s", 2);
    char *url = g_strconcat(parts[0], esc, parts[1] != NULL ? parts[1] : "", NULL);

    g_strfreev(parts);
    g_free(esc);
    return url;
}

/* ----------------------------------------------------------------- config */
static char *conf_path(void)
{
    const char *dir = g_getenv("MACGLASS_CONFIG");

    if (dir != NULL && dir[0] != '\0')
    {
        return g_build_filename(dir, "spotlight.conf", NULL);
    }
    return g_build_filename(g_get_user_config_dir(), "macglass", "spotlight.conf", NULL);
}

static void rates_load_cache(void)
{
    char *text = NULL;
    GStatBuf st;

    if (!g_file_get_contents(E.rates_path, &text, NULL, NULL))
    {
        return;
    }
    gint64 stamp = 0;
    GHashTable *t = mg_rates_parse(text, &stamp);

    if (t != NULL)
    {
        mg_rates_set(t, stamp);
        g_hash_table_unref(t);
        E.fetched_at = g_stat(E.rates_path, &st) == 0 ? st.st_mtime : 0;
    }
    g_free(text);
}

void ex_init(void)
{
    if (E.loaded)
    {
        return;
    }
    E.loaded = TRUE;
    E.currency = TRUE;
    E.engines = g_ptr_array_new_with_free_func(engine_free);
    engine_set("g", "Google", "https://www.google.com/search?q=%s");
    engine_set("ddg", "DuckDuckGo", "https://duckduckgo.com/?q=%s");
    engine_set("yt", "YouTube", "https://www.youtube.com/results?search_query=%s");
    engine_set("w", "Wikipedia", "https://en.wikipedia.org/w/index.php?search=%s");
    engine_set("aw", "Arch Wiki", "https://wiki.archlinux.org/index.php?search=%s");
    engine_set("gh", "GitHub", "https://github.com/search?q=%s");
    engine_set("maps", "Google Maps", "https://www.google.com/maps/search/%s");
    E.fallback = g_strdup("ddg");

    char *path = conf_path();
    GKeyFile *kf = g_key_file_new();

    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
    {
        GError *err = NULL;
        gboolean cur = g_key_file_get_boolean(kf, "general", "currency", &err);

        if (err == NULL)
        {
            E.currency = cur;
        }
        g_clear_error(&err);

        char *fb = g_key_file_get_string(kf, "general", "web_fallback", NULL);

        if (fb != NULL)
        {
            g_strstrip(fb);
            g_free(E.fallback);
            E.fallback = (fb[0] == '\0' || g_ascii_strcasecmp(fb, "off") == 0 ||
                          g_ascii_strcasecmp(fb, "false") == 0 || g_ascii_strcasecmp(fb, "none") == 0)
                             ? NULL
                             : g_ascii_strdown(fb, -1);
            g_free(fb);
        }
        gsize n = 0;
        char **keys = g_key_file_get_keys(kf, "web", &n, NULL);

        for (gsize i = 0; keys != NULL && i < n; i++)
        {
            char *val = g_key_file_get_string(kf, "web", keys[i], NULL);
            char *kw = g_ascii_strdown(keys[i], -1);

            if (val != NULL && kw[0] != '\0')
            {
                /* "Name|https://host/?q=%s" or just the address */
                char *bar = strchr(val, '|');
                const char *name = bar != NULL ? val : kw;
                const char *url = bar != NULL ? bar + 1 : val;

                if (bar != NULL)
                {
                    *bar = '\0';
                }
                engine_set(kw, name, g_strstrip((char *)url));
            }
            g_free(kw);
            g_free(val);
        }
        g_strfreev(keys);
    }
    g_key_file_free(kf);
    g_free(path);

    if (E.fallback != NULL && engine_find(E.fallback) == NULL)
    {
        g_free(E.fallback);
        E.fallback = NULL;
    }
    E.rates_path = g_build_filename(g_get_user_cache_dir(), "macglass", "spotlight-rates.json", NULL);
    if (E.currency)
    {
        rates_load_cache();
    }
}

/* ------------------------------------------------------------------ rates */
static void rates_done(gboolean ok, const char *out, gpointer user)
{
    (void)user;
    E.fetching = FALSE;
    if (!ok)
    {
        return;
    }
    gint64 stamp = 0;
    GHashTable *t = mg_rates_parse(out, &stamp);

    if (t == NULL)
    {
        return;
    }
    mg_rates_set(t, stamp);
    g_hash_table_unref(t);
    E.fetched_at = g_get_real_time() / G_USEC_PER_SEC;

    char *dir = g_path_get_dirname(E.rates_path);

    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(E.rates_path, out, -1, NULL);
    g_free(dir);
    if (E.changed != NULL)
    {
        E.changed();
    }
}

void ex_rates_refresh(void (*changed)(void))
{
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;

    E.changed = changed;
    if (!E.currency || E.fetching || now - E.fetched_at < RATES_MAX_AGE ||
        now - E.last_try < RATES_RETRY)
    {
        return;
    }
    E.fetching = TRUE;
    E.last_try = now;
    mg_run(rates_done, NULL, "curl", "-fsS", "--max-time", "12", "--proto", "=https", RATES_URL,
           NULL);
}

char *ex_rates_hint(void)
{
    gint64 stamp = mg_rates_stamp();

    if (stamp == 0)
    {
        return g_strdup("Return to copy");
    }
    GDateTime *dt = g_date_time_new_from_unix_local(stamp);
    char *day = g_date_time_format(dt, "%b %-d");
    char *hint = g_strdup_printf("Rates of %s", day);

    g_date_time_unref(dt);
    g_free(day);
    return hint;
}

/* -------------------------------------------------------------------- web */
gboolean ex_web_keyword(const char *q, char **title, char **hint, char **url)
{
    const char *sp = strchr(q, ' ');

    if (sp == NULL || sp == q)
    {
        return FALSE;
    }
    char *kw = g_ascii_strdown(q, (gssize)(sp - q));
    const Engine *e = engine_find(kw);
    const char *rest = sp;

    g_free(kw);
    while (*rest == ' ')
    {
        rest++;
    }
    if (e == NULL || *rest == '\0')
    {
        return FALSE;
    }
    *title = g_strdup_printf("Search %s for \"%s\"", e->name, rest);
    *hint = g_strdup(e->keyword);
    *url = engine_url(e, rest);
    return TRUE;
}

gboolean ex_web_fallback(const char *q, char **title, char **hint, char **url)
{
    if (E.fallback == NULL || strlen(q) < 2)
    {
        return FALSE;
    }
    const Engine *e = engine_find(E.fallback);

    if (e == NULL)
    {
        return FALSE;
    }
    *title = g_strdup_printf("Search the web for \"%s\"", q);
    *hint = g_strdup(e->name);
    *url = engine_url(e, q);
    return TRUE;
}

gboolean ex_web_address(const char *q, char **title, char **url)
{
    if (strchr(q, ' ') != NULL)
    {
        return FALSE;
    }
    if (g_str_has_prefix(q, "http://") || g_str_has_prefix(q, "https://"))
    {
        *url = g_strdup(q);
    }
    else if (g_str_has_prefix(q, "www.") && strlen(q) > 6)
    {
        *url = g_strconcat("https://", q, NULL);
    }
    else
    {
        return FALSE;
    }
    *title = g_strdup_printf("Open %s", q);
    return TRUE;
}

/* ---------------------------------------------------------------- actions */
guint ex_action_count(void)
{
    return G_N_ELEMENTS(ACTIONS);
}

const ExAction *ex_action(guint i)
{
    return &ACTIONS[i];
}

gboolean ex_action_match(guint i, const char *q)
{
    if (strlen(q) < 3)
    {
        return FALSE;
    }
    char **phrases = g_strsplit(ACTIONS[i].keywords, "|", -1);
    gboolean hit = FALSE;

    for (int k = 0; phrases[k] != NULL && !hit; k++)
    {
        hit = g_str_has_prefix(phrases[k], q);
    }
    g_strfreev(phrases);
    return hit;
}
