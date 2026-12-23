#include <glib.h>
#include <locale.h>

#include <src/fsearch_database_entry.h>
#include <src/fsearch_query.h>
#include <src/fsearch_query_highlights.h>

typedef struct {
    uint32_t start;
    uint32_t end;
} Range;

static void
assert_ranges(FsearchQueryHighlights *h,
              FsearchDatabaseIndexProperty prop,
              const Range *expected,
              uint32_t n_expected) {
    uint32_t n = 0;
    const FsearchQueryHighlightRange *ranges = fsearch_query_highlights_get(h, prop, &n);
    g_assert_cmpuint(n, ==, n_expected);
    for (uint32_t i = 0; i < n; i++) {
        g_assert_cmpuint(ranges[i].start, ==, expected[i].start);
        g_assert_cmpuint(ranges[i].end, ==, expected[i].end);
    }
}

static void
test_merge(void) {
    FsearchQueryHighlights *h = fsearch_query_highlights_new();
    g_assert_true(fsearch_query_highlights_is_empty(h));

    // empty ranges are ignored
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 3, 3);
    g_assert_true(fsearch_query_highlights_is_empty(h));
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, NULL, 0);

    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 10, 12);
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 0, 2);
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 5, 6);
    g_assert_false(fsearch_query_highlights_is_empty(h));
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{0, 2}, {5, 6}, {10, 12}}, 3);

    // adjacent merges
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 2, 4);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{0, 4}, {5, 6}, {10, 12}}, 3);

    // spanning several ranges merges them all
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 3, 11);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{0, 12}}, 1);

    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_NAME, 8, FSEARCH_QUERY_HIGHLIGHT_END);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{0, FSEARCH_QUERY_HIGHLIGHT_END}}, 1);

    // properties are independent
    assert_ranges(h, DATABASE_INDEX_PROPERTY_PATH, NULL, 0);
    fsearch_query_highlights_add(h, DATABASE_INDEX_PROPERTY_PATH, 1, 2);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_PATH, (Range[]){{1, 2}}, 1);

    g_clear_pointer(&h, fsearch_query_highlights_free);
}

static FsearchDatabaseEntry *
entry_new_from_path(const char *path) {
    g_auto(GStrv) names = g_strsplit(path + 1, "/", -1);
    const guint n = g_strv_length(names);
    FsearchDatabaseEntry *entry = db_entry_new(0, "", NULL, DATABASE_ENTRY_TYPE_FOLDER);
    for (guint i = 0; i < n; i++) {
        entry = db_entry_new(0, names[i], entry, i + 1 < n ? DATABASE_ENTRY_TYPE_FOLDER : DATABASE_ENTRY_TYPE_FILE);
    }
    return entry;
}

static FsearchQueryHighlights *
highlight(const char *needle, const char *path, FsearchQueryFlags flags) {
    FsearchFilterManager *manager = fsearch_filter_manager_new_with_defaults();
    FsearchQuery *q = fsearch_query_new(needle, NULL, manager, flags, "highlight_test");
    FsearchDatabaseEntry *entry = entry_new_from_path(path);

    FsearchQueryMatchData *match_data = fsearch_query_match_data_new(NULL, NULL);
    fsearch_query_match_data_set_entry(match_data, entry);
    fsearch_query_highlight(q, match_data);
    FsearchQueryHighlights *h = fsearch_query_match_data_steal_highlights(match_data);

    g_clear_pointer(&match_data, fsearch_query_match_data_free);
    g_clear_pointer(&entry, db_entry_free_full);
    g_clear_pointer(&q, fsearch_query_unref);
    g_clear_pointer(&manager, fsearch_filter_manager_unref);
    return h;
}

static void
test_query_highlights(void) {
    FsearchQueryHighlights *h = highlight("foo", "/home/user/xfoo.txt", 0);
    g_assert_nonnull(h);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{1, 4}}, 1);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_PATH, NULL, 0);
    g_clear_pointer(&h, fsearch_query_highlights_free);

    // two terms highlight separate ranges in the name
    h = highlight("foo txt", "/home/user/xfoo.txt", 0);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{1, 4}, {5, 8}}, 2);
    g_clear_pointer(&h, fsearch_query_highlights_free);

    // match only within the parent path
    h = highlight("user", "/home/user/xfoo.txt", QUERY_FLAG_SEARCH_IN_PATH);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_PATH, (Range[]){{6, 10}}, 1);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, NULL, 0);
    g_clear_pointer(&h, fsearch_query_highlights_free);

    // match spanning parent path and name
    h = highlight("user/xf", "/home/user/xfoo.txt", QUERY_FLAG_SEARCH_IN_PATH);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_PATH, (Range[]){{6, FSEARCH_QUERY_HIGHLIGHT_END}}, 1);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{0, 2}}, 1);
    g_clear_pointer(&h, fsearch_query_highlights_free);

    // regex offsets are UTF-8 bytes
    h = highlight("b.r", "/home/äbar", QUERY_FLAG_REGEX);
    assert_ranges(h, DATABASE_INDEX_PROPERTY_NAME, (Range[]){{2, 5}}, 1);
    g_clear_pointer(&h, fsearch_query_highlights_free);

    // no match, no highlights
    h = highlight("nope", "/home/user/xfoo.txt", 0);
    g_assert_null(h);
}

int
main(int argc, char *argv[]) {
    setlocale(LC_ALL, "");
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/FSearch/query_highlights/merge", test_merge);
    g_test_add_func("/FSearch/query_highlights/query", test_query_highlights);
    return g_test_run();
}
