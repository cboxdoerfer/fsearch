#include "fsearch_query_highlights.h"

#include <glib.h>

struct FsearchQueryHighlights {
    GArray *ranges[NUM_DATABASE_INDEX_PROPERTIES];
    bool is_empty;
};

FsearchQueryHighlights *
fsearch_query_highlights_new(void) {
    FsearchQueryHighlights *highlights = g_new0(FsearchQueryHighlights, 1);
    highlights->is_empty = true;
    return highlights;
}

void
fsearch_query_highlights_free(FsearchQueryHighlights *highlights) {
    if (!highlights) {
        return;
    }
    for (uint32_t i = 0; i < NUM_DATABASE_INDEX_PROPERTIES; i++) {
        g_clear_pointer(&highlights->ranges[i], g_array_unref);
    }
    g_free(highlights);
}

void
fsearch_query_highlights_add(FsearchQueryHighlights *highlights,
                             FsearchDatabaseIndexProperty prop,
                             uint32_t start,
                             uint32_t end) {
    g_return_if_fail(highlights);
    g_return_if_fail(prop < NUM_DATABASE_INDEX_PROPERTIES);
    if (end <= start) {
        return;
    }

    GArray *ranges = highlights->ranges[prop];
    if (!ranges) {
        ranges = highlights->ranges[prop] = g_array_sized_new(FALSE, FALSE, sizeof(FsearchQueryHighlightRange), 2);
    }

    // Keep ranges sorted and merged on insert; there are only ever a handful per field
    uint32_t i = 0;
    while (i < ranges->len && g_array_index(ranges, FsearchQueryHighlightRange, i).end < start) {
        i++;
    }
    uint32_t j = i;
    while (j < ranges->len && g_array_index(ranges, FsearchQueryHighlightRange, j).start <= end) {
        const FsearchQueryHighlightRange *r = &g_array_index(ranges, FsearchQueryHighlightRange, j);
        start = MIN(start, r->start);
        end = MAX(end, r->end);
        j++;
    }
    if (j > i) {
        g_array_remove_range(ranges, i, j - i);
    }
    const FsearchQueryHighlightRange range = {.start = start, .end = end};
    g_array_insert_val(ranges, i, range);
    highlights->is_empty = false;
}

bool
fsearch_query_highlights_is_empty(FsearchQueryHighlights *highlights) {
    g_return_val_if_fail(highlights, true);
    return highlights->is_empty;
}

const FsearchQueryHighlightRange *
fsearch_query_highlights_get(FsearchQueryHighlights *highlights,
                             FsearchDatabaseIndexProperty prop,
                             uint32_t *n_ranges) {
    g_return_val_if_fail(n_ranges, NULL);
    *n_ranges = 0;
    g_return_val_if_fail(highlights, NULL);
    g_return_val_if_fail(prop < NUM_DATABASE_INDEX_PROPERTIES, NULL);

    GArray *ranges = highlights->ranges[prop];
    if (!ranges || ranges->len == 0) {
        return NULL;
    }
    *n_ranges = ranges->len;
    return (const FsearchQueryHighlightRange *)ranges->data;
}
