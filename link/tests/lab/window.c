#include <gtk/gtk.h>
#include <stdio.h>

static gboolean draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    static int frame;
    cairo_set_source_rgb(cr, .1, .2, .5);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 1, .8, .1);
    cairo_rectangle(cr, (frame++ * 8) % 560, 200, 80, 80);
    cairo_fill(cr);
    static gboolean ready;
    if (!ready && frame >= 2 && gtk_widget_get_allocated_width(widget) == 640 &&
        gtk_widget_get_allocated_height(widget) == 480)
        ready = g_file_set_contents("/work/ready", "", 0, NULL);
    return TRUE;
}

static gboolean tick(gpointer widget) {
    // Headless Sway loses both seat capabilities between control sessions.
    // Acknowledge this worker only after GTK has bound both new devices.
    if (g_file_test("/work/check-input", G_FILE_TEST_EXISTS)) {
        GdkDisplay *display = gtk_widget_get_display(widget);
        gdk_display_sync(display);  // Drain capability changes from the previous worker.
        GdkSeat *seat = gdk_display_get_default_seat(display);
        if (gdk_seat_get_pointer(seat) && gdk_seat_get_keyboard(seat)) {
            gdk_display_sync(display);  // Let Sway process GTK's device bindings.
            if (remove("/work/check-input") == 0)
                puts("INPUT ready");
        }
    }
    gtk_widget_queue_draw(widget);
    return G_SOURCE_CONTINUE;
}

static gboolean event(GtkWidget *widget, GdkEvent *e, gpointer data) {
    switch (e->type) {
    case GDK_BUTTON_PRESS:
    case GDK_BUTTON_RELEASE:
        printf("BUTTON %s %u %.0f %.0f\n", e->type == GDK_BUTTON_PRESS ? "down" : "up",
               e->button.button, e->button.x, e->button.y);
        return TRUE;
    case GDK_KEY_PRESS:
    case GDK_KEY_RELEASE:
        printf("KEY %s %s %u\n", e->type == GDK_KEY_PRESS ? "down" : "up",
               gdk_keyval_name(e->key.keyval), e->key.state);
        return TRUE;
    case GDK_MOTION_NOTIFY:
        printf("MOVE %.0f %.0f\n", e->motion.x, e->motion.y);
        return TRUE;
    case GDK_SCROLL:
        printf("SCROLL %g %g\n", e->scroll.delta_x, e->scroll.delta_y);
        return TRUE;
    default:
        return FALSE;
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    gtk_init(&argc, &argv);
    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_widget_add_events(window, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                          GDK_POINTER_MOTION_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(window, "event", G_CALLBACK(event), NULL);
    g_signal_connect(window, "draw", G_CALLBACK(draw), NULL);
    gtk_window_fullscreen(GTK_WINDOW(window));
    gtk_widget_show_all(window);
    g_timeout_add(33, tick, window);
    gtk_main();
    return 0;
}
