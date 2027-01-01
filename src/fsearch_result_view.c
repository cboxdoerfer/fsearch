#define G_LOG_DOMAIN "fsearch-result-view"

#include "fsearch_result_view.h"

#include "fsearch.h"
#include "fsearch_config.h"
#include "fsearch_database_entry_info.h"
#include "fsearch_file_utils.h"

#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdint.h>
#include <sys/stat.h>

#define THUMBNAIL_CACHE_MAX_ENTRIES 4096
#define THUMBNAIL_CACHE_MAX_BYTES (96 * 1024 * 1024)

typedef struct {
    FsearchResultView *view;
    char *path;
    GdkPixbuf *pixbuf;
    gint32 capacity_px;
    gboolean failed;
    GList *lru_link;
} FsearchThumbnail;

typedef struct {
    FsearchResultView *view;
    char *path;
    gint32 capacity_px;
    guint idx;
    GCancellable *cancellable;
} ThumbnailLoadCtx;

typedef struct {
    char *path;
    gint32 target_px;
} ThumbnailLoadJob;

static int32_t
get_icon_size_for_height(int32_t height) {
    if (height < 24) {
        return 16;
    }
    if (height < 32) {
        return 24;
    }
    if (height < 48) {
        return 32;
    }
    return 48;
}

static gsize
get_pixbuf_storage_size(GdkPixbuf *pixbuf) {
    if (!pixbuf) {
        return 0;
    }
    return (gsize)gdk_pixbuf_get_width(pixbuf) * gdk_pixbuf_get_height(pixbuf) * gdk_pixbuf_get_n_channels(pixbuf);
}

static void
thumbnail_cache_entry_free(gpointer data) {
    FsearchThumbnail *entry = data;
    if (!entry) {
        return;
    }
    if (entry->lru_link) {
        g_queue_unlink(&entry->view->thumbnail_lru, entry->lru_link);
        g_list_free(entry->lru_link);
        entry->lru_link = NULL;
    }
    if (entry->view && entry->pixbuf) {
        const gsize bytes = get_pixbuf_storage_size(entry->pixbuf);
        entry->view->thumbnail_bytes = entry->view->thumbnail_bytes > bytes ? entry->view->thumbnail_bytes - bytes : 0;
    }
    g_clear_object(&entry->pixbuf);
    g_clear_pointer(&entry->path, g_free);
    g_free(entry);
}

static void
thumbnail_cache_touch(FsearchThumbnail *entry) {
    if (entry->lru_link) {
        g_queue_unlink(&entry->view->thumbnail_lru, entry->lru_link);
        g_list_free(entry->lru_link);
    }
    GList *node = g_list_alloc();
    node->data = entry;
    g_queue_push_tail_link(&entry->view->thumbnail_lru, node);
    entry->lru_link = node;
}

static void
thumbnail_cache_evict(FsearchResultView *view) {
    while (view->thumbnail_lru.head
           && (g_hash_table_size(view->thumbnail_cache) > THUMBNAIL_CACHE_MAX_ENTRIES
               || view->thumbnail_bytes > THUMBNAIL_CACHE_MAX_BYTES)) {
        FsearchThumbnail *victim = view->thumbnail_lru.head->data;
        g_autofree char *path = g_strdup(victim->path);
        g_hash_table_remove(view->thumbnail_cache, path);
    }
}

static FsearchThumbnail *
thumbnail_cache_get(FsearchResultView *view, const char *path) {
    FsearchThumbnail *entry = g_hash_table_lookup(view->thumbnail_cache, path);
    if (entry) {
        thumbnail_cache_touch(entry);
        return entry;
    }

    entry = g_new0(FsearchThumbnail, 1);
    entry->view = view;
    entry->path = g_strdup(path);
    g_hash_table_insert(view->thumbnail_cache, g_strdup(path), entry);
    thumbnail_cache_touch(entry);
    thumbnail_cache_evict(view);
    return entry;
}

static void
thumbnail_cache_set_pixbuf(FsearchResultView *view, FsearchThumbnail *entry, GdkPixbuf *pixbuf, gint32 capacity_px) {
    if (entry->pixbuf) {
        const gsize old_bytes = get_pixbuf_storage_size(entry->pixbuf);
        view->thumbnail_bytes = view->thumbnail_bytes > old_bytes ? view->thumbnail_bytes - old_bytes : 0;
        g_clear_object(&entry->pixbuf);
    }
    entry->pixbuf = pixbuf;
    entry->capacity_px = capacity_px;
    entry->failed = FALSE;
    if (pixbuf) {
        view->thumbnail_bytes += get_pixbuf_storage_size(pixbuf);
    }
    thumbnail_cache_touch(entry);
    thumbnail_cache_evict(view);
}

static void
thumbnail_load_ctx_free(ThumbnailLoadCtx *ctx) {
    if (!ctx) {
        return;
    }
    ctx->view = NULL;
    g_clear_object(&ctx->cancellable);
    g_clear_pointer(&ctx->path, g_free);
    g_free(ctx);
}

