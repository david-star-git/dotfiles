/* store.h : calendar sources (calendar.conf), the on-disk cache and syncing. */
#ifndef CAL_STORE_H
#define CAL_STORE_H

#include <glib.h>

#include "ics.h"

#define REMIND_MAX 4

typedef struct
{
    char *id;         /* config group name */
    char *name;       /* shown name */
    char *url;        /* secret iCal address, never logged */
    char *color;      /* #rrggbb */
    IcsCal *ics;      /* parsed cache, NULL until a copy exists */
    char *cache_path;
    char *curl_cfg;   /* 0600 file holding the url, keeps it off the process list */
    char *tmp_path;
    gboolean syncing;
    int n_remind;     /* -1 = use the [general] list, else own list (0 = none) */
    int remind[REMIND_MAX];
    gint64 last_ok;   /* unix time of the cached copy, 0 = none */
    char *error;      /* last failure, NULL when fine */
} CalSource;

typedef struct
{
    GPtrArray *cals;  /* CalSource */
    int week_start;   /* 1 = Monday, 7 = Sunday */
    int refresh_minutes;
    int n_remind;     /* default reminder list, minutes before the start */
    int remind[REMIND_MAX];
    char *conf_path;
    gint64 conf_mtime;
} CalStore;

typedef void (*StoreDone)(CalSource *src, gboolean ok, gpointer user);

/* Reads the config and loads every cached copy. Safe to call again. */
void store_load(CalStore *s);

/* TRUE when calendar.conf changed on disk since store_load. */
gboolean store_conf_changed(const CalStore *s);

/* Fetch one source in the background. done runs on the main loop. */
void store_sync(CalSource *src, StoreDone done, gpointer user);

void store_clear(CalStore *s);

/* Reminder minutes for one source (its own list or the default). */
const int *store_reminders(const CalStore *s, const CalSource *src, int *n);

/* Calendar color used by CSS: explicit color or a palette entry by index. */
const char *store_color(const CalSource *src, int index);

#endif
