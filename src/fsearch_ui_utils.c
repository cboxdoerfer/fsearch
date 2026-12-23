/*
   FSearch - A fast file search utility
   Copyright © 2026 Christian Boxdörfer

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, see <http://www.gnu.org/licenses/>.
   */

#include "fsearch_ui_utils.h"

#include <string.h>

// Longer secondary texts are shown in a scrollable view, so the dialog always fits on the screen
#define MAX_SECONDARY_TEXT_LEN 1024

static void
add_scrollable_text(GtkWidget *dialog, const gchar *text) {
    // GtkTextBuffer only accepts valid UTF-8, but the text might contain arbitrary file names
    g_autofree char *valid_text = g_utf8_make_valid(text, -1);

    GtkWidget *text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(text_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(text_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text_view), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view)), valid_text, -1);

    GtkWidget *scrolled_window = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scrolled_window), GTK_SHADOW_IN);
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scrolled_window), 500);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled_window), 250);
    gtk_container_add(GTK_CONTAINER(scrolled_window), text_view);
    gtk_widget_show_all(scrolled_window);

    GtkWidget *message_area = gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(dialog));
    gtk_box_pack_start(GTK_BOX(message_area), scrolled_window, TRUE, TRUE, 0);
    gtk_window_set_resizable(GTK_WINDOW(dialog), TRUE);

    // The text view would get the initial focus otherwise and Enter wouldn't close the dialog
    GtkWidget *ok_button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    if (ok_button) {
        gtk_widget_grab_focus(ok_button);
    }
}

void
ui_utils_run_gtk_dialog_async(GtkWidget *parent,
                              GtkMessageType type,
                              GtkButtonsType buttons,
                              const gchar *primary_text,
                              const gchar *sec_text,
                              GCallback response_cb,
                              gpointer response_cb_data,
                              GDestroyNotify response_cb_data_free) {
    if (!primary_text) {
        if (response_cb_data_free) {
            response_cb_data_free(response_cb_data);
        }
        g_return_if_reached();
    }

    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(parent),
                                               GTK_DIALOG_DESTROY_WITH_PARENT,
                                               type,
                                               buttons,
                                               "%s",
                                               primary_text);

    if (sec_text && strlen(sec_text) > MAX_SECONDARY_TEXT_LEN) {
        add_scrollable_text(dialog, sec_text);
    }
    else if (sec_text) {
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", sec_text);
    }

    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_title(GTK_WINDOW(dialog), "");

    // connect_data so the dialog owns response_cb_data
    g_signal_connect_data(dialog,
                          "response",
                          G_CALLBACK(response_cb),
                          response_cb_data,
                          (GClosureNotify)response_cb_data_free,
                          0);
    gtk_widget_show(dialog);
}