static void
cancel_thumbnail_loads(FsearchResultView *view) {
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, view->thumbnail_loads);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        ThumbnailLoadCtx *ctx = value;
        ctx->view = NULL;
        g_cancellable_cancel(ctx->cancellable);
    }
    g_hash_table_remove_all(view->thumbnail_loads);
}

static void
thumbnail_load_job_free(gpointer data) {
    ThumbnailLoadJob *job = data;
    if (!job) {
        return;
    }
    g_free(job->path);
    g_free(job);
}

static void
thumbnail_load_thread(GTask *task, gpointer source_object, gpointer task_data, GCancellable *cancellable) {
    ThumbnailLoadJob *job = task_data;
    if (g_task_return_error_if_cancelled(task)) {
        return;
    }

    GdkPixbuf *pixbuf = NULL;
    g_autoptr(GFile) file = g_file_new_for_path(job->path);
    g_autoptr(GFileInputStream) stream = g_file_read(file, cancellable, NULL);
    if (stream) {
        pixbuf = gdk_pixbuf_new_from_stream_at_scale(G_INPUT_STREAM(stream),
                                                     job->target_px,
                                                     job->target_px,
                                                     TRUE,
                                                     cancellable,
                                                     NULL);
        if (pixbuf) {
            GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pixbuf);
            if (oriented) {
                g_object_unref(pixbuf);
                pixbuf = oriented;
            }
        }
    }

    if (g_task_return_error_if_cancelled(task)) {
        g_clear_object(&pixbuf);
        return;
    }
    g_task_return_pointer(task, pixbuf, g_object_unref);
}

static void
on_thumbnail_ready(GObject *source_object, GAsyncResult *res, gpointer user_data) {
    ThumbnailLoadCtx *ctx = user_data;
    if (!ctx->view) {
        thumbnail_load_ctx_free(ctx);
        return;
    }

    FsearchResultView *view = ctx->view;
    g_autoptr(GdkPixbuf) pixbuf = g_task_propagate_pointer(G_TASK(res), NULL);

    if (g_hash_table_lookup(view->thumbnail_loads, ctx->path) != ctx) {
        thumbnail_load_ctx_free(ctx);
        return;
    }
    g_hash_table_remove(view->thumbnail_loads, ctx->path);

    FsearchThumbnail *entry = thumbnail_cache_get(view, ctx->path);
    if (pixbuf) {
        entry->failed = FALSE;
        if (!entry->pixbuf || entry->capacity_px < ctx->capacity_px) {
            thumbnail_cache_set_pixbuf(view, entry, g_steal_pointer(&pixbuf), ctx->capacity_px);
        }
    }
    else {
        entry->failed = TRUE;
    }

    fsearch_list_view_redraw_row(view->list_view, ctx->idx);
    thumbnail_load_ctx_free(ctx);
}

static gint32
get_thumbnail_capacity(gint32 size) {
    static const gint32 capacities[] = {64, 128, 256, 512, 1024};
    for (guint i = 0; i < G_N_ELEMENTS(capacities); i++) {
        if (size <= capacities[i]) {
            return capacities[i];
        }
    }
    return ((size + 255) / 256) * 256;
}

static void
queue_thumbnail_load(FsearchResultView *view, const char *path, gint32 capacity_px, guint idx) {
    ThumbnailLoadCtx *existing = g_hash_table_lookup(view->thumbnail_loads, path);
    if (existing) {
        if (existing->capacity_px >= capacity_px) {
            return;
        }
        existing->view = NULL;
        g_cancellable_cancel(existing->cancellable);
        g_hash_table_remove(view->thumbnail_loads, path);
    }

    ThumbnailLoadCtx *ctx = g_new0(ThumbnailLoadCtx, 1);
    ctx->view = view;
    ctx->path = g_strdup(path);
    ctx->capacity_px = capacity_px;
    ctx->idx = idx;
    ctx->cancellable = g_cancellable_new();
    g_hash_table_insert(view->thumbnail_loads, g_strdup(path), ctx);

    ThumbnailLoadJob *job = g_new0(ThumbnailLoadJob, 1);
    job->path = g_strdup(path);
    job->target_px = capacity_px;

    GTask *task = g_task_new(NULL, ctx->cancellable, on_thumbnail_ready, ctx);
    g_task_set_task_data(task, job, thumbnail_load_job_free);
    g_task_run_in_thread(task, thumbnail_load_thread);
    g_object_unref(task);
}

