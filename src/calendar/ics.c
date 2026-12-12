/* ics.c : see ics.h */
#include "ics.h"

#include <stdlib.h>
#include <string.h>

#define MAX_PERIODS 120000

typedef struct
{
    int ord;  /* 0 = every such weekday, 2 = second, -1 = last */
    int wday; /* 1 = Monday ... 7 = Sunday */
} ByDay;

typedef struct
{
    int freq; /* 0 none, 1 daily, 2 weekly, 3 monthly, 4 yearly */
    int interval;
    int count;
    gboolean has_until;
    gboolean until_is_date;
    gint64 until_unix;
    int until_jd;
    ByDay byday[64];
    int n_byday;
    int bymonthday[40];
    int n_bymonthday;
    int bymonth[13];
    int n_bymonth;
    int bysetpos[16];
    int n_bysetpos;
    int wkst;
} RRule;

typedef struct
{
    gboolean date;
    gint64 value; /* date: jd, otherwise unix */
} ExDate;

typedef struct
{
    char *uid;
    char *summary;
    char *location;
    gboolean all_day;
    gboolean cancelled;
    gboolean has_rr;
    GTimeZone *tz;
    gint64 start;  /* unix, timed only */
    int start_jd;  /* wall-clock day in tz */
    int start_sod; /* wall-clock seconds of day, timed only */
    gint64 dur;    /* seconds, timed */
    int dur_days;  /* all-day */
    RRule rr;
    GArray *exdates; /* ExDate */
    gboolean is_override;
    gboolean rec_date;
    gint64 rec_value;
} Master;

struct IcsCal
{
    char *name;
    GPtrArray *masters; /* Master */
};

/* ------------------------------------------------------------ day helpers */
int ics_jd(int year, int month, int day)
{
    GDate d;

    g_date_clear(&d, 1);
    g_date_set_dmy(&d, (GDateDay)day, (GDateMonth)month, (GDateYear)year);
    return (int)g_date_get_julian(&d);
}

void ics_jd_ymd(int jd, int *year, int *month, int *day)
{
    GDate d;

    g_date_clear(&d, 1);
    g_date_set_julian(&d, (guint32)jd);
    *year = g_date_get_year(&d);
    *month = g_date_get_month(&d);
    *day = g_date_get_day(&d);
}

int ics_jd_weekday(int jd)
{
    return (jd - 1) % 7 + 1; /* 0001-01-01 was a Monday in the proleptic calendar */
}

int ics_jd_of_unix(gint64 unix_time, GTimeZone *tz)
{
    GDateTime *utc = g_date_time_new_from_unix_utc(unix_time);
    GDateTime *loc = g_date_time_to_timezone(utc, tz);
    int y = 0, m = 0, d = 0;

    g_date_time_get_ymd(loc, &y, &m, &d);
    g_date_time_unref(utc);
    g_date_time_unref(loc);
    return ics_jd(y, m, d);
}

static gint64 unix_of(GTimeZone *tz, int jd, int sod)
{
    int y, m, d;

    ics_jd_ymd(jd, &y, &m, &d);
    GDateTime *dt = g_date_time_new(tz, y, m, d, sod / 3600, (sod / 60) % 60, sod % 60);
    gint64 t = dt != NULL ? g_date_time_to_unix(dt) : 0;

    if (dt != NULL)
    {
        g_date_time_unref(dt);
    }
    return t;
}

static int days_in_month(int y, int m)
{
    return g_date_get_days_in_month((GDateMonth)m, (GDateYear)y);
}

/* ---------------------------------------------------------------- strings */
static char *unescape_text(const char *s)
{
    GString *out = g_string_new(NULL);

    for (; *s != '\0'; s++)
    {
        if (*s == '\\' && s[1] != '\0')
        {
            s++;
            if (*s == 'n' || *s == 'N')
            {
                g_string_append_c(out, ' ');
            }
            else
            {
                g_string_append_c(out, *s);
            }
        }
        else
        {
            g_string_append_c(out, *s);
        }
    }
    return g_string_free(out, FALSE);
}

