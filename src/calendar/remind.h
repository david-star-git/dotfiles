/* remind.h : desktop notifications shortly before timed events. */
#ifndef CAL_REMIND_H
#define CAL_REMIND_H

#include <glib.h>

#include "store.h"

/* store must outlive the reminder timer (it is reloaded in place). */
void remind_start(CalStore *store, GTimeZone *tz);

/* Call after the events may have changed (sync finished, config reloaded). */
void remind_dirty(void);

#endif