static GdkPixbuf *
get_pixbuf_from_gicon(FsearchResultView *result_view, GIcon *icon, int32_t icon_size, int32_t scale_factor) {
    GdkPixbuf *pixbuf = g_hash_table_lookup(result_view->pixbuf_cache, icon);
    if (pixbuf) {
        return pixbuf;
    }

    GtkIconTheme *icon_theme = gtk_icon_theme_get_default();
    g_return_val_if_fail(icon_theme, NULL);

    if (G_IS_THEMED_ICON(icon)) {
        const char *const *names = g_themed_icon_get_names(G_THEMED_ICON(icon));
        if (!names) {
            return NULL;
        }

        g_autoptr(GtkIconInfo) icon_info = gtk_icon_theme_choose_icon_for_scale(icon_theme,
                                                                                (const char **)names,
                                                                                icon_size,
                                                                                scale_factor,
                                                                                GTK_ICON_LOOKUP_FORCE_SIZE);
        if (!icon_info) {
            return NULL;
        }

        pixbuf = gtk_icon_info_load_icon(icon_info, NULL);
    }
    else if (G_IS_LOADABLE_ICON(icon)) {
        g_autoptr(GInputStream) stream = g_loadable_icon_load(G_LOADABLE_ICON(icon), icon_size, NULL, NULL, NULL);
        if (stream) {
            pixbuf = gdk_pixbuf_new_from_stream_at_scale(stream, icon_size, icon_size, TRUE, NULL, NULL);
        }
    }

    if (pixbuf) {
        g_hash_table_insert(result_view->pixbuf_cache, g_object_ref(icon), pixbuf);
    }
    return pixbuf;
}

static gpointer
get_key_from_row_idx(uint32_t idx) {
    return GUINT_TO_POINTER(idx + 1);
}

static gboolean
try_get_entry_info(FsearchResultView *result_view, uint32_t row, FsearchDatabaseEntryInfo **info) {
    gpointer key = get_key_from_row_idx(row);
    if (g_hash_table_lookup_extended(result_view->item_info_cache, key, NULL, (gpointer *)info)) {
        return TRUE;
    }
    if (fsearch_database_try_get_item_info(result_view->db,
                                           result_view->view_id,
                                           row,
                                           FSEARCH_DATABASE_ENTRY_INFO_FLAG_ALL,
                                           info)
        == FSEARCH_RESULT_SUCCESS) {
        g_hash_table_insert(result_view->item_info_cache, key, *info);
        return TRUE;
    }
    g_autoptr(FsearchDatabaseWork) work = fsearch_database_work_new_get_item_info(result_view->view_id,
                                                                                  row,
                                                                                  FSEARCH_DATABASE_ENTRY_INFO_FLAG_ALL);
    fsearch_database_queue_work(result_view->db, work);
    g_hash_table_insert(result_view->item_info_cache, key, NULL);
    return FALSE;
}

static void
set_pango_layout_attributes(PangoLayout *layout, FsearchDatabaseEntryInfo *info, FsearchDatabaseIndexProperty idx) {
    if (!info) {
        return;
    }

    g_assert(idx >= 0 && idx < NUM_DATABASE_INDEX_PROPERTIES);
    FsearchQueryHighlights *highlights = fsearch_database_entry_info_get_highlights(info);
    if (!highlights) {
        return;
    }
    uint32_t n_ranges = 0;
    const FsearchQueryHighlightRange *ranges = fsearch_query_highlights_get(highlights, idx, &n_ranges);
    if (!ranges) {
        return;
    }

    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    for (uint32_t i = 0; i < n_ranges; i++) {
        PangoAttribute *attr = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
        attr->start_index = ranges[i].start;
        attr->end_index =
            ranges[i].end == FSEARCH_QUERY_HIGHLIGHT_END ? PANGO_ATTR_INDEX_TO_TEXT_END : ranges[i].end;
        pango_attr_list_insert(attrs, attr);
    }
    pango_layout_set_attributes(layout, attrs);
}

FsearchDatabaseEntryInfo *
fsearch_result_view_get_entry_info(FsearchResultView *view, uint32_t row) {
    FsearchDatabaseEntryInfo *info = NULL;
    if (!try_get_entry_info(view, row, &info) || !info) {
        return NULL;
    }
    return fsearch_database_entry_info_ref(info);
}

