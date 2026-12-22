#pragma once

#include <stdbool.h>
#include <stdint.h>

bool
fsearch_date_time_parse_interval(const char *str, int64_t *time_start_out, int64_t *time_end_out);