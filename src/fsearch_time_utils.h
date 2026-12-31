#pragma once

#include <stdbool.h>
#include <stdint.h>

bool
fsearch_date_time_parse_interval(const char *str, int64_t *time_start_out, int64_t *time_end_out);

// Whether `str` is an amount of time which ends now, e.g. "2weeks" or "past10min"
bool
fsearch_date_time_is_duration(const char *str);
