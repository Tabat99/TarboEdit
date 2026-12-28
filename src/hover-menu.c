/*
 * Build cascading toolbar menus from GMenuModels for both hover and click.
 * Each child popover is anchored to its own parent row.
 */

#include "hover-menu.h"

typedef struct MenuBranch MenuBranch;

typedef struct {
    GtkWidget *button;
    GMenuModel *model;
    MenuBranch *root;
    guint leave_timeout;
} HoverMenu;

struct MenuBranch {
    HoverMenu *owner;
    MenuBranch *parent;
    MenuBranch *child;
    GtkWidget *popover;
    GtkWidget *anchor;
    GtkWidget *first_row;
    guint row_timeout;
};

typedef struct {
    MenuBranch *branch;
    GtkWidget *widget;
    GMenuModel *submenu;
    char *action;
    char *context_action;
    char *context_label;
    GVariant *target;
} MenuRow;

#define HOVER_MENU_KEY "tarbo-hover-menu"
#define LEAVE_DELAY 200
#define SUBMENU_DELAY 140

static MenuBranch *open_branch(HoverMenu *owner, MenuBranch *parent, GtkWidget *anchor,
                               GMenuModel *model);
static void close_branch(MenuBranch *branch);

/* Remove a timer before its associated widget or model can be destroyed. */
static void cancel_timeout(guint *timeout)
{
    if (*timeout) {
        g_source_remove(*timeout);
        *timeout = 0;
    }
}

/* Close the deepest popup first, while its parent row is still available. */
static void close_branch(MenuBranch *branch)
{
    if (!branch)
        return;
    cancel_timeout(&branch->row_timeout);
    close_branch(branch->child);
    gtk_widget_destroy(branch->popover);
    g_object_unref(branch->popover);
    g_free(branch);
}

/* Close the hover chain and clear any pending pointer-leave timeout. */
static void close_hover(HoverMenu *menu)
{
    cancel_timeout(&menu->leave_timeout);
    close_branch(g_steal_pointer(&menu->root));
}

/* Dismiss the entire chain once the pointer has stayed outside it. */
static gboolean finish_leave(gpointer data)
{
    HoverMenu *menu = data;
    menu->leave_timeout = 0;
    close_hover(menu);
    return G_SOURCE_REMOVE;
}

/* Give the pointer time to cross the space between adjacent popovers. */
static gboolean pointer_leave(GtkWidget *widget, GdkEventCrossing *event, gpointer data)
{
    (void)widget;
    HoverMenu *menu = data;
    if (menu->root && event->detail != GDK_NOTIFY_INFERIOR) {
        cancel_timeout(&menu->leave_timeout);
        menu->leave_timeout = g_timeout_add(LEAVE_DELAY, finish_leave, menu);
    }
    return GDK_EVENT_PROPAGATE;
}

/* Keep parent rows and dropdowns alive while the pointer is inside a child. */
static gboolean branch_enter(GtkWidget *widget, GdkEventCrossing *event, gpointer data)
{
    (void)widget;
    (void)event;
    MenuBranch *branch = data;
    cancel_timeout(&branch->owner->leave_timeout);
    if (branch->parent)
        cancel_timeout(&branch->parent->row_timeout);
    return GDK_EVENT_PROPAGATE;
}

/* Verify that a crossing comes from an idle pointer and not a press or grab. */
static gboolean is_hover(const GdkEventCrossing *event)
{
    return event->mode == GDK_CROSSING_NORMAL && event->detail != GDK_NOTIFY_INFERIOR &&
           !(event->state & (GDK_BUTTON1_MASK | GDK_BUTTON2_MASK | GDK_BUTTON3_MASK));
}

/* Move the child popup to a different row, or close it for an ordinary command. */
static gboolean open_row_submenu(gpointer data)
{
    MenuRow *row = data;
    MenuBranch *branch = row->branch;
    branch->row_timeout = 0;
    if (branch->child && branch->child->anchor == row->widget)
        return G_SOURCE_REMOVE;

    close_branch(g_steal_pointer(&branch->child));
    if (row->submenu && gtk_widget_get_mapped(row->widget))
        branch->child = open_branch(branch->owner, branch, row->widget, row->submenu);
    return G_SOURCE_REMOVE;
}

