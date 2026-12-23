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
        gint icon_start_x = 0;
        gint icon_end_x = 0;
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
                        icon_start_x = x_icon;
                        icon_end_x = x_icon + icon_size;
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

        // Remember where the name (icon + text) ends, so a mouse drag starting inside that box
        // becomes a drag and drop operation instead of a rubberband selection
        if (column->type == DATABASE_INDEX_PROPERTY_NAME) {            
            PangoRectangle text_rect = {0};
            pango_layout_get_pixel_extents(layout, NULL, &text_rect);
            gint drag_start_x = x + ROW_PADDING_X + dx + text_rect.x;
            gint drag_end_x = drag_start_x + text_rect.width;
            if (icon_end_x > icon_start_x) {
                drag_start_x = MIN(drag_start_x, icon_start_x);
                drag_end_x = MAX(drag_end_x, icon_end_x);
            }            
            drag_start_x = MAX(drag_start_x, x);
            drag_end_x = MIN(drag_end_x, x + column->effective_width);
            fsearch_list_view_set_row_drag_zone(result_view->list_view, row, drag_start_x, drag_end_x);
        }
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
    g_clear_signal_handler(&result_view->icon_theme_change_handler_id, gtk_icon_theme_get_default());
    g_clear_pointer(&result_view->item_info_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->pixbuf_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->icon_cache, g_hash_table_unref);
    g_clear_pointer(&result_view->icon_loads, g_hash_table_unref);
    g_clear_object(&result_view->db);
    g_clear_pointer(&result_view, free);
}