char *
fsearch_result_view_query_tooltip(FsearchResultView *view,
                                  uint32_t row,
                                  FsearchListViewColumn *col,
                                  PangoLayout *layout,
                                  uint32_t row_height) {
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);

    FsearchDatabaseEntryInfo *info = NULL;
    if (try_get_entry_info(view, row, &info)) {
        if (!info) {
            // TODO: handle async case when info isn't ready yet
            return NULL;
        }
    }
    else {
        return NULL;
    }

    if (fsearch_list_view_is_grid(view->list_view)) {
        g_autofree char *name = g_filename_display_name(fsearch_database_entry_info_get_name(info)->str);
        g_autofree char *path = g_filename_display_name(fsearch_database_entry_info_get_path_full(info)->str);
        return g_strdup_printf("%s\n%s", name, path);
    }

    int32_t width = col->effective_width - 2 * ROW_PADDING_X;
    g_autofree char *text = NULL;

    switch (col->type) {
    case DATABASE_INDEX_PROPERTY_NAME: {
        if (config->show_listview_icons) {
            int32_t icon_size = get_icon_size_for_height((int32_t)row_height - ROW_PADDING_X);
            width -= 2 * ROW_PADDING_X + icon_size;
        }
        text = g_filename_display_name(fsearch_database_entry_info_get_name(info)->str);
        break;
    }
    case DATABASE_INDEX_PROPERTY_PATH: {
        text = g_filename_display_name(fsearch_database_entry_info_get_path(info)->str);
        break;
    }
    case DATABASE_INDEX_PROPERTY_EXTENSION: {
        text = g_strdup(fsearch_database_entry_info_get_extension(info)->str);
        break;
    }
    case DATABASE_INDEX_PROPERTY_FILETYPE: {
        text = fsearch_file_utils_get_file_type(
            fsearch_database_entry_info_get_name(info)->str,
            fsearch_database_entry_info_get_entry_type(info) == DATABASE_ENTRY_TYPE_FOLDER ? TRUE : FALSE);
        break;
    }
    case DATABASE_INDEX_PROPERTY_SIZE:
        text = fsearch_file_utils_get_size_formatted(fsearch_database_entry_info_get_size(info),
                                                     config->show_base_2_units);
        break;
    case DATABASE_INDEX_PROPERTY_MODIFICATION_TIME: {
        const time_t mtime = fsearch_database_entry_info_get_mtime(info);
        char mtime_formatted[100] = "";
        strftime(mtime_formatted,
                 sizeof(mtime_formatted),
                 "%Y-%m-%d %H:%M",
                 //"%Y-%m-%d %H:%M",
                 localtime(&mtime));
        text = g_strdup(mtime_formatted);
        break;
    }
    default:
        g_warning("[query_tooltip] unknown index type");
    }

    g_return_val_if_fail(text, NULL);

    pango_layout_set_text(layout, text, -1);

    int32_t layout_width = 0;
    pango_layout_get_pixel_size(layout, &layout_width, NULL);
    width -= layout_width;

    if (width < 0) {
        return g_steal_pointer(&text);
    }
    return NULL;
}

static cairo_surface_t *
get_cairo_surface_for_gicon(FsearchResultView *result_view,
                            GdkWindow *win,
                            GIcon *icon,
                            int32_t icon_size,
                            int32_t scale_factor) {
    GdkPixbuf *pixbuf = get_pixbuf_from_gicon(result_view, icon, icon_size, scale_factor);
    if (!pixbuf) {
        return NULL;
    }
    return gdk_cairo_surface_create_from_pixbuf(pixbuf, scale_factor, win);
}

typedef struct {
    FsearchResultView *view;
    char *path;
    GCancellable *cancellable;
    uint32_t idx;
} ResultViewIconLoadCtx;

static void
icon_load_free(ResultViewIconLoadCtx *icon_load_ctx) {
    icon_load_ctx->view = NULL;
    g_clear_object(&icon_load_ctx->cancellable);
    g_clear_pointer(&icon_load_ctx->path, g_free);
    g_free(icon_load_ctx);
}

static GIcon *
get_placeholder_icon(const char *name, gboolean is_dir) {
    if (is_dir) {
        return g_themed_icon_new("folder");
    }
    // Try to guess an icon from the name only first
    g_autofree char *content_type = g_content_type_guess(name, NULL, 0, NULL);
    if (!content_type) {
        // Use a blank file icon
        return g_themed_icon_new("application-octet-stream");
    }
    GIcon *icon = g_content_type_get_icon(content_type);
    return icon ? icon : g_themed_icon_new("application-octet-stream");
}

static void
on_icon_ready(GObject *source, GAsyncResult *res, gpointer user_data) {
    ResultViewIconLoadCtx *icon_load_ctx = user_data;

    if (!icon_load_ctx->view) {
        // Request was cancelled, free icon load context
        g_clear_pointer(&icon_load_ctx, icon_load_free);
        return;
    }

    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) file_info = g_file_query_info_finish(G_FILE(source), res, &error);

    FsearchResultView *view = icon_load_ctx->view;
    g_hash_table_remove(view->icon_loads, icon_load_ctx->path);

    // If the async call failed to load an icon we can probably assume that the entry doesn't exist anymore,
    // hence we cache an edit-delete icon instead
    GIcon *icon = file_info ? g_file_info_get_icon(file_info) : NULL;
    g_hash_table_insert(view->icon_cache,
                        g_strdup(icon_load_ctx->path),
                        icon ? g_object_ref(icon) : g_themed_icon_new("edit-delete"));
    fsearch_list_view_redraw_row(view->list_view, icon_load_ctx->idx);

    g_clear_pointer(&icon_load_ctx, icon_load_free);
}

static void
queue_icon_load(FsearchResultView *view, const char *path, uint32_t idx) {
    if (g_hash_table_contains(view->icon_loads, path)) {
        // Icon is already cached, no need to load again
        return;
    }

    ResultViewIconLoadCtx *icon_load_ctx = g_new0(ResultViewIconLoadCtx, 1);
    icon_load_ctx->view = view;
    icon_load_ctx->path = g_strdup(path);
    icon_load_ctx->idx = idx;
    icon_load_ctx->cancellable = g_cancellable_new();

    // Add IconLoadCtx to the hash table of loading icons
    g_hash_table_insert(view->icon_loads, g_strdup(path), icon_load_ctx);

    // Fire of async request to fetch the icon
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_file_query_info_async(file,
                            "standard::icon",
                            G_FILE_QUERY_INFO_NONE,
                            G_PRIORITY_DEFAULT,
                            icon_load_ctx->cancellable,
                            on_icon_ready,
                            icon_load_ctx);
}