/* Hover opens a submenu but never runs the command associated with a row. */
static gboolean row_enter(GtkWidget *widget, GdkEventCrossing *event, gpointer data)
{
    (void)widget;
    MenuRow *row = data;
    MenuBranch *branch = row->branch;
    cancel_timeout(&branch->owner->leave_timeout);
    if (branch->parent)
        cancel_timeout(&branch->parent->row_timeout);
    if (is_hover(event)) {
        cancel_timeout(&branch->row_timeout);
        if (row->submenu || branch->child)
            branch->row_timeout = g_timeout_add(SUBMENU_DELAY, open_row_submenu, row);
    }
    return GDK_EVENT_PROPAGATE;
}

/* Cancel activation of a row the pointer has only passed over. */
static gboolean row_leave(GtkWidget *widget, GdkEventCrossing *event, gpointer data)
{
    (void)widget;
    MenuRow *row = data;
    if (event->detail != GDK_NOTIFY_INFERIOR)
        cancel_timeout(&row->branch->row_timeout);
    return GDK_EVENT_PROPAGATE;
}

/* Dispatch a clicked row after closing menus that could conflict with its dialog. */
static void row_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    MenuRow *row = data;
    if (row->submenu) {
        cancel_timeout(&row->branch->row_timeout);
        open_row_submenu(row);
        return;
    }
    if (!row->action)
        return;

    GtkWidget *window = gtk_widget_get_toplevel(row->branch->owner->button);
    g_autoptr(GObject) actions = g_object_ref(G_OBJECT(window));
    g_autofree char *action = g_strdup(row->action);
    g_autoptr(GVariant) target = row->target ? g_variant_ref(row->target) : NULL;
    close_hover(row->branch->owner);
    g_action_group_activate_action(G_ACTION_GROUP(actions), action, target);
}

/* A right-click action is opt-in via the menu model. Reuse the same child
 * popover and pointer-leave handling as normal submenus, so its row can be
 * reached without a second GTK menu grab or triggering the main command. */
static gboolean open_row_context(GtkWidget *widget, MenuRow *row)
{
    if (!row->context_action || !row->context_label)
        return FALSE;
    MenuBranch *branch = row->branch;
    cancel_timeout(&branch->owner->leave_timeout);
    cancel_timeout(&branch->row_timeout);
    close_branch(g_steal_pointer(&branch->child));
    g_autoptr(GMenu) menu = g_menu_new();
    g_autoptr(GMenuItem) item = g_menu_item_new(row->context_label, NULL);
    g_menu_item_set_action_and_target_value(item, row->context_action, row->target);
    g_menu_append_item(menu, item);
    branch->child = open_branch(branch->owner, branch, widget, G_MENU_MODEL(menu));
    return TRUE;
}

static gboolean row_button_pressed(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    if (!gdk_event_triggers_context_menu((GdkEvent *)event))
        return GDK_EVENT_PROPAGATE;
    return open_row_context(widget, data);
}

static gboolean row_keyboard_context(GtkWidget *widget, gpointer data)
{
    MenuRow *row = data;
    if (!open_row_context(widget, row))
        return FALSE;
    if (row->branch->child->first_row)
        gtk_widget_grab_focus(row->branch->child->first_row);
    return TRUE;
}

/* Release the command target or submenu model owned by one button. */
static void free_row(gpointer data)
{
    MenuRow *row = data;
    g_clear_object(&row->submenu);
    g_clear_pointer(&row->target, g_variant_unref);
    g_free(row->action);
    g_free(row->context_action);
    g_free(row->context_label);
    g_free(row);
}

