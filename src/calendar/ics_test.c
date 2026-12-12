/* ics_test.c : prints the expansion of an .ics file for a date range.
 * usage: ics_test FILE YYYY-MM-DD YYYY-MM-DD   (range end exclusive)
 * Built by `make test`, not installed. */
#include "ics.h"

#include <stdio.h>
#include <stdlib.h>

static int parse_day(const char *s)
{
    int y = 0, m = 0, d = 0;

    sscanf(s, "%d-%d-%d", &y, &m, &d);
    return ics_jd(y, m, d);
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        fprintf(stderr, "usage: ics_test FILE FROM TO\n");
        return 2;
    }
    gchar *text = NULL;

    if (!g_file_get_contents(argv[1], &text, NULL, NULL))
    {
        return 1;
    }
    IcsCal *cal = ics_parse(text);
    GTimeZone *tz = g_time_zone_new_local();
    GArray *out = g_array_new(FALSE, TRUE, sizeof(IcsEvent));

    ics_expand(cal, tz, parse_day(argv[2]), parse_day(argv[3]), 0, out);
    for (guint i = 0; i < out->len; i++)
    {
        IcsEvent *e = &g_array_index(out, IcsEvent, i);

        printf("%s|%d|%lld|%lld|%d|%d\n", e->summary, e->all_day, (long long)e->start,
               (long long)e->end, e->jd_start, e->jd_end);
        ics_event_clear(e);
    }
    g_array_free(out, TRUE);
    g_time_zone_unref(tz);
    ics_cal_free(cal);
    g_free(text);
    return 0;
}
