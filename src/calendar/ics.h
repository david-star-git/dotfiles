/* ics.h : small iCalendar reader with recurrence expansion.
 *
 * Plain GLib, no GTK, so it can be tested on its own (see ics_test.c).
 * Handles what Google Calendar feeds contain: all-day and timed events,
 * TZID zones, RRULE (DAILY, WEEKLY, MONTHLY, YEARLY with INTERVAL, COUNT,
 * UNTIL, BYDAY with ordinals, BYMONTHDAY, BYMONTH, BYSETPOS, WKST), EXDATE,
 * changed or cancelled single instances (RECURRENCE-ID) and DURATION.
 *
 * Days are Julian day numbers as GDate counts them (1 = 0001-01-01).
 */
#ifndef MG_ICS_H
#define MG_ICS_H

#include <glib.h>

typedef struct IcsCal IcsCal;

typedef struct
{
    char *summary;
    char *location;
    int cal;            /* index passed to ics_expand */
    gboolean all_day;
    gint64 start;       /* unix seconds, timed events only */
    gint64 end;         /* unix seconds, timed events only */
    int jd_start;       /* first local day the event touches */
    int jd_end;         /* one past the last local day */
} IcsEvent;

/* Parse text. Never returns NULL; a broken feed just has no events. */
IcsCal *ics_parse(const char *text);
void ics_cal_free(IcsCal *cal);

/* X-WR-CALNAME of the feed, or NULL. */
const char *ics_cal_name(const IcsCal *cal);
guint ics_cal_event_count(const IcsCal *cal);

/* Append every instance touching local days [jd_from, jd_to) to out (a GArray
 * of IcsEvent). tz is the zone the user lives in. */
void ics_expand(const IcsCal *cal, GTimeZone *tz, int jd_from, int jd_to, int cal_index,
                GArray *out);

void ics_event_clear(IcsEvent *ev);

/* Day number helpers. */
int ics_jd(int year, int month, int day);
void ics_jd_ymd(int jd, int *year, int *month, int *day);
int ics_jd_weekday(int jd); /* 1 = Monday ... 7 = Sunday */
int ics_jd_of_unix(gint64 unix_time, GTimeZone *tz);

#endif