/* Display the command's configured accelerator on the right of its hover row. */
static char *shortcut_label(GtkWidget *window, const char *action, GVariant *target)
{
    if (!GTK_IS_APPLICATION_WINDOW(window))
        return NULL;
    g_autofree char *detailed = g_action_print_detailed_name(action, target);
    GtkApplication *application = gtk_window_get_application(GTK_WINDOW(window));
    g_auto(GStrv) accels = gtk_application_get_accels_for_action(application, detailed);
    if (!accels || !accels[0])
        return NULL;
    guint key = 0;
    GdkModifierType modifiers = 0;
    gtk_accelerator_parse(accels[0], &key, &modifiers);
    return key ? gtk_accelerator_get_label(key, modifiers) : NULL;
}

/* Build one command or submenu row with its checkmark and shortcut. */
static void append_row(GtkBox *box, MenuBranch *branch, GMenuModel *model, int index)
{
    g_autofree char *label = NULL;
    if (!g_menu_model_get_item_attribute(model, index, G_MENU_ATTRIBUTE_LABEL, "s", &label))
        return;

    MenuRow *row = g_new0(MenuRow, 1);
    row->branch = branch;
    row->submenu = g_menu_model_get_item_link(model, index, G_MENU_LINK_SUBMENU);
    row->target = g_menu_model_get_item_attribute_value(model, index, G_MENU_ATTRIBUTE_TARGET, NULL);
    g_menu_model_get_item_attribute(model, index, "tarbo-context-action", "s", &row->context_action);
    g_menu_model_get_item_attribute(model, index, "tarbo-context-label", "s", &row->context_label);

    GtkWidget *window = gtk_widget_get_toplevel(branch->owner->button);
    GAction *action = NULL;
    g_autofree char *qualified = NULL;
    if (g_menu_model_get_item_attribute(model, index, G_MENU_ATTRIBUTE_ACTION, "s", &qualified) &&
        g_str_has_prefix(qualified, "win.") && G_IS_ACTION_MAP(window)) {
        row->action = g_strdup(qualified + 4);
        action = g_action_map_lookup_action(G_ACTION_MAP(window), row->action);
    }
    g_autoptr(GVariant) state = action ? g_action_get_state(action) : NULL;
    gboolean checked = state && (row->target ? g_variant_equal(state, row->target) :
        g_variant_is_of_type(state, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(state));

    row->widget = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(row->widget), GTK_RELIEF_NONE);
    gboolean enabled = row->submenu || (action && g_action_get_enabled(action));
    if (action && !row->submenu)
        g_object_bind_property(action, "enabled", row->widget, "sensitive", G_BINDING_SYNC_CREATE);
    else
        gtk_widget_set_sensitive(row->widget, enabled);
    if (enabled && !branch->first_row)
        branch->first_row = row->widget;
    gtk_style_context_add_class(gtk_widget_get_style_context(row->widget), "tarbo-hover-row");
    g_object_set_data_full(G_OBJECT(row->widget), "tarbo-menu-row", row, free_row);
    gtk_widget_add_events(row->widget, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(row->widget, "enter-notify-event", G_CALLBACK(row_enter), row);
    g_signal_connect(row->widget, "leave-notify-event", G_CALLBACK(row_leave), row);
    g_signal_connect(row->widget, "clicked", G_CALLBACK(row_clicked), row);
    if (row->context_action && row->context_label) {
        gtk_widget_add_events(row->widget, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(row->widget, "button-press-event", G_CALLBACK(row_button_pressed), row);
        g_signal_connect(row->widget, "popup-menu", G_CALLBACK(row_keyboard_context), row);
    }

    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *mark = gtk_label_new(checked ? (row->target ? "●" : "✓") : "");
    gtk_label_set_width_chars(GTK_LABEL(mark), 1);
    gtk_box_pack_start(GTK_BOX(line), mark, FALSE, FALSE, 0);
    GtkWidget *title = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(title), 48);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(line), title, TRUE, TRUE, 0);
    if (row->submenu)
        gtk_box_pack_end(GTK_BOX(line), gtk_image_new_from_icon_name("pan-end-symbolic", GTK_ICON_SIZE_MENU),
                         FALSE, FALSE, 0);
    else if (qualified) {
        g_autofree char *shortcut = shortcut_label(window, qualified, row->target);
        if (shortcut)
            gtk_box_pack_end(GTK_BOX(line), gtk_label_new(shortcut), FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(row->widget), line);
    gtk_box_pack_start(box, row->widget, FALSE, FALSE, 0);
}

/* Flatten sections into one column while keeping submenu links as separate branches. */
static void append_model(GtkBox *box, MenuBranch *branch, GMenuModel *model, gboolean *has_rows)
{
    for (int i = 0; i < g_menu_model_get_n_items(model); ++i) {
        g_autoptr(GMenuModel) section = g_menu_model_get_item_link(model, i, G_MENU_LINK_SECTION);
        if (section) {
            if (g_menu_model_get_n_items(section) == 0)
                continue;
            if (*has_rows)
                gtk_box_pack_start(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);
            append_model(box, branch, section, has_rows);
        } else {
            append_row(box, branch, model, i);
            *has_rows = TRUE;
        }
    }
}

/* Build a scrollable container for a dropdown opened from the toolbar. */
static GtkWidget *make_dropdown_scroll(GtkWidget *contents)
{
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_NONE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_container_add(GTK_CONTAINER(scroll), contents);
    return scroll;
}

/* Set the actual preferred height GTK uses to choose the popover's side. */
static void size_dropdown(GtkWidget *title, GtkScrolledWindow *scroll, GtkWidget *contents)
{
    GtkWidget *window = gtk_widget_get_toplevel(title);
    int bottom = 0;
    gtk_widget_translate_coordinates(title, window, 0, gtk_widget_get_allocated_height(title),
                                     NULL, &bottom);
    /* GTK counts both popover margins as well as the window decoration shadow. */
    int available = MAX(1, gtk_widget_get_allocated_height(window) - bottom - 64);
    int natural = 0;
    gtk_widget_get_preferred_height(contents, NULL, &natural);
    int height = CLAMP(natural, 1, available);
    gtk_scrolled_window_set_min_content_height(scroll, height);
    gtk_scrolled_window_set_max_content_height(scroll, height);
}

/* Navigate focused rows and return to the parent anchor when closing a branch. */
static gboolean branch_key_pressed(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
    MenuBranch *branch = data;
    if (event->keyval == GDK_KEY_Escape || event->keyval == GDK_KEY_Left) {
        GtkWidget *anchor = branch->anchor;
        if (branch->parent)
            close_branch(g_steal_pointer(&branch->parent->child));
        else
            close_hover(branch->owner);
        gtk_widget_grab_focus(anchor);
        return GDK_EVENT_STOP;
    }
    if (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_Down)
        return gtk_widget_child_focus(widget, event->keyval == GDK_KEY_Up ? GTK_DIR_UP : GTK_DIR_DOWN);
    if (event->keyval == GDK_KEY_Right) {
        GtkWindow *window = GTK_WINDOW(gtk_widget_get_toplevel(branch->owner->button));
        GtkWidget *focus = gtk_window_get_focus(window);
        MenuRow *row = focus ? g_object_get_data(G_OBJECT(focus), "tarbo-menu-row") : NULL;
        if (row && row->branch == branch && row->submenu) {
            row_clicked(GTK_BUTTON(focus), row);
            if (branch->child && branch->child->first_row)
                gtk_widget_grab_focus(branch->child->first_row);
            return GDK_EVENT_STOP;
        }
    }
    return GDK_EVENT_PROPAGATE;
}

/* Anchor the first level below its title and subsequent levels beside their row. */
static MenuBranch *open_branch(HoverMenu *owner, MenuBranch *parent, GtkWidget *anchor,
                               GMenuModel *model)
{
    MenuBranch *branch = g_new0(MenuBranch, 1);
    branch->owner = owner;
    branch->parent = parent;
    branch->anchor = anchor;
    branch->popover = g_object_ref_sink(gtk_popover_new(anchor));
    gtk_popover_set_modal(GTK_POPOVER(branch->popover), FALSE);
    gtk_popover_set_position(GTK_POPOVER(branch->popover), parent ? GTK_POS_RIGHT : GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(branch->popover), "tarbo-hover-menu");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_set_border_width(GTK_CONTAINER(box), 4);
    GtkWidget *contents = parent ? box : make_dropdown_scroll(box);
    gtk_container_add(GTK_CONTAINER(branch->popover), contents);
    gboolean has_rows = FALSE;
    append_model(GTK_BOX(box), branch, model, &has_rows);

    gtk_widget_add_events(branch->popover, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(branch->popover, "enter-notify-event", G_CALLBACK(branch_enter), branch);
    g_signal_connect(branch->popover, "leave-notify-event", G_CALLBACK(pointer_leave), owner);
    g_signal_connect(branch->popover, "key-press-event", G_CALLBACK(branch_key_pressed), branch);
    gtk_widget_show_all(contents);
    if (!parent)
        size_dropdown(anchor, GTK_SCROLLED_WINDOW(contents), box);
    gtk_popover_popup(GTK_POPOVER(branch->popover));
    return branch;
}

/* Reuse the open dropdown or switch from another toolbar title. */
static void open_title_menu(HoverMenu *menu)
{
    cancel_timeout(&menu->leave_timeout);
    if (menu->root)
        return;

    GtkWidget *toolbar = gtk_widget_get_parent(menu->button);
    g_autoptr(GList) siblings = gtk_container_get_children(GTK_CONTAINER(toolbar));
    for (GList *item = siblings; item; item = item->next) {
        HoverMenu *other = g_object_get_data(G_OBJECT(item->data), HOVER_MENU_KEY);
        if (other && other != menu)
            close_hover(other);
    }
    menu->root = open_branch(menu, NULL, menu->button, menu->model);
}

/* Open the same dropdown when the pointer enters the title. */
static gboolean title_enter(GtkWidget *button, GdkEventCrossing *event, gpointer data)
{
    (void)button;
    if (is_hover(event))
        open_title_menu(data);
    return GDK_EVENT_PROPAGATE;
}

/* Keep the same dropdown open on click, and focus its first row for keyboard use. */
static void title_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    HoverMenu *menu = data;
    open_title_menu(menu);
    g_autoptr(GdkEvent) event = gtk_get_current_event();
    if ((!event || event->type == GDK_KEY_PRESS || event->type == GDK_KEY_RELEASE) &&
        menu->root->first_row)
        gtk_widget_grab_focus(menu->root->first_row);
}

/* Allow dismissal or entry with the keyboard while focus is on the title. */
static gboolean title_key_pressed(GtkWidget *button, GdkEventKey *event, gpointer data)
{
    (void)button;
    HoverMenu *menu = data;
    if (event->keyval == GDK_KEY_Escape && menu->root) {
        close_hover(menu);
        return GDK_EVENT_STOP;
    }
    if (event->keyval == GDK_KEY_Down) {
        open_title_menu(menu);
        if (menu->root->first_row)
            gtk_widget_grab_focus(menu->root->first_row);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

/* Release every open popup when its toolbar button is destroyed. */
static void title_destroyed(GtkWidget *button, gpointer data)
{
    (void)button;
    close_hover(data);
}

/* Release the model after the button and its popovers have been destroyed. */
static void free_hover(gpointer data)
{
    HoverMenu *menu = data;
    g_object_unref(menu->model);
    g_free(menu);
}

/* Attach the shared hover and click dropdown to a toolbar title. */
void hover_menu_attach(GtkWidget *button, GMenuModel *model)
{
    HoverMenu *menu = g_new0(HoverMenu, 1);
    menu->button = button;
    menu->model = g_object_ref(model);
    g_object_set_data_full(G_OBJECT(button), HOVER_MENU_KEY, menu, free_hover);
    gtk_widget_add_events(button, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(button, "enter-notify-event", G_CALLBACK(title_enter), menu);
    g_signal_connect(button, "leave-notify-event", G_CALLBACK(pointer_leave), menu);
    g_signal_connect(button, "clicked", G_CALLBACK(title_clicked), menu);
    g_signal_connect(button, "key-press-event", G_CALLBACK(title_key_pressed), menu);
    g_signal_connect(button, "destroy", G_CALLBACK(title_destroyed), menu);
}
