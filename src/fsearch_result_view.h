#pragma once

#include "fsearch_database.h"
#include "fsearch_list_view.h"

typedef struct {
    FsearchDatabase *db;
    FsearchListView *list_view;

    GHashTable *item_info_cache;
    GHashTable *pixbuf_cache;

    GHashTable *icon_cache;
    GHashTable *icon_loads;

    GHashTable *thumbnail_cache;
    GHashTable *thumbnail_loads;
    GQueue thumbnail_lru;
    gsize thumbnail_bytes;

    // remember the row height and scale factor from the last draw call
    // when it changes we need to reset the icon cache
    int32_t row_height;
    int32_t scale_factor;
    gulong icon_theme_change_handler_id;

    guint view_id;
    FsearchDatabaseIndexProperty sort_order;
    FsearchSortDirection sort_direction;
} FsearchResultView;

FsearchResultView *
fsearch_result_view_new(guint view_id);

void
fsearch_result_view_free(FsearchResultView *result_view);

void
fsearch_result_view_row_cache_reset(FsearchResultView *result_view);

void
fsearch_result_view_reset_thumbnail_cache(FsearchResultView *result_view);

FsearchDatabaseEntryInfo *
fsearch_result_view_get_entry_info(FsearchResultView *view, uint32_t row);

char *
fsearch_result_view_query_tooltip(FsearchResultView *view,
                                  uint32_t row,
                                  FsearchListViewColumn *col,
                                  PangoLayout *layout,
                                  uint32_t row_height);

void
fsearch_result_view_draw_row(FsearchResultView *view,
                             cairo_t *cr,
                             GdkWindow *bin_window,
                             PangoLayout *layout,
                             GtkStyleContext *context,
                             GList *columns,
                             cairo_rectangle_int_t *rect,
                             uint32_t row,
                             gboolean row_selected,
                             gboolean row_focused,
                             gboolean row_hovered,
                             gboolean right_to_left_text);