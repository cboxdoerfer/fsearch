#pragma once

#include "fsearch_database_index_properties.h"

#include <stdbool.h>
#include <stdint.h>

// UTF-8 byte offsets into the displayed string; end is exclusive
#define FSEARCH_QUERY_HIGHLIGHT_END UINT32_MAX

typedef struct {
    uint32_t start;
    uint32_t end;
} FsearchQueryHighlightRange;

typedef struct FsearchQueryHighlights FsearchQueryHighlights;

FsearchQueryHighlights *
fsearch_query_highlights_new(void);

void
fsearch_query_highlights_free(FsearchQueryHighlights *highlights);

void
fsearch_query_highlights_add(FsearchQueryHighlights *highlights,
                             FsearchDatabaseIndexProperty prop,
                             uint32_t start,
                             uint32_t end);

bool
fsearch_query_highlights_is_empty(FsearchQueryHighlights *highlights);

// Returns ranges sorted by start, non-overlapping and non-adjacent
const FsearchQueryHighlightRange *
fsearch_query_highlights_get(FsearchQueryHighlights *highlights,
                             FsearchDatabaseIndexProperty prop,
                             uint32_t *n_ranges);
