#include "editor-toast.h"

#define TOAST_KEY "tarbo-editor-toast"
enum { FADE_MS = 160, HOLD_MS = 1200 };

typedef struct {
    GtkWidget *revealer;
    GtkWidget *label;
    guint timeout;
} EditorToast;

static void cancel_timeout(EditorToast *toast)
{
    if (toast->timeout) {
        g_source_remove(toast->timeout);
        toast->timeout = 0;
    }
}

static void toast_destroyed(GtkWidget *widget, gpointer data)
{
    (void)widget;
    EditorToast *toast = data;
    cancel_timeout(toast);
    toast->revealer = NULL;
    toast->label = NULL;
}

static void toast_free(gpointer data)
{
    EditorToast *toast = data;
    cancel_timeout(toast);
    g_free(toast);
}

static gboolean hide_toast(gpointer data)
{
    EditorToast *toast = data;
    toast->timeout = 0;
    if (toast->revealer)
        gtk_revealer_set_reveal_child(GTK_REVEALER(toast->revealer), FALSE);
    return G_SOURCE_REMOVE;
}

void editor_toast_attach(GtkOverlay *overlay)
{
    if (g_object_get_data(G_OBJECT(overlay), TOAST_KEY))
        return;
    EditorToast *toast = g_new0(EditorToast, 1);
    toast->revealer = gtk_revealer_new();
    toast->label = gtk_label_new(NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(toast->label), "tarbo-editor-toast");
    gtk_label_set_line_wrap(GTK_LABEL(toast->label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(toast->label), 44);
    gtk_label_set_justify(GTK_LABEL(toast->label), GTK_JUSTIFY_CENTER);
    gtk_revealer_set_transition_type(GTK_REVEALER(toast->revealer), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_transition_duration(GTK_REVEALER(toast->revealer), FADE_MS);
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast->revealer), FALSE);
    gtk_widget_set_halign(toast->revealer, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(toast->revealer, GTK_ALIGN_START);
    gtk_widget_set_margin_top(toast->revealer, 12);
    gtk_widget_set_margin_start(toast->revealer, 12);
    gtk_widget_set_margin_end(toast->revealer, 12);
    gtk_widget_set_can_focus(toast->revealer, FALSE);
    gtk_container_add(GTK_CONTAINER(toast->revealer), toast->label);
    gtk_overlay_add_overlay(overlay, toast->revealer);
    gtk_overlay_set_overlay_pass_through(overlay, toast->revealer, TRUE);
    g_object_set_data_full(G_OBJECT(overlay), TOAST_KEY, toast, toast_free);
    g_signal_connect(toast->revealer, "destroy", G_CALLBACK(toast_destroyed), toast);
    gtk_widget_show_all(toast->revealer);
}

void editor_toast_show(GtkWidget *editor_child, const char *message)
{
    if (!editor_child || !message)
        return;
    GtkWidget *overlay = gtk_widget_get_ancestor(editor_child, GTK_TYPE_OVERLAY);
    EditorToast *toast = overlay ? g_object_get_data(G_OBJECT(overlay), TOAST_KEY) : NULL;
    if (!toast || !toast->revealer || gtk_widget_in_destruction(overlay))
        return;
    cancel_timeout(toast);
    gtk_label_set_text(GTK_LABEL(toast->label), message);
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast->revealer), TRUE);
    /* A new message replaces the old one and restarts the display interval. */
    toast->timeout = g_timeout_add(HOLD_MS, hide_toast, toast);
}
