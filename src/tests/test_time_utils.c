#include <glib.h>
#include <time.h>

#include <src/fsearch_time_utils.h>

static void
test_parse_time_interval(void) {
    typedef struct {
        const char *string;
        gboolean expected_success;
        int64_t expected_time_start;
        int64_t expected_time_end;
    } FsearchTestTimeIntervalParseContext;

    FsearchTestTimeIntervalParseContext strings[] = {
        {"2000abc", FALSE, -1, -1},
        {"abc2000", FALSE, -1, -1},
        {"abc", FALSE, -1, -1},

        {"today", TRUE, -1, -1},
        {"yesterday", TRUE, -1, -1},
        {"thishour", TRUE, -1, -1},
        {"pastyear", TRUE, -1, -1},
        {"past4year", FALSE, -1, -1},
        {"pastyears", FALSE, -1, -1},
        {"past3years", TRUE, -1, -1},
        {"lastweek", TRUE, -1, -1},
        {"last2weeks", TRUE, -1, -1},
        {"lasttwoweeks", TRUE, -1, -1},
        {"lastweeks", FALSE, -1, -1},
        {"inthelastday", TRUE, -1, -1},
        {"4months", TRUE, -1, -1},
        {"4month", FALSE, -1, -1},
        {"3min", TRUE, -1, -1},
        {"3minutes", TRUE, -1, -1},

        {"2022", TRUE, -1, -1},
        {"22", TRUE, -1, -1},
        {"2022-01", TRUE, -1, -1},
        {"22-01", TRUE, -1, -1},
        {"22-1", TRUE, -1, -1},
        {"22-1-1", TRUE, -1, -1},
        {"22-1-1 12:00:00", TRUE, -1, -1},
        {"2022-01-01 12:00:00", TRUE, -1, -1},
        {"2022-01-01 12:00", TRUE, -1, -1},
        {"2022-01-01 12", TRUE, -1, -1},
        {"2022-01 12:00:00", FALSE, -1, -1},
        {"1960", FALSE, -1, -1},
    };

    for (gint i = 0; i < G_N_ELEMENTS(strings); ++i) {
        FsearchTestTimeIntervalParseContext *ctx = &strings[i];
        int64_t time_start = 0;
        int64_t time_end = 0;

        gboolean res = fsearch_date_time_parse_interval(ctx->string, &time_start, &time_end);
        g_assert_true(res == ctx->expected_success);
        if (res == TRUE && ctx->expected_time_start != -1) {
            g_assert_cmpint(time_start, ==, ctx->expected_time_start);
            g_assert_cmpint(time_end, ==, ctx->expected_time_end);
        }
    }
}

static void
test_parse_time_interval_seconds(void) {
    typedef struct {
        const char *string;
        int64_t expected_length;
    } FsearchTestTimeIntervalLengthContext;

    FsearchTestTimeIntervalLengthContext strings[] = {
        {"pastsecond", 1},
        {"pastsec", 1},
        {"past10seconds", 10},
        {"past30sec", 30},
        {"lastsecond", 1},
        {"last2seconds", 2},
        {"thissecond", 0},
    };

    for (gint i = 0; i < G_N_ELEMENTS(strings); ++i) {
        FsearchTestTimeIntervalLengthContext *ctx = &strings[i];
        int64_t time_start = 0;
        int64_t time_end = 0;

        const int64_t time_before = time(NULL);
        g_assert_true(fsearch_date_time_parse_interval(ctx->string, &time_start, &time_end));
        const int64_t time_after = time(NULL);

        g_assert_cmpint(time_end, >=, time_before);
        g_assert_cmpint(time_end, <=, time_after);
        g_assert_cmpint(time_end - time_start, ==, ctx->expected_length);
    }
}

static void
test_parse_time_interval_dst(void) {
    g_autofree char *old_tz = g_strdup(g_getenv("TZ"));
    g_setenv("TZ", "STD0DST,J2/0,J365/24", TRUE);
    tzset();

    const time_t t_now = time(NULL);
    struct tm tm_now = *localtime(&t_now);

    int64_t time_start = 0;
    int64_t time_end = 0;
    g_assert_true(fsearch_date_time_parse_interval("thisyear", &time_start, &time_end));
    time_t t_start = (time_t)time_start;
    struct tm tm_start = *localtime(&t_start);
    g_assert_cmpint(tm_start.tm_year, ==, tm_now.tm_year);
    g_assert_cmpint(tm_start.tm_yday, ==, 0);
    g_assert_cmpint(tm_start.tm_hour, ==, 0);
    g_assert_cmpint(tm_start.tm_min, ==, 0);
    g_assert_cmpint(tm_start.tm_sec, ==, 0);

    int64_t last_year_start = 0;
    int64_t last_year_end = 0;
    g_assert_true(fsearch_date_time_parse_interval("lastyear", &last_year_start, &last_year_end));
    g_assert_cmpint(last_year_end, ==, time_start);

    if (tm_now.tm_yday > 1) {
        g_autofree char *query = g_strdup_printf("past%ddays", tm_now.tm_yday);
        g_assert_true(fsearch_date_time_parse_interval(query, &time_start, &time_end));
        t_start = (time_t)time_start;
        const time_t t_end = (time_t)time_end;
        tm_start = *localtime(&t_start);
        struct tm tm_end = *localtime(&t_end);
        g_assert_cmpint(tm_start.tm_yday, ==, 0);
        g_assert_cmpint(tm_start.tm_hour, ==, tm_end.tm_hour);
        g_assert_cmpint(tm_start.tm_min, ==, tm_end.tm_min);
    }

    if (old_tz) {
        g_setenv("TZ", old_tz, TRUE);
    }
    else {
        g_unsetenv("TZ");
    }
    tzset();
}

int
main(int argc, char *argv[]) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/FSearch/time_utils/parse_time_interval", test_parse_time_interval);
    g_test_add_func("/FSearch/time_utils/parse_time_interval_seconds", test_parse_time_interval_seconds);
    g_test_add_func("/FSearch/time_utils/parse_time_interval_dst", test_parse_time_interval_dst);
    return g_test_run();
}