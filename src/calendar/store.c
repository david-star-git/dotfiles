/* store.c : see store.h */
#include "store.h"

#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/mg.h"

static const char *palette[] = {
    "#039be5", "#33b679", "#f4511e", "#8e24aa", "#f6bf26",
    "#e67c73", "#3f51b5", "#0b8043", "#d50000", "#7986cb",
};

/* Google's own names for calendar colors, for readability in the config. */
static const struct
{
    const char *name;
    const char *hex;
} named[] = {
    { "tomato", "#d50000" },   { "flamingo", "#e67c73" }, { "tangerine", "#f4511e" },
    { "banana", "#f6bf26" },   { "sage", "#33b679" },     { "basil", "#0b8043" },
    { "peacock", "#039be5" },  { "blueberry", "#3f51b5" }, { "lavender", "#7986cb" },
    { "grape", "#8e24aa" },    { "graphite", "#616161" },
};

static char *conf_path(void)
{
    const char *dir = g_getenv("MACGLASS_CONFIG");

    if (dir != NULL && dir[0] != '\0')
    {
        return g_build_filename(dir, "calendar.conf", NULL);
    }
    return g_build_filename(g_get_user_config_dir(), "macglass", "calendar.conf", NULL);
}

static char *cache_dir(void)
{
    char *dir = g_build_filename(g_get_user_cache_dir(), "macglass", "calendar", NULL);

    g_mkdir_with_parents(dir, 0700);
    return dir;
}

static char *normalize_color(const char *value, int index)
{
    if (value != NULL)
    {
        char *v = g_strstrip(g_strdup(value));

        for (guint i = 0; i < G_N_ELEMENTS(named); i++)
        {
            if (g_ascii_strcasecmp(v, named[i].name) == 0)
            {
                g_free(v);
                return g_strdup(named[i].hex);
            }
        }
        if (v[0] == '#' && (strlen(v) == 7 || strlen(v) == 4))
        {
            return v;
        }
        g_free(v);
    }
    return g_strdup(palette[index % (int)G_N_ELEMENTS(palette)]);
}

static void source_free(gpointer data)
{
    CalSource *c = data;

    g_free(c->id);
    g_free(c->name);
    g_free(c->url);
    g_free(c->color);
    g_free(c->cache_path);
    g_free(c->curl_cfg);
    g_free(c->tmp_path);
    g_free(c->error);
    ics_cal_free(c->ics);
    g_free(c);
}

static void load_cache(CalSource *c)
{
    gchar *text = NULL;
    GStatBuf st;

    if (g_file_get_contents(c->cache_path, &text, NULL, NULL))
    {
        IcsCal *fresh = ics_parse(text);

        ics_cal_free(c->ics);
        c->ics = fresh;
        if (g_stat(c->cache_path, &st) == 0)
        {
            c->last_ok = st.st_mtime;
        }
        if (ics_cal_name(fresh) != NULL && c->name == NULL)
        {
            c->name = g_strdup(ics_cal_name(fresh));
        }
        g_free(text);
    }
}

/* "10, 5, 0" -> out. "none"/"off"/"" -> 0 entries. Returns the count, or -1
 * when the text holds nothing usable. Values are minutes 0..1440. */
static int parse_minutes(const char *text, int *out)
{
    int n = 0;

    if (text == NULL)
    {
        return -1;
    }
    char **parts = g_strsplit_set(text, ", ;", -1);
    gboolean off = FALSE;

    for (int i = 0; parts[i] != NULL; i++)
    {
        const char *p = parts[i];

        if (p[0] == '\0')
        {
            continue;
        }
        if (g_ascii_strcasecmp(p, "none") == 0 || g_ascii_strcasecmp(p, "off") == 0)
        {
            off = TRUE;
            continue;
        }
        char *end = NULL;
        gint64 v = g_ascii_strtoll(p, &end, 10);

        if (*end != '\0' || v < 0 || v > 1440)
        {
            continue;
        }
        gboolean dup = FALSE;

        for (int k = 0; k < n; k++)
        {
            dup = dup || out[k] == (int)v;
        }
        if (!dup && n < REMIND_MAX)
        {
            out[n++] = (int)v;
        }
    }
    g_strfreev(parts);
    return n > 0 ? n : (off ? 0 : -1);
}

const int *store_reminders(const CalStore *s, const CalSource *src, int *n)
{
    if (src != NULL && src->n_remind >= 0)
    {
        *n = src->n_remind;
        return src->remind;
    }
    *n = s->n_remind;
    return s->remind;
}

void store_clear(CalStore *s)
{
    if (s->cals != NULL)
    {
        g_ptr_array_free(s->cals, TRUE);
        s->cals = NULL;
    }
    g_free(s->conf_path);
    s->conf_path = NULL;
}