static GPtrArray *unfold(const char *text)
{
    GPtrArray *lines = g_ptr_array_new_with_free_func(g_free);
    GString *cur = NULL;
    const char *p = text;

    while (*p != '\0')
    {
        const char *nl = strchr(p, '\n');
        gsize len = nl != NULL ? (gsize)(nl - p) : strlen(p);

        if (len > 0 && p[len - 1] == '\r')
        {
            len--;
        }
        if ((p[0] == ' ' || p[0] == '\t') && cur != NULL)
        {
            g_string_append_len(cur, p + 1, len > 0 ? (gssize)len - 1 : 0);
        }
        else
        {
            if (cur != NULL)
            {
                g_ptr_array_add(lines, g_string_free(cur, FALSE));
            }
            cur = g_string_new_len(p, (gssize)len);
        }
        if (nl == NULL)
        {
            break;
        }
        p = nl + 1;
    }
    if (cur != NULL)
    {
        g_ptr_array_add(lines, g_string_free(cur, FALSE));
    }
    return lines;
}

/* NAME;PARAM=v;PARAM="v":value  ->  name (upper), tzid, is_date_param, value */
typedef struct
{
    char name[48];
    char tzid[96];
    gboolean value_date;
    const char *value;
} Prop;

static gboolean prop_parse(const char *line, Prop *p)
{
    gboolean quoted = FALSE;
    const char *c = line;

    for (; *c != '\0'; c++)
    {
        if (*c == '"')
        {
            quoted = !quoted;
        }
        else if (*c == ':' && !quoted)
        {
            break;
        }
    }
    if (*c != ':')
    {
        return FALSE;
    }
    p->value = c + 1;
    p->tzid[0] = '\0';
    p->value_date = FALSE;

    char *head = g_strndup(line, (gsize)(c - line));
    char **parts = g_strsplit(head, ";", -1);

    g_free(head);
    g_strlcpy(p->name, parts[0], sizeof p->name);
    for (char *q = p->name; *q != '\0'; q++)
    {
        *q = (char)g_ascii_toupper(*q);
    }
    for (int i = 1; parts[i] != NULL; i++)
    {
        if (g_ascii_strncasecmp(parts[i], "TZID=", 5) == 0)
        {
            const char *v = parts[i] + 5;

            if (*v == '"')
            {
                v++;
            }
            g_strlcpy(p->tzid, v, sizeof p->tzid);
            gsize n = strlen(p->tzid);

            if (n > 0 && p->tzid[n - 1] == '"')
            {
                p->tzid[n - 1] = '\0';
            }
        }
        else if (g_ascii_strcasecmp(parts[i], "VALUE=DATE") == 0)
        {
            p->value_date = TRUE;
        }
    }
    g_strfreev(parts);
    return TRUE;
}

/* ------------------------------------------------------------ date values */
typedef struct
{
    gboolean date;
    gint64 unix_time;
    int jd;
    int sod;
    GTimeZone *tz; /* owned reference */
} DtValue;

static gboolean digits(const char *s, int n)
{
    for (int i = 0; i < n; i++)
    {
        if (s[i] < '0' || s[i] > '9')
        {
            return FALSE;
        }
    }
    return TRUE;
}