static void
cancel_icon_loads(FsearchResultView *view) {
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, view->icon_loads);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        ResultViewIconLoadCtx *icon_load_ctx = value;
        icon_load_ctx->view = NULL;
        g_cancellable_cancel(icon_load_ctx->cancellable);
    }
    g_hash_table_remove_all(view->icon_loads);
}

static gboolean
is_image_file_name(const char *name) {
    g_autofree char *content_type = g_content_type_guess(name, NULL, 0, NULL);
    if (!content_type) {
        return FALSE;
    }
    g_autofree char *mime_type = g_content_type_get_mime_type(content_type);
    return mime_type && g_str_has_prefix(mime_type, "image/") ? TRUE : FALSE;
}

static int32_t
get_icon_size_for_thumbnail(int32_t size) {
    if (size < 24) {
        return 16;
    }
    if (size < 32) {
        return 24;
    }
    if (size < 48) {
        return 32;
    }
    if (size < 64) {
        return 48;
    }
    if (size < 96) {
        return 64;
    }
    return 96;
}

static void
rounded_rectangle_path(cairo_t *cr, gdouble x, gdouble y, gdouble width, gdouble height, gdouble radius) {
    if (width <= 0 || height <= 0) {
        return;
    }
    radius = MIN(radius, MIN(width, height) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + width - radius, y + radius, radius, -G_PI / 2.0, 0);
    cairo_arc(cr, x + width - radius, y + height - radius, radius, 0, G_PI / 2.0);
    cairo_arc(cr, x + radius, y + height - radius, radius, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + radius, y + radius, radius, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static void
draw_thumbnail_pixbuf(cairo_t *cr, GdkPixbuf *pixbuf, const GdkRectangle *area) {
    if (!pixbuf || area->width <= 0 || area->height <= 0) {
        return;
    }
    const gint32 pixbuf_width = gdk_pixbuf_get_width(pixbuf);
    const gint32 pixbuf_height = gdk_pixbuf_get_height(pixbuf);
    if (pixbuf_width <= 0 || pixbuf_height <= 0) {
        return;
    }

    const gdouble scale = MIN(area->width / (gdouble)pixbuf_width, area->height / (gdouble)pixbuf_height);
    const gdouble draw_width = pixbuf_width * scale;
    const gdouble draw_height = pixbuf_height * scale;
    const gdouble x = area->x + (area->width - draw_width) / 2.0;
    const gdouble y = area->y + (area->height - draw_height) / 2.0;

    cairo_save(cr);
    rounded_rectangle_path(cr, x, y, draw_width, draw_height, 4.0);
    cairo_clip(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, scale, scale);
    gdk_cairo_set_source_pixbuf(cr, pixbuf, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

static void
draw_grid_labels(cairo_t *cr,
                 PangoLayout *layout,
                 GtkStyleContext *context,
                 FsearchDatabaseEntryInfo *info,
                 cairo_rectangle_int_t *rect,
                 gint32 label_height,
                 gboolean highlight_search_terms) {
    const gint32 padding = GRID_ITEM_PADDING_X;
    const gint32 text_width = rect->width - 2 * padding;
    if (text_width <= 0 || label_height <= 0) {
        return;
    }

    const gint32 line_height = label_height / 2;
    const gint32 x = rect->x + padding;
    const gint32 y = rect->y + rect->height - GRID_ITEM_PADDING_Y - label_height;

    pango_layout_set_width(layout, text_width * PANGO_SCALE);
    pango_layout_set_height(layout, line_height * PANGO_SCALE);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    pango_layout_set_wrap(layout, PANGO_WRAP_CHAR);
    pango_layout_set_auto_dir(layout, TRUE);

    GString *name = fsearch_database_entry_info_get_name(info);
    pango_layout_set_attributes(layout, NULL);
    if (highlight_search_terms) {
        set_pango_layout_attributes(layout, info, DATABASE_INDEX_PROPERTY_NAME);
    }
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_text(layout, name->str, name->len);
    gtk_render_layout(context, cr, x, y, layout);

    GString *path = fsearch_database_entry_info_get_path(info);
    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    PangoAttribute *alpha = pango_attr_foreground_alpha_new(0.65);
    alpha->start_index = 0;
    alpha->end_index = PANGO_ATTR_INDEX_TO_TEXT_END;
    pango_attr_list_insert(attrs, alpha);
    pango_layout_set_attributes(layout, attrs);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_MIDDLE);
    pango_layout_set_text(layout, path->str, path->len);
    gtk_render_layout(context, cr, x, y + line_height, layout);
}

static void
fsearch_result_view_draw_grid_row(FsearchResultView *result_view,
                                  cairo_t *cr,
                                  GdkWindow *bin_window,
                                  PangoLayout *layout,
                                  GtkStyleContext *context,
                                  cairo_rectangle_int_t *rect,
                                  guint row,
                                  FsearchDatabaseEntryInfo *info,
                                  gboolean pending,
                                  gboolean row_selected,
                                  gboolean row_hovered,
                                  int32_t scale_factor) {
    FsearchListView *list_view = result_view->list_view;
    if (!list_view) {
        return;
    }

    const gint32 cell_margin = 4;
    const gint32 cell_x = rect->x + cell_margin;
    const gint32 cell_y = rect->y + cell_margin;
    const gint32 cell_width = rect->width - 2 * cell_margin;
    const gint32 cell_height = rect->height - 2 * cell_margin;

    if (cell_width > 0 && cell_height > 0 && (row_selected || row_hovered)) {
        cairo_save(cr);
        rounded_rectangle_path(cr, cell_x, cell_y, cell_width, cell_height, 6.0);
        cairo_clip(cr);
        if (row_selected) {
            gtk_render_background(context, cr, cell_x, cell_y, cell_width, cell_height);
        }
        if (row_hovered) {
            GdkRGBA color = {};
            gtk_style_context_get_color(context, gtk_style_context_get_state(context), &color);
            color.alpha = 0.05;
            gdk_cairo_set_source_rgba(cr, &color);
            cairo_rectangle(cr, cell_x, cell_y, cell_width, cell_height);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }

    if (pending) {
        const gint32 available_width = rect->width - 2 * GRID_ITEM_PADDING_X;
        if (available_width > 0) {
            pango_layout_set_attributes(layout, NULL);
            pango_layout_set_width(layout, available_width * PANGO_SCALE);
            pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_text(layout, _("Loading…"), -1);
            gtk_render_layout(context, cr, rect->x + GRID_ITEM_PADDING_X, rect->y + (rect->height - 20) / 2, layout);
        }
        return;
    }

    const gint32 thumb_size = fsearch_list_view_get_thumbnail_size(list_view);
    const gint32 label_height = fsearch_list_view_get_grid_label_height(list_view);

    GdkRectangle image_area;
    image_area.x = rect->x + GRID_ITEM_PADDING_X;
    image_area.y = rect->y + GRID_ITEM_PADDING_Y;
    image_area.width = MAX(rect->width - 2 * GRID_ITEM_PADDING_X, 0);
    image_area.height = MAX(rect->height - 2 * GRID_ITEM_PADDING_Y - GRID_ITEM_LABEL_SPACING - label_height, 0);

    const gint32 side = MIN(thumb_size, MIN(image_area.width, image_area.height));
    GdkRectangle thumb_rect;
    thumb_rect.width = MAX(side, 0);
    thumb_rect.height = MAX(side, 0);
    thumb_rect.x = image_area.x + (image_area.width - side) / 2;
    thumb_rect.y = image_area.y + (image_area.height - side) / 2;

    GString *name = fsearch_database_entry_info_get_name(info);
    GString *path_full = fsearch_database_entry_info_get_path_full(info);
    g_autoptr(GIcon) placeholder = NULL;
    GIcon *icon = NULL;
    gboolean drew_thumbnail = FALSE;

    if (side > 0 && fsearch_database_entry_info_get_entry_type(info) != DATABASE_ENTRY_TYPE_FOLDER
        && is_image_file_name(name->str)) {
        const gint32 capacity_px = get_thumbnail_capacity(side * scale_factor);
        FsearchThumbnail *thumbnail = thumbnail_cache_get(result_view, path_full->str);
        if (!thumbnail->failed && thumbnail->capacity_px < capacity_px) {
            queue_thumbnail_load(result_view, path_full->str, capacity_px, row);
        }
        if (thumbnail->pixbuf) {
            draw_thumbnail_pixbuf(cr, thumbnail->pixbuf, &thumb_rect);
            drew_thumbnail = TRUE;
        }
    }

    if (!drew_thumbnail) {
        icon = g_hash_table_lookup(result_view->icon_cache, path_full->str);
        if (!icon) {
            queue_icon_load(result_view, path_full->str, row);
            placeholder = get_placeholder_icon(name->str,
                                               fsearch_database_entry_info_get_entry_type(info)
                                                   == DATABASE_ENTRY_TYPE_FOLDER);
            icon = placeholder;
        }
        const gint32 icon_size = get_icon_size_for_thumbnail(side);
        cairo_surface_t *icon_surface = icon
                                          ? get_cairo_surface_for_gicon(result_view, bin_window, icon, icon_size, scale_factor)
                                          : NULL;
        if (icon_surface) {
            gtk_render_icon_surface(context,
                                    cr,
                                    icon_surface,
                                    image_area.x + (image_area.width - icon_size) / 2.0,
                                    image_area.y + (image_area.height - icon_size) / 2.0);
            g_clear_pointer(&icon_surface, cairo_surface_destroy);
        }
    }

    const FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    draw_grid_labels(cr, layout, context, info, rect, label_height, config->highlight_search_terms);
}

void
fsearch_result_view_draw_row(FsearchResultView *result_view,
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
                             gboolean right_to_left_text) {
    if (!columns) {
        return;
    }

    const int32_t icon_size = get_icon_size_for_height(rect->height - ROW_PADDING_X);
    const int32_t scale_factor = gdk_window_get_scale_factor(bin_window);

    if (result_view->row_height != rect->height || result_view->scale_factor != scale_factor) {
        g_hash_table_remove_all(result_view->pixbuf_cache);
        result_view->row_height = rect->height;
        result_view->scale_factor = scale_factor;
    }

    gboolean pending = FALSE;
    FsearchDatabaseEntryInfo *info = NULL;
    if (try_get_entry_info(result_view, row, &info)) {
        if (!info) {
            pending = TRUE;
        }
    }
    else {
        return;
    }

    GtkStateFlags flags = gtk_style_context_get_state(context);
    if (!pending && info) {
        row_selected = fsearch_database_entry_info_get_selected(info);
    }
    if (row_selected) {
        flags |= GTK_STATE_FLAG_SELECTED;
    }
    if (row_focused) {
        flags |= GTK_STATE_FLAG_FOCUSED;
    }

    gtk_style_context_save(context);
    gtk_style_context_set_state(context, flags);

    if (fsearch_list_view_is_grid(result_view->list_view)) {
        fsearch_result_view_draw_grid_row(result_view,
                                          cr,
                                          bin_window,
                                          layout,
                                          context,
                                          rect,
                                          row,
                                          info,
                                          pending,
                                          row_selected,
                                          row_hovered,
                                          scale_factor);
        gtk_style_context_restore(context);
        return;
    }

    // Render row background
    gtk_render_background(context, cr, rect->x, rect->y, rect->width, rect->height);
    if (row_hovered) {
        GdkRGBA color = {};
        gtk_style_context_get_color(context, flags, &color);
        color.alpha = 0.05;

        cairo_save(cr);
        gdk_cairo_set_source_rgba(cr, &color);
        cairo_rectangle(cr, rect->x, rect->y, rect->width, rect->height);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);

    // Render row foreground
    int32_t x = rect->x;
    for (GList *col = columns; col != NULL; col = col->next) {
        FsearchListViewColumn *column = col->data;
        if (!column->visible) {
            continue;
        }
        cairo_save(cr);
        cairo_rectangle(cr, x, rect->y, column->effective_width, rect->height);
        cairo_clip(cr);
        int32_t dx = 0;
        int32_t dw = 0;
        pango_layout_set_attributes(layout, NULL);

        g_autofree char *text_autofree = NULL;
        const char *text = NULL;
        char text_time[100] = "";
        int text_len = -1;

        if (pending) {
            text = "Loading...";
            text_len = strlen(text);
        }
        else {
            switch (column->type) {
            case DATABASE_INDEX_PROPERTY_NAME: {
                text = fsearch_database_entry_info_get_name(info)->str;

                if (config->show_listview_icons) {
                    GString *path_full = fsearch_database_entry_info_get_path_full(info);
                    GIcon *icon = g_hash_table_lookup(result_view->icon_cache, path_full->str);
                    g_autoptr(GIcon) placeholder = NULL;
                    if (!icon) {
                        queue_icon_load(result_view, path_full->str, row);
                        placeholder = get_placeholder_icon(fsearch_database_entry_info_get_name(info)->str,
                                                           fsearch_database_entry_info_get_entry_type(info)
                                                               == DATABASE_ENTRY_TYPE_FOLDER);
                        icon = placeholder;
                    }
                    cairo_surface_t *icon_surface = icon ? get_cairo_surface_for_gicon(result_view,
                                                                                       bin_window,
                                                                                       icon,
                                                                                       icon_size,
                                                                                       scale_factor)
                                                         : NULL;
                    if (icon_surface) {
                        int32_t x_icon = x;
                        if (right_to_left_text) {
                            x_icon += column->effective_width - icon_size - ROW_PADDING_X;
                        }
                        else {
                            x_icon += ROW_PADDING_X;
                            dx += icon_size + 2 * ROW_PADDING_X;
                        }
                        dw += icon_size + 2 * ROW_PADDING_X;
                        gtk_render_icon_surface(context,
                                                cr,
                                                icon_surface,
                                                x_icon,
                                                rect->y + floor((rect->height - icon_size) / 2.0));
                        g_clear_pointer(&icon_surface, cairo_surface_destroy);
                    }
                }
                break;
            }
            case DATABASE_INDEX_PROPERTY_PATH: {
                GString *path = fsearch_database_entry_info_get_path(info);
                text = path->str;
                text_len = path->len;
                break;
            }
            case DATABASE_INDEX_PROPERTY_SIZE:
                text_autofree = fsearch_file_utils_get_size_formatted(fsearch_database_entry_info_get_size(info),
                                                                      config->show_base_2_units);
                text = text_autofree;
                break;
            case DATABASE_INDEX_PROPERTY_EXTENSION: {
                text = fsearch_database_entry_info_get_extension(info)->str;
                break;
            }
            case DATABASE_INDEX_PROPERTY_FILETYPE:
                text_autofree = fsearch_file_utils_get_file_type(
                    fsearch_database_entry_info_get_name(info)->str,
                    fsearch_database_entry_info_get_entry_type(info) == DATABASE_ENTRY_TYPE_FOLDER ? TRUE : FALSE);
                text = text_autofree;
                break;
            case DATABASE_INDEX_PROPERTY_MODIFICATION_TIME: {
                const time_t mtime = fsearch_database_entry_info_get_mtime(info);
                strftime(text_time,
                         100,
                         "%Y-%m-%d %H:%M",
                         //"%Y-%m-%d %H:%M",
                         localtime(&mtime));
                text = text_time;
                break;
            }
            default:
                text = NULL;
            }
        }

        if (config->highlight_search_terms) {
            set_pango_layout_attributes(layout, info, column->type);
        }

        if (!right_to_left_text) {
            pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
            pango_layout_set_auto_dir(layout, FALSE);
        }

        pango_layout_set_text(layout, text ? text : _("Invalid row data"), text_len);

        pango_layout_set_width(layout, (column->effective_width - 2 * ROW_PADDING_X - dw) * PANGO_SCALE);
        pango_layout_set_alignment(layout, column->alignment);
        pango_layout_set_ellipsize(layout, column->ellipsize_mode);
        gtk_render_layout(context, cr, x + ROW_PADDING_X + dx, rect->y + ROW_PADDING_Y, layout);
        x += column->effective_width;
        cairo_restore(cr);
    }
    gtk_style_context_restore(context);
}

void
fsearch_result_view_row_cache_reset(FsearchResultView *result_view) {
    g_return_if_fail(result_view);
    g_hash_table_remove_all(result_view->item_info_cache);
    cancel_icon_loads(result_view);
}

void
fsearch_result_view_reset_thumbnail_cache(FsearchResultView *result_view) {
    g_return_if_fail(result_view);
    cancel_thumbnail_loads(result_view);
    g_hash_table_remove_all(result_view->thumbnail_cache);
    result_view->thumbnail_bytes = 0;
}

static void
on_item_info_ready(FsearchDatabase *db, guint view_id, guint idx, FsearchDatabaseEntryInfo *info, FsearchResultView *view) {
    if (view_id != view->view_id) {
        return;
    }
    gpointer key = get_key_from_row_idx(idx);
    if (!info) {
        // The row no longer exists in the current search view (e.g. a newer or cancelled search
        // replaced it while this request was in flight). Drop any placeholder cached for it so
        // the next time it's rendered we ask again, instead of leaving it stuck blank until the
        // whole cache happens to get reset.
        if (g_hash_table_remove(view->item_info_cache, key)) {
            fsearch_list_view_redraw_row(view->list_view, idx);
        }
        return;
    }
    if (!g_hash_table_lookup(view->item_info_cache, key)) {
        g_hash_table_insert(view->item_info_cache, key, fsearch_database_entry_info_ref(info));
        fsearch_list_view_redraw_row(view->list_view, idx);
    }
}

static void
entry_info_free(FsearchDatabaseEntryInfo *info) {
    if (!info) {
        return;
    }
    g_clear_pointer(&info, fsearch_database_entry_info_unref);
}

static void
on_icon_theme_changed(GtkIconTheme *icon_theme, gpointer user_data) {
    FsearchResultView *result_view = user_data;
    g_hash_table_remove_all(result_view->pixbuf_cache);
    g_hash_table_remove_all(result_view->icon_cache);
    if (result_view->list_view) {
        gtk_widget_queue_draw(GTK_WIDGET(result_view->list_view));
    }
}

FsearchResultView *
fsearch_result_view_new(guint view_id) {
    FsearchResultView *result_view = calloc(1, sizeof(FsearchResultView));
    g_assert(result_view);

    result_view->view_id = view_id;
    result_view->item_info_cache = g_hash_table_new_full(g_direct_hash,
                                                         g_direct_equal,
                                                         NULL,
                                                         (GDestroyNotify)entry_info_free);
    result_view->db = fsearch_application_get_db(FSEARCH_APPLICATION_DEFAULT);

    result_view->scale_factor = 1;
    result_view->pixbuf_cache = g_hash_table_new_full(g_icon_hash, (GEqualFunc)g_icon_equal, g_object_unref, g_object_unref);
    result_view->icon_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    result_view->icon_loads = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_queue_init(&result_view->thumbnail_lru);
    result_view->thumbnail_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, thumbnail_cache_entry_free);
    result_view->thumbnail_loads = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    result_view->icon_theme_change_handler_id = g_signal_connect(gtk_icon_theme_get_default(),
                                                                 "changed",
                                                                 G_CALLBACK(on_icon_theme_changed),
                                                                 result_view);
    g_signal_connect(result_view->db, "item-info-ready", G_CALLBACK(on_item_info_ready), result_view);
    return result_view;
}

void
fsearch_result_view_free(FsearchResultView *result_view) {
    cancel_icon_loads(result_view);
    cancel_thumbnail_loads(result_view);
    g_clear_signal_handler(&result_view->icon_theme_change_handler_id, gtk_icon_theme_get_default());
    g_clear_pointer(&result_view->item_info_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->pixbuf_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->icon_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->icon_loads, g_hash_table_unref);
    g_clear_pointer(&result_view->thumbnail_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->thumbnail_loads, g_hash_table_unref);
    g_clear_object(&result_view->db);
    g_clear_pointer(&result_view, free);
}