void store_load(CalStore *s)
{
    GKeyFile *kf = g_key_file_new();
    char *dir = cache_dir();
    GStatBuf st;

    store_clear(s);
    s->cals = g_ptr_array_new_with_free_func(source_free);
    s->week_start = 1;
    s->refresh_minutes = 15;
    s->n_remind = 1;
    s->remind[0] = 10;
    s->conf_path = conf_path();
    s->conf_mtime = g_stat(s->conf_path, &st) == 0 ? st.st_mtime : 0;

    if (g_key_file_load_from_file(kf, s->conf_path, G_KEY_FILE_NONE, NULL))
    {
        gsize n = 0;
        char **groups = g_key_file_get_groups(kf, &n);
        int index = 0;

        for (gsize i = 0; i < n; i++)
        {
            const char *g = groups[i];

            if (g_strcmp0(g, "general") == 0)
            {
                char *ws = g_key_file_get_string(kf, g, "week_start", NULL);

                if (ws != NULL && g_ascii_strncasecmp(ws, "sun", 3) == 0)
                {
                    s->week_start = 7;
                }
                g_free(ws);
                int rm = g_key_file_get_integer(kf, g, "refresh_minutes", NULL);

                if (rm >= 1)
                {
                    s->refresh_minutes = rm;
                }
                char *rl = g_key_file_get_string(kf, g, "reminders", NULL);
                int tmp[REMIND_MAX];
                int cnt = parse_minutes(rl, tmp);

                if (cnt >= 0)
                {
                    s->n_remind = cnt;
                    memcpy(s->remind, tmp, sizeof tmp);
                }
                g_free(rl);
                continue;
            }
            char *url = g_key_file_get_string(kf, g, "url", NULL);

            if (url == NULL || url[0] == '\0')
            {
                g_free(url);
                continue;
            }
            g_strstrip(url);
            if (g_str_has_prefix(url, "webcal://"))
            {
                char *fixed = g_strconcat("https://", url + 9, NULL);

                g_free(url);
                url = fixed;
            }
            CalSource *c = g_new0(CalSource, 1);
            char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, g, -1);

            c->id = g_strdup(g);
            c->url = url;
            c->name = g_key_file_get_string(kf, g, "name", NULL);
            if (c->name == NULL)
            {
                c->name = g_strdup(g);
            }
            c->n_remind = -1;
            {
                char *rl = g_key_file_get_string(kf, g, "reminders", NULL);
                int cnt = parse_minutes(rl, c->remind);

                if (cnt >= 0)
                {
                    c->n_remind = cnt;
                }
                g_free(rl);
                if (g_key_file_has_key(kf, g, "notify", NULL) &&
                    !g_key_file_get_boolean(kf, g, "notify", NULL))
                {
                    c->n_remind = 0;
                }
            }
            c->color = normalize_color(g_key_file_get_string(kf, g, "color", NULL), index);
            hash[12] = '\0';
            c->cache_path = g_strdup_printf("%s/%s.ics", dir, hash);
            c->tmp_path = g_strdup_printf("%s/%s.part", dir, hash);
            c->curl_cfg = g_strdup_printf("%s/%s.curl", dir, hash);
            g_free(hash);
            load_cache(c);
            g_ptr_array_add(s->cals, c);
            index++;
        }
        g_strfreev(groups);
    }
    g_key_file_free(kf);
    g_free(dir);
}

gboolean store_conf_changed(const CalStore *s)
{
    GStatBuf st;
    gint64 now = g_stat(s->conf_path, &st) == 0 ? st.st_mtime : 0;

    return now != s->conf_mtime;
}

const char *store_color(const CalSource *src, int index)
{
    return src != NULL && src->color != NULL ? src->color
                                             : palette[index % (int)G_N_ELEMENTS(palette)];
}

/* ------------------------------------------------------------------- sync */
typedef struct
{
    CalSource *src;
    StoreDone done;
    gpointer user;
} SyncCtx;

static gboolean write_private(const char *path, const char *data)
{
    int fd = g_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0)
    {
        return FALSE;
    }
    gsize len = strlen(data);
    gboolean ok = write(fd, data, len) == (gssize)len;

    close(fd);
    return ok;
}

static char *first_line_without_url(const char *out)
{
    char *copy = g_strdup(out != NULL ? out : "");
    char *nl = strchr(copy, '\n');

    if (nl != NULL)
    {
        *nl = '\0';
    }
    /* curl can echo the address; never show or keep it. */
    char *http = strstr(copy, "http");

    if (http != NULL)
    {
        *http = '\0';
    }
    g_strstrip(copy);
    if (copy[0] == '\0')
    {
        g_free(copy);
        return g_strdup("download failed");
    }
    return copy;
}

static void sync_finished(gboolean ok, const char *out, gpointer user)
{
    SyncCtx *ctx = user;
    CalSource *c = ctx->src;
    gchar *text = NULL;

    c->syncing = FALSE;
    g_unlink(c->curl_cfg); /* it holds the secret address */
    g_free(c->error);
    c->error = NULL;
    if (ok && g_file_get_contents(c->tmp_path, &text, NULL, NULL) &&
        g_str_has_prefix(text, "BEGIN:VCALENDAR"))
    {
        g_rename(c->tmp_path, c->cache_path);
        load_cache(c);
        c->last_ok = g_get_real_time() / G_USEC_PER_SEC;
    }
    else
    {
        c->error = (ok && text != NULL) ? g_strdup("not a calendar feed")
                                        : first_line_without_url(out);
        ok = FALSE;
        g_unlink(c->tmp_path);
    }
    g_free(text);
    if (ctx->done != NULL)
    {
        ctx->done(c, ok, ctx->user);
    }
    g_free(ctx);
}

void store_sync(CalSource *c, StoreDone done, gpointer user)
{
    if (c->syncing)
    {
        return;
    }
    c->syncing = TRUE;

    char *escaped = g_strescape(c->url, NULL);
    char *cfg = g_strdup_printf("url = \"%s\"\n", escaped);
    SyncCtx *ctx = g_new0(SyncCtx, 1);

    ctx->src = c;
    ctx->done = done;
    ctx->user = user;
    if (!write_private(c->curl_cfg, cfg))
    {
        g_free(escaped);
        g_free(cfg);
        c->syncing = FALSE;
        g_free(c->error);
        c->error = g_strdup("cannot write cache");
        g_free(ctx);
        return;
    }
    g_free(escaped);
    g_free(cfg);

    const char *argv[] = { "curl", "-sS", "-f", "-L", "--max-time", "25", "--config", c->curl_cfg,
                           "-o", c->tmp_path, NULL };

    mg_run_argv(argv, sync_finished, ctx);
}