static int num(const char *s, int n)
{
    int v = 0;

    for (int i = 0; i < n; i++)
    {
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

static gboolean dt_parse(const char *val, const Prop *p, GTimeZone *local, DtValue *out)
{
    gsize len = strlen(val);

    out->tz = NULL;
    if (len < 8 || !digits(val, 8))
    {
        return FALSE;
    }
    int y = num(val, 4), mo = num(val + 4, 2), d = num(val + 6, 2);

    if (mo < 1 || mo > 12 || d < 1 || d > 31)
    {
        return FALSE;
    }
    if (len == 8 || p->value_date)
    {
        out->date = TRUE;
        out->jd = ics_jd(y, mo, d);
        out->unix_time = 0;
        out->sod = 0;
        out->tz = g_time_zone_ref(local);
        return TRUE;
    }
    if (len < 15 || val[8] != 'T' || !digits(val + 9, 6))
    {
        return FALSE;
    }
    int h = num(val + 9, 2), mi = num(val + 11, 2), s = num(val + 13, 2);

    out->date = FALSE;
    if (val[15] == 'Z')
    {
        out->tz = g_time_zone_new_utc();
    }
    else if (p->tzid[0] != '\0')
    {
        out->tz = g_time_zone_new_identifier(p->tzid);
    }
    if (out->tz == NULL)
    {
        out->tz = g_time_zone_ref(local);
    }
    out->jd = ics_jd(y, mo, d);
    out->sod = h * 3600 + mi * 60 + s;
    out->unix_time = unix_of(out->tz, out->jd, out->sod);
    return TRUE;
}

/* "P1DT2H30M", "PT45M", "P2W" -> seconds */
static gint64 duration_parse(const char *v)
{
    gint64 total = 0, cur = 0;
    gboolean time_part = FALSE;

    if (*v == '-' || *v == '+')
    {
        v++;
    }
    if (*v != 'P')
    {
        return 0;
    }
    for (v++; *v != '\0'; v++)
    {
        if (*v >= '0' && *v <= '9')
        {
            cur = cur * 10 + (*v - '0');
            continue;
        }
        switch (*v)
        {
        case 'T': time_part = TRUE; break;
        case 'W': total += cur * 7 * 86400; break;
        case 'D': total += cur * 86400; break;
        case 'H': total += cur * 3600; break;
        case 'M': total += cur * (time_part ? 60 : 0); break;
        case 'S': total += cur; break;
        default: break;
        }
        cur = 0;
    }
    return total;
}

/* ------------------------------------------------------------------ RRULE */
static int wday_code(const char *s)
{
    static const char *names[] = { "MO", "TU", "WE", "TH", "FR", "SA", "SU" };

    for (int i = 0; i < 7; i++)
    {
        if (g_ascii_strncasecmp(s, names[i], 2) == 0)
        {
            return i + 1;
        }
    }
    return 0;
}

static int int_list(const char *v, int *out, int max)
{
    char **parts = g_strsplit(v, ",", -1);
    int n = 0;

    for (int i = 0; parts[i] != NULL && n < max; i++)
    {
        if (parts[i][0] != '\0')
        {
            out[n++] = atoi(parts[i]);
        }
    }
    g_strfreev(parts);
    return n;
}

static void rrule_parse(const char *text, const Prop *prop, GTimeZone *local, RRule *rr)
{
    char **parts = g_strsplit(text, ";", -1);

    memset(rr, 0, sizeof *rr);
    rr->interval = 1;
    rr->wkst = 1;
    for (int i = 0; parts[i] != NULL; i++)
    {
        char *eq = strchr(parts[i], '=');

        if (eq == NULL)
        {
            continue;
        }
        *eq = '\0';
        const char *k = parts[i], *v = eq + 1;

        if (g_ascii_strcasecmp(k, "FREQ") == 0)
        {
            if (g_ascii_strcasecmp(v, "DAILY") == 0) rr->freq = 1;
            else if (g_ascii_strcasecmp(v, "WEEKLY") == 0) rr->freq = 2;
            else if (g_ascii_strcasecmp(v, "MONTHLY") == 0) rr->freq = 3;
            else if (g_ascii_strcasecmp(v, "YEARLY") == 0) rr->freq = 4;
        }
        else if (g_ascii_strcasecmp(k, "INTERVAL") == 0)
        {
            rr->interval = MAX(1, atoi(v));
        }
        else if (g_ascii_strcasecmp(k, "COUNT") == 0)
        {
            rr->count = MAX(0, atoi(v));
        }
        else if (g_ascii_strcasecmp(k, "UNTIL") == 0)
        {
            Prop up = *prop;
            DtValue dv;

            up.value_date = FALSE;
            up.tzid[0] = '\0';
            if (dt_parse(v, &up, local, &dv))
            {
                rr->has_until = TRUE;
                rr->until_is_date = dv.date;
                rr->until_unix = dv.unix_time;
                rr->until_jd = dv.jd;
                g_time_zone_unref(dv.tz);
            }
        }
        else if (g_ascii_strcasecmp(k, "BYDAY") == 0)
        {
            char **days = g_strsplit(v, ",", -1);

            for (int j = 0; days[j] != NULL && rr->n_byday < 64; j++)
            {
                const char *d = days[j];
                int ord = 0;
                gsize n = strlen(d);

                if (n < 2)
                {
                    continue;
                }
                if (n > 2)
                {
                    ord = atoi(d);
                }
                int wd = wday_code(d + (n - 2));

                if (wd > 0)
                {
                    rr->byday[rr->n_byday].ord = ord;
                    rr->byday[rr->n_byday].wday = wd;
                    rr->n_byday++;
                }
            }
            g_strfreev(days);
        }
        else if (g_ascii_strcasecmp(k, "BYMONTHDAY") == 0)
        {
            rr->n_bymonthday = int_list(v, rr->bymonthday, 40);
        }
        else if (g_ascii_strcasecmp(k, "BYMONTH") == 0)
        {
            rr->n_bymonth = int_list(v, rr->bymonth, 12);
        }
        else if (g_ascii_strcasecmp(k, "BYSETPOS") == 0)
        {
            rr->n_bysetpos = int_list(v, rr->bysetpos, 16);
        }
        else if (g_ascii_strcasecmp(k, "WKST") == 0)
        {
            int w = wday_code(v);

            if (w > 0)
            {
                rr->wkst = w;
            }
        }
    }
    g_strfreev(parts);
}

/* ---------------------------------------------------------------- masters */
static void master_free(gpointer data)
{
    Master *m = data;

    g_free(m->uid);
    g_free(m->summary);
    g_free(m->location);
    if (m->tz != NULL)
    {
        g_time_zone_unref(m->tz);
    }
    if (m->exdates != NULL)
    {
        g_array_free(m->exdates, TRUE);
    }
    g_free(m);
}

static void master_finish(IcsCal *cal, Master *m, const DtValue *start, gboolean have_end,
                          const DtValue *end, gint64 duration, gboolean have_duration)
{
    m->all_day = start->date;
    m->tz = g_time_zone_ref(start->tz);
    m->start_jd = start->jd;
    m->start = start->unix_time;
    m->start_sod = start->sod;
    if (m->all_day)
    {
        int days = 1;

        if (have_end && end->date)
        {
            days = end->jd - start->jd;
        }
        else if (have_duration)
        {
            days = (int)(duration / 86400);
        }
        m->dur_days = MAX(1, days);
    }
    else
    {
        gint64 d = 0;

        if (have_end)
        {
            d = end->date ? (gint64)(end->jd - start->jd) * 86400 : end->unix_time - start->unix_time;
        }
        else if (have_duration)
        {
            d = duration;
        }
        m->dur = MAX(0, d);
    }
    g_ptr_array_add(cal->masters, m);
}

IcsCal *ics_parse(const char *text)
{
    IcsCal *cal = g_new0(IcsCal, 1);
    GTimeZone *local = g_time_zone_new_local();
    GPtrArray *lines = unfold(text != NULL ? text : "");
    Master *m = NULL;
    DtValue start = { 0 }, end = { 0 };
    gboolean have_start = FALSE, have_end = FALSE, have_dur = FALSE;
    gint64 duration = 0;
    int alarm_depth = 0;
    char *rrule_text = NULL;
    Prop rrule_prop = { { 0 }, { 0 }, FALSE, NULL };

    cal->masters = g_ptr_array_new_with_free_func(master_free);
    for (guint i = 0; i < lines->len; i++)
    {
        const char *line = lines->pdata[i];
        Prop p;

        if (g_ascii_strcasecmp(line, "BEGIN:VEVENT") == 0)
        {
            m = g_new0(Master, 1);
            m->exdates = g_array_new(FALSE, TRUE, sizeof(ExDate));
            have_start = have_end = have_dur = FALSE;
            duration = 0;
            alarm_depth = 0;
            g_free(rrule_text);
            rrule_text = NULL;
            continue;
        }
        if (g_ascii_strcasecmp(line, "END:VEVENT") == 0)
        {
            if (m != NULL && have_start)
            {
                if (rrule_text != NULL)
                {
                    rrule_parse(rrule_text, &rrule_prop, local, &m->rr);
                    m->has_rr = m->rr.freq != 0;
                }
                master_finish(cal, m, &start, have_end, &end, duration, have_dur);
            }
            else if (m != NULL)
            {
                master_free(m);
            }
            if (have_start)
            {
                g_time_zone_unref(start.tz);
            }
            if (have_end)
            {
                g_time_zone_unref(end.tz);
            }
            m = NULL;
            have_start = have_end = FALSE;
            continue;
        }
        if (g_ascii_strcasecmp(line, "BEGIN:VALARM") == 0)
        {
            alarm_depth++;
            continue;
        }
        if (g_ascii_strcasecmp(line, "END:VALARM") == 0)
        {
            alarm_depth = MAX(0, alarm_depth - 1);
            continue;
        }
        if (!prop_parse(line, &p))
        {
            continue;
        }
        if (m == NULL)
        {
            if (strcmp(p.name, "X-WR-CALNAME") == 0 && cal->name == NULL)
            {
                cal->name = unescape_text(p.value);
            }
            continue;
        }
        if (alarm_depth > 0)
        {
            continue;
        }
        if (strcmp(p.name, "UID") == 0)
        {
            g_free(m->uid);
            m->uid = g_strdup(p.value);
        }
        else if (strcmp(p.name, "SUMMARY") == 0)
        {
            g_free(m->summary);
            m->summary = unescape_text(p.value);
        }
        else if (strcmp(p.name, "LOCATION") == 0)
        {
            g_free(m->location);
            m->location = unescape_text(p.value);
        }
        else if (strcmp(p.name, "STATUS") == 0)
        {
            m->cancelled = g_ascii_strcasecmp(p.value, "CANCELLED") == 0;
        }
        else if (strcmp(p.name, "DTSTART") == 0)
        {
            if (have_start)
            {
                g_time_zone_unref(start.tz);
            }
            have_start = dt_parse(p.value, &p, local, &start);
        }
        else if (strcmp(p.name, "DTEND") == 0)
        {
            if (have_end)
            {
                g_time_zone_unref(end.tz);
            }
            have_end = dt_parse(p.value, &p, local, &end);
        }
        else if (strcmp(p.name, "DURATION") == 0)
        {
            duration = duration_parse(p.value);
            have_dur = TRUE;
        }
        else if (strcmp(p.name, "RRULE") == 0)
        {
            g_free(rrule_text);
            rrule_text = g_strdup(p.value);
            rrule_prop = p;
            rrule_prop.value = NULL;
        }
        else if (strcmp(p.name, "EXDATE") == 0)
        {
            char **vals = g_strsplit(p.value, ",", -1);

            for (int j = 0; vals[j] != NULL; j++)
            {
                DtValue dv;

                if (dt_parse(vals[j], &p, local, &dv))
                {
                    ExDate ex = { dv.date, dv.date ? dv.jd : dv.unix_time };

                    g_array_append_val(m->exdates, ex);
                    g_time_zone_unref(dv.tz);
                }
            }
            g_strfreev(vals);
        }
        else if (strcmp(p.name, "RECURRENCE-ID") == 0)
        {
            DtValue dv;

            if (dt_parse(p.value, &p, local, &dv))
            {
                m->is_override = TRUE;
                m->rec_date = dv.date;
                m->rec_value = dv.date ? dv.jd : dv.unix_time;
                g_time_zone_unref(dv.tz);
            }
        }
    }
    if (m != NULL)
    {
        master_free(m);
    }
    g_free(rrule_text);
    g_ptr_array_free(lines, TRUE);
    g_time_zone_unref(local);
    return cal;
}

void ics_cal_free(IcsCal *cal)
{
    if (cal == NULL)
    {
        return;
    }
    g_free(cal->name);
    g_ptr_array_free(cal->masters, TRUE);
    g_free(cal);
}

const char *ics_cal_name(const IcsCal *cal)
{
    return cal->name;
}

guint ics_cal_event_count(const IcsCal *cal)
{
    return cal->masters->len;
}

void ics_event_clear(IcsEvent *ev)
{
    g_free(ev->summary);
    g_free(ev->location);
    ev->summary = NULL;
    ev->location = NULL;
}

/* -------------------------------------------------------------- expansion */
static int cmp_int(gconstpointer a, gconstpointer b)
{
    return *(const int *)a - *(const int *)b;
}

/* Dates in month (y, m) picked by BYMONTHDAY / BYDAY, or the default day. */
static void month_dates(const RRule *rr, int y, int m, int default_day, GArray *out)
{
    int dim = days_in_month(y, m);
    int first = ics_jd(y, m, 1);
    gboolean seen[32] = { FALSE };

    if (rr->n_bymonthday > 0)
    {
        for (int i = 0; i < rr->n_bymonthday; i++)
        {
            int md = rr->bymonthday[i];
            int day = md > 0 ? md : dim + md + 1;

            if (day >= 1 && day <= dim)
            {
                seen[day] = TRUE;
            }
        }
        if (rr->n_byday > 0)
        {
            for (int day = 1; day <= dim; day++)
            {
                gboolean ok = FALSE;

                for (int j = 0; j < rr->n_byday; j++)
                {
                    ok = ok || ics_jd_weekday(first + day - 1) == rr->byday[j].wday;
                }
                if (!ok)
                {
                    seen[day] = FALSE;
                }
            }
        }
    }
    else if (rr->n_byday > 0)
    {
        for (int j = 0; j < rr->n_byday; j++)
        {
            int ord = rr->byday[j].ord, wd = rr->byday[j].wday;
            int hits[6], n = 0;

            for (int day = 1; day <= dim; day++)
            {
                if (ics_jd_weekday(first + day - 1) == wd && n < 6)
                {
                    hits[n++] = day;
                }
            }
            if (ord == 0)
            {
                for (int k = 0; k < n; k++)
                {
                    seen[hits[k]] = TRUE;
                }
            }
            else
            {
                int idx = ord > 0 ? ord - 1 : n + ord;

                if (idx >= 0 && idx < n)
                {
                    seen[hits[idx]] = TRUE;
                }
            }
        }
    }
    else if (default_day <= dim)
    {
        seen[default_day] = TRUE;
    }
    for (int day = 1; day <= dim; day++)
    {
        if (seen[day])
        {
            int jd = first + day - 1;

            g_array_append_val(out, jd);
        }
    }
}

static void apply_setpos(const RRule *rr, GArray *dates)
{
    if (rr->n_bysetpos == 0 || dates->len == 0)
    {
        return;
    }
    GArray *picked = g_array_new(FALSE, FALSE, sizeof(int));

    for (int i = 0; i < rr->n_bysetpos; i++)
    {
        int pos = rr->bysetpos[i];
        int idx = pos > 0 ? pos - 1 : (int)dates->len + pos;

        if (idx >= 0 && idx < (int)dates->len)
        {
            g_array_append_val(picked, g_array_index(dates, int, idx));
        }
    }
    g_array_sort(picked, cmp_int);
    g_array_set_size(dates, 0);
    g_array_append_vals(dates, picked->data, picked->len);
    g_array_free(picked, TRUE);
}

static gboolean month_ok(const RRule *rr, int jd)
{
    if (rr->n_bymonth == 0)
    {
        return TRUE;
    }
    int y, m, d;

    ics_jd_ymd(jd, &y, &m, &d);
    for (int i = 0; i < rr->n_bymonth; i++)
    {
        if (rr->bymonth[i] == m)
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* Fill dates for period k. lower receives the earliest day the period can
 * contain, so the caller knows when to stop. */
static void period_dates(const Master *mst, int k, GArray *dates, int *lower)
{
    const RRule *rr = &mst->rr;
    int y0, m0, d0;

    ics_jd_ymd(mst->start_jd, &y0, &m0, &d0);
    g_array_set_size(dates, 0);
    switch (rr->freq)
    {
    case 1:
    {
        int jd = mst->start_jd + k * rr->interval;
        gboolean ok = month_ok(rr, jd);

        *lower = jd;
        if (ok && rr->n_byday > 0)
        {
            ok = FALSE;
            for (int j = 0; j < rr->n_byday; j++)
            {
                ok = ok || ics_jd_weekday(jd) == rr->byday[j].wday;
            }
        }
        if (ok && rr->n_bymonthday > 0)
        {
            int y, m, d;
            int dim;

            ics_jd_ymd(jd, &y, &m, &d);
            dim = days_in_month(y, m);
            ok = FALSE;
            for (int j = 0; j < rr->n_bymonthday; j++)
            {
                int md = rr->bymonthday[j];

                ok = ok || (md > 0 ? md == d : dim + md + 1 == d);
            }
        }
        if (ok)
        {
            g_array_append_val(dates, jd);
        }
        break;
    }
    case 2:
    {
        int base = mst->start_jd - ((ics_jd_weekday(mst->start_jd) - rr->wkst + 7) % 7);

        base += 7 * rr->interval * k;
        *lower = base;
        if (rr->n_byday > 0)
        {
            for (int j = 0; j < rr->n_byday; j++)
            {
                int jd = base + ((rr->byday[j].wday - rr->wkst + 7) % 7);

                g_array_append_val(dates, jd);
            }
        }
        else
        {
            int jd = base + ((ics_jd_weekday(mst->start_jd) - rr->wkst + 7) % 7);

            g_array_append_val(dates, jd);
        }
        g_array_sort(dates, cmp_int);
        apply_setpos(rr, dates);
        break;
    }
    case 3:
    {
        int mi = y0 * 12 + (m0 - 1) + k * rr->interval;
        int y = mi / 12, m = mi % 12 + 1;

        *lower = ics_jd(y, m, 1);
        month_dates(rr, y, m, d0, dates);
        g_array_sort(dates, cmp_int);
        apply_setpos(rr, dates);
        break;
    }
    case 4:
    {
        int y = y0 + k * rr->interval;
        int months[12], nm = 0;

        *lower = ics_jd(y, 1, 1);
        if (rr->n_bymonth > 0)
        {
            for (int i = 0; i < rr->n_bymonth; i++)
            {
                months[nm++] = rr->bymonth[i];
            }
        }
        else
        {
            months[nm++] = m0;
        }
        for (int i = 0; i < nm; i++)
        {
            if (months[i] >= 1 && months[i] <= 12)
            {
                month_dates(rr, y, months[i], d0, dates);
            }
        }
        g_array_sort(dates, cmp_int);
        apply_setpos(rr, dates);
        break;
    }
    default:
        *lower = mst->start_jd + k;
        break;
    }
}

static gboolean excluded(const Master *mst, gint64 key_unix, int key_jd)
{
    for (guint i = 0; i < mst->exdates->len; i++)
    {
        const ExDate *ex = &g_array_index(mst->exdates, ExDate, i);

        if (ex->date ? ex->value == key_jd : ex->value == key_unix)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static void emit(const Master *mst, GTimeZone *tz, int cal_index, gint64 start, gint64 end,
                 int jd_start, int jd_end, int jd_from, int jd_to, gint64 t_from, gint64 t_to,
                 GArray *out)
{
    IcsEvent ev;

    if (mst->all_day)
    {
        if (jd_end <= jd_from || jd_start >= jd_to)
        {
            return;
        }
    }
    else
    {
        if (!(start < t_to && (end > t_from || (end == start && start >= t_from))))
        {
            return;
        }
        jd_start = ics_jd_of_unix(start, tz);
        jd_end = end > start ? ics_jd_of_unix(end - 1, tz) + 1 : jd_start + 1;
    }
    ev.summary = g_strdup(mst->summary != NULL && mst->summary[0] != '\0' ? mst->summary
                                                                            : "(no title)");
    ev.location = g_strdup(mst->location != NULL ? mst->location : "");
    ev.cal = cal_index;
    ev.all_day = mst->all_day;
    ev.start = start;
    ev.end = end;
    ev.jd_start = jd_start;
    ev.jd_end = jd_end;
    g_array_append_val(out, ev);
}

static char *override_key(const char *uid, gboolean date, gint64 value)
{
    return g_strdup_printf("%s|%d|%" G_GINT64_FORMAT, uid != NULL ? uid : "", date ? 1 : 0, value);
}

void ics_expand(const IcsCal *cal, GTimeZone *tz, int jd_from, int jd_to, int cal_index,
                GArray *out)
{
    GHashTable *replaced = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    gint64 t_from = unix_of(tz, jd_from, 0), t_to = unix_of(tz, jd_to, 0);
    GArray *dates = g_array_new(FALSE, FALSE, sizeof(int));

    for (guint i = 0; i < cal->masters->len; i++)
    {
        const Master *mst = cal->masters->pdata[i];

        if (mst->is_override)
        {
            g_hash_table_add(replaced, override_key(mst->uid, mst->rec_date, mst->rec_value));
        }
    }

    for (guint i = 0; i < cal->masters->len; i++)
    {
        const Master *mst = cal->masters->pdata[i];

        if (mst->cancelled && !mst->has_rr && !mst->is_override)
        {
            continue;
        }
        if (mst->is_override || !mst->has_rr)
        {
            if (mst->cancelled)
            {
                continue;
            }
            gint64 end = mst->start + mst->dur;

            emit(mst, tz, cal_index, mst->start, end, mst->start_jd,
                 mst->start_jd + mst->dur_days, jd_from, jd_to, t_from, t_to, out);
            continue;
        }
        if (mst->cancelled)
        {
            continue;
        }

        /* Recurring: walk the periods from DTSTART. */
        int count = 0;
        gboolean done = FALSE;

        for (int k = 0; k < MAX_PERIODS && !done; k++)
        {
            int lower = 0;

            period_dates(mst, k, dates, &lower);
            if (lower > jd_to + 1)
            {
                break;
            }
            for (guint di = 0; di < dates->len && !done; di++)
            {
                int jd = g_array_index(dates, int, di);

                if (jd < mst->start_jd || !month_ok(&mst->rr, jd))
                {
                    continue;
                }
                gint64 inst = mst->all_day ? 0 : unix_of(mst->tz, jd, mst->start_sod);

                if (mst->rr.has_until)
                {
                    gboolean past = FALSE;

                    if (mst->rr.until_is_date || mst->all_day)
                    {
                        past = jd > mst->rr.until_jd;
                    }
                    else
                    {
                        past = inst > mst->rr.until_unix;
                    }
                    if (past)
                    {
                        done = TRUE;
                        break;
                    }
                }
                count++;
                if (mst->rr.count > 0 && count > mst->rr.count)
                {
                    done = TRUE;
                    break;
                }
                if (jd > jd_to + 1)
                {
                    done = TRUE;
                    break;
                }
                if (excluded(mst, inst, jd))
                {
                    continue;
                }
                if (!mst->all_day)
                {
                    /* An exdate given as a plain date removes every instance that day. */
                    gboolean day_ex = FALSE;

                    for (guint e = 0; e < mst->exdates->len; e++)
                    {
                        const ExDate *ex = &g_array_index(mst->exdates, ExDate, e);

                        day_ex = day_ex || (ex->date && ex->value == jd);
                    }
                    if (day_ex)
                    {
                        continue;
                    }
                }
                char *key = override_key(mst->uid, mst->all_day, mst->all_day ? jd : inst);
                gboolean gone = g_hash_table_contains(replaced, key);

                g_free(key);
                if (gone)
                {
                    continue;
                }
                if (mst->all_day)
                {
                    emit(mst, tz, cal_index, 0, 0, jd, jd + mst->dur_days, jd_from, jd_to, t_from,
                         t_to, out);
                }
                else
                {
                    emit(mst, tz, cal_index, inst, inst + mst->dur, 0, 0, jd_from, jd_to, t_from,
                         t_to, out);
                }
            }
        }
    }
    g_array_free(dates, TRUE);
    g_hash_table_destroy(replaced);
}
