#include "auth.h"
#include <glib/gi18n.h>
#include "surface.h"
#include <SDL3/SDL.h>
#include <fontconfig/fontconfig.h>
#include <locale.h>

#define PIN_LENGTH 6
#define IDLE_US (6500 * G_TIME_SPAN_MILLISECOND)

typedef struct {
    GtkApplication *app;
    GtkWidget *window, *clock, *date, *revealer, *stack;
    GtkWidget *row, *entry, *eye, *submit, *password_feedback;
    GtkWidget *pin_card, *pin_feedback, *erase_label, *erase_icon;
    GtkWidget *digits[PIN_LENGTH], *prompts[10];
    GlassSurface *surface;
    const char *username, *socket_path;
    char **command;
    gboolean preview, pin_enabled, pin_mode, busy, animated, sdl;
    guint timer;
    gint64 last_input;
    char pin[PIN_LENGTH + 1];
    unsigned pin_length;
    SDL_Gamepad *pad;
    gboolean active_axes[SDL_GAMEPAD_AXIS_COUNT];
    float glass_opacity;
} Greeter;

static void reveal(Greeter *state, gboolean focus) {
    state->last_input = g_get_monotonic_time();
    gtk_revealer_set_reveal_child(GTK_REVEALER(state->revealer), TRUE);
    if (focus && !state->pin_mode && !state->busy) gtk_widget_grab_focus(state->entry);
}

static void update_pin(Greeter *state) {
    for (unsigned i = 0; i < PIN_LENGTH; i++) {
        if (i < state->pin_length) gtk_widget_add_css_class(state->digits[i], "filled");
        else gtk_widget_remove_css_class(state->digits[i], "filled");
    }
    gtk_label_set_text(GTK_LABEL(state->erase_label), state->pin_length ? _("Delete") : _("Back"));
}

static void entry_changed(GtkEditable *entry G_GNUC_UNUSED, Greeter *state) {
    gtk_widget_set_visible(state->password_feedback, FALSE);
    state->last_input = g_get_monotonic_time();
}

static void set_password_visible(Greeter *state, gboolean visible) {
    gtk_entry_set_visibility(GTK_ENTRY(state->entry), visible);
    gtk_button_set_icon_name(GTK_BUTTON(state->eye),
                             visible ? "view-conceal-symbolic" : "view-reveal-symbolic");
    gtk_widget_set_tooltip_text(state->eye, visible ? _("Hide password") : _("Show password"));
    gtk_accessible_update_property(GTK_ACCESSIBLE(state->eye), GTK_ACCESSIBLE_PROPERTY_LABEL,
        visible ? _("Hide password") : _("Show password"), -1);
    entry_changed(GTK_EDITABLE(state->entry), state);
}

static void switch_input(Greeter *state, gboolean pin) {
    if (state->busy) return;
    state->pin_mode = pin;
    state->pin_length = 0;
    memset(state->pin, 0, sizeof(state->pin));
    gtk_editable_set_text(GTK_EDITABLE(state->entry), "");
    set_password_visible(state, FALSE);
    gtk_widget_set_visible(state->pin_feedback, FALSE);
    update_pin(state);
    gtk_stack_set_visible_child_name(GTK_STACK(state->stack), pin ? "pin" : "password");
    reveal(state, !pin);
}

static GtkWidget *feedback(Greeter *state) {
    return state->pin_mode ? state->pin_feedback : state->password_feedback;
}

static void auth_finished(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
    Greeter *state = data;
    const char *error = g_task_propagate_pointer(G_TASK(result), NULL);
    if (!error) {
        g_application_quit(G_APPLICATION(state->app));
        return;
    }
    state->busy = FALSE;
    gtk_widget_set_sensitive(state->stack, TRUE);
    reveal(state, !state->pin_mode);
    gtk_label_set_text(GTK_LABEL(feedback(state)), error);
    gtk_widget_set_visible(feedback(state), TRUE);
}

static void auth_thread(GTask *task, gpointer object G_GNUC_UNUSED,
                        gpointer secret, GCancellable *cancellable G_GNUC_UNUSED) {
    Greeter *state = g_task_get_source_tag(task);
    const char *error = state->preview
        ? (g_str_equal(secret, "123456") ? NULL : _("That did not work. Try again."))
        : greeter_login(state->socket_path, state->username, secret, state->pin_mode, state->command);
    explicit_bzero(secret, strlen(secret));
    g_task_return_pointer(task, (gpointer)error, NULL);
}

static void authenticate(Greeter *state, const char *credential) {
    if (state->busy || !credential || !*credential) return;
    g_autoptr(GTask) task = g_task_new(NULL, NULL, auth_finished, state);
    g_task_set_source_tag(task, state);
    g_task_set_task_data(task, g_strdup(credential), g_free);
    state->busy = TRUE;
    gtk_editable_set_text(GTK_EDITABLE(state->entry), "");
    set_password_visible(state, FALSE);
    memset(state->pin, 0, sizeof(state->pin));
    state->pin_length = 0;
    update_pin(state);
    gtk_widget_set_sensitive(state->stack, FALSE);
    gtk_label_set_text(GTK_LABEL(feedback(state)), _("Signing in…"));
    gtk_widget_set_visible(feedback(state), TRUE);
    g_task_run_in_thread(task, auth_thread);
}

static void submit(GtkWidget *widget G_GNUC_UNUSED, Greeter *state) {
    authenticate(state, gtk_editable_get_text(GTK_EDITABLE(state->entry)));
}

static void show_secret(GtkButton *button G_GNUC_UNUSED, Greeter *state) {
    set_password_visible(state, !gtk_entry_get_visibility(GTK_ENTRY(state->entry)));
    gtk_widget_grab_focus(state->entry);
}

static gboolean release_prompt(gpointer data) {
    GtkWidget *icon = data;
    gtk_widget_remove_css_class(icon, "pressed");
    g_object_set_data(G_OBJECT(icon), "press-timer", NULL);
    return G_SOURCE_REMOVE;
}

static void press_prompt(Greeter *state, GtkWidget *icon) {
    if (!state->animated) return;
    guint timer = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(icon), "press-timer"));
    if (timer) g_source_remove(timer);
    gtk_widget_add_css_class(icon, "pressed");
    timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 140, release_prompt,
                               g_object_ref(icon), g_object_unref);
    g_object_set_data(G_OBJECT(icon), "press-timer", GUINT_TO_POINTER(timer));
}

static void enter_digit(Greeter *state, char digit) {
    if (state->busy || state->pin_length >= PIN_LENGTH) return;
    press_prompt(state, state->prompts[digit - '0']);
    gtk_widget_set_visible(state->pin_feedback, FALSE);
    state->pin[state->pin_length++] = digit;
    state->pin[state->pin_length] = 0;
    update_pin(state);
    if (state->pin_length == PIN_LENGTH) authenticate(state, state->pin);
}

static void digit_clicked(GtkWidget *button, Greeter *state) {
    enter_digit(state, '0' + GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "digit")));
}

static void erase(GtkWidget *button G_GNUC_UNUSED, Greeter *state) {
    if (state->busy) return;
    press_prompt(state, state->erase_icon);
    if (state->pin_length == 0) switch_input(state, FALSE);
    else {
        state->pin[--state->pin_length] = 0;
        update_pin(state);
    }
}

static void motion(GtkEventControllerMotion *controller G_GNUC_UNUSED,
                   double x G_GNUC_UNUSED, double y G_GNUC_UNUSED, Greeter *state) {
    reveal(state, FALSE);
}

static void insert_character(Greeter *state, gunichar character) {
    char text[7] = {0};
    g_unichar_to_utf8(character, text);
    GtkEditable *entry = GTK_EDITABLE(state->entry);
    int position = g_utf8_strlen(gtk_editable_get_text(entry), -1);
    gtk_editable_insert_text(entry, text, -1, &position);
    gtk_editable_set_position(entry, position);
}

static gboolean key_pressed(GtkEventControllerKey *controller G_GNUC_UNUSED,
                            guint key, guint code G_GNUC_UNUSED,
                            GdkModifierType modifiers, Greeter *state) {
    if (state->busy) return GDK_EVENT_STOP;
    gboolean hidden = !gtk_revealer_get_reveal_child(GTK_REVEALER(state->revealer));
    reveal(state, FALSE);
    gunichar character = gdk_keyval_to_unicode(key);
    if (state->pin_mode) {
        if (key == GDK_KEY_Escape) switch_input(state, FALSE);
        else if (key == GDK_KEY_BackSpace) erase(NULL, state);
        else if (character >= '0' && character <= '9') enter_digit(state, character);
        else if (!(modifiers & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) &&
                 g_unichar_isgraph(character)) {
            switch_input(state, FALSE);
            insert_character(state, character);
        } else return GDK_EVENT_PROPAGATE;
        return GDK_EVENT_STOP;
    }
    GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(state->window));
    if (hidden || focused == NULL || focused == state->window) {
        gtk_widget_grab_focus(state->entry);
        if (!(modifiers & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) && g_unichar_isprint(character)) {
            insert_character(state, character);
        } else if (key == GDK_KEY_Return && !hidden) {
            submit(NULL, state);
        }
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static void set_glyph(GtkWidget *image, const char *family, const char *prefix, const char *suffix) {
    g_autofree char *file = g_strdup_printf(GREETER_DATA "/kenney/%s/%s_%s.svg", family, prefix, suffix);
    gtk_image_set_from_file(GTK_IMAGE(image), file);
}

static void gamepad_icons(Greeter *state) {
    static const struct {
        const char *family, *prefix;
        const char *west, *east, *north, *lt, *rt, *lb, *rb;
    } glyphs[] = {
        {"deck", "steamdeck", "button_x", "button_b", "button_y", "button_l2", "button_r2", "button_l1", "button_r1"},
        {"xbox", "xbox", "button_x", "button_b", "button_y", "lt", "rt", "lb", "rb"},
        {"playstation", "playstation", "button_square", "button_circle", "button_triangle",
         "trigger_l2", "trigger_r2", "trigger_l1", "trigger_r1"},
    };
    unsigned index = 0;
    if (state->pad) {
        SDL_GamepadType type = SDL_GetRealGamepadType(state->pad);
        if (type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5) index = 2;
        else if (SDL_GetGamepadVendor(state->pad) != 0x28de) index = 1;
    }
    const char *suffixes[] = {
        glyphs[index].west, "dpad_up_outline", "dpad_left_outline", "dpad_down_outline", "dpad_right_outline",
        glyphs[index].lt, glyphs[index].rt, glyphs[index].lb, glyphs[index].rb, glyphs[index].north,
    };
    for (int i = 0; i < 10; ++i)
        set_glyph(state->prompts[i], glyphs[index].family, glyphs[index].prefix, suffixes[i]);
    set_glyph(state->erase_icon, glyphs[index].family, glyphs[index].prefix, glyphs[index].east);
}

static void gamepad_button(Greeter *state, SDL_GamepadButton button) {
    if (state->busy) return;
    if (!state->pin_mode) {
        switch_input(state, TRUE);
        return;
    }
    if (button == SDL_GAMEPAD_BUTTON_EAST) {
        erase(NULL, state);
        return;
    }
    const SDL_GamepadButton bindings[] = {
        SDL_GAMEPAD_BUTTON_WEST,
        SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
        SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_INVALID,
        SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_NORTH,
    };
    for (int i = 0; i < 10; i++)
        if (button == bindings[i]) enter_digit(state, '0' + i);
}

static void gamepad_axis(Greeter *state, const SDL_GamepadAxisEvent *axis) {
    if (axis->axis >= SDL_GAMEPAD_AXIS_COUNT) return;
    gboolean active = state->active_axes[axis->axis];
    int magnitude = ABS((int)axis->value);
    state->active_axes[axis->axis] = magnitude > (active ? 10000 : 16000);
    if (state->busy || active || !state->active_axes[axis->axis]) return;

    if (!state->pin_mode) switch_input(state, TRUE);
    else if (axis->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) enter_digit(state, '5');
    else if (axis->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) enter_digit(state, '6');
}

static void poll_gamepad(Greeter *state) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_GAMEPAD_ADDED && !state->pad) {
            state->pad = SDL_OpenGamepad(event.gdevice.which);
            if (state->pad) {
                memset(state->active_axes, 0, sizeof(state->active_axes));
                gamepad_icons(state);
                if (!*gtk_editable_get_text(GTK_EDITABLE(state->entry))) switch_input(state, TRUE);
            }
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED && state->pad &&
                   event.gdevice.which == SDL_GetGamepadID(state->pad)) {
            SDL_CloseGamepad(state->pad);
            state->pad = NULL;
            switch_input(state, FALSE);
        } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && state->pad &&
                   event.gbutton.which == SDL_GetGamepadID(state->pad)) {
            gamepad_button(state, event.gbutton.button);
        } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && state->pad &&
                   event.gaxis.which == SDL_GetGamepadID(state->pad)) {
            gamepad_axis(state, &event.gaxis);
        } else if (event.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN && state->pad &&
                   event.gtouchpad.which == SDL_GetGamepadID(state->pad) && !state->pin_mode) {
            switch_input(state, TRUE);
        }
    }
}

static gboolean tick(gpointer data) {
    Greeter *state = data;
    if (state->sdl) poll_gamepad(state);
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree char *time = g_date_time_format(now, "%H:%M");
    if (g_strcmp0(gtk_label_get_text(GTK_LABEL(state->clock)), time) != 0) {
        g_autofree char *date = g_date_time_format(now, _("%A, %B %-d, %Y"));
        gtk_label_set_text(GTK_LABEL(state->clock), time);
        gtk_label_set_text(GTK_LABEL(state->date), date);
    }
    GtkRevealer *revealer = GTK_REVEALER(state->revealer);
    GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(state->window));
    if (gtk_revealer_get_reveal_child(revealer) && !state->busy && !state->pin_mode &&
        !(focused && gtk_widget_is_ancestor(focused, state->stack)) &&
        !*gtk_editable_get_text(GTK_EDITABLE(state->entry)) &&
        g_get_monotonic_time() - state->last_input > IDLE_US)
        gtk_revealer_set_reveal_child(revealer, FALSE);
    float target = gtk_revealer_get_reveal_child(revealer) ? 1 : 0;
    state->glass_opacity += (target - state->glass_opacity) * (state->animated ? 0.22f : 1);
    gboolean field_focused = !state->pin_mode && focused &&
                             gtk_widget_is_ancestor(focused, state->row);
    float target_y_offset = 0;
    GtkStack *stack = GTK_STACK(state->stack);
    if (gtk_stack_get_transition_running(stack)) {
        GtkWidget *view = gtk_stack_get_visible_child(stack);
        int height;
        gtk_widget_measure(view, GTK_ORIENTATION_VERTICAL, gtk_widget_get_width(state->stack),
                           NULL, &height, NULL, NULL);
        target_y_offset = gtk_widget_get_height(state->stack) - height;
    }
    glass_surface_update(state->surface, state->pin_mode ? state->pin_card : state->row,
                         !state->pin_mode, field_focused, state->glass_opacity, target_y_offset,
                         state->animated);
    return G_SOURCE_CONTINUE;
}

static GtkWidget *label(const char *text, const char *class, float align) {
    GtkWidget *widget = gtk_label_new(text);
    gtk_widget_add_css_class(widget, class);
    gtk_label_set_xalign(GTK_LABEL(widget), align);
    return widget;
}

static GtkWidget *icon_button(const char *icon, const char *title) {
    GtkWidget *button = gtk_button_new_from_icon_name(icon);
    gtk_widget_add_css_class(button, "plain");
    gtk_widget_set_tooltip_text(button, title);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    return button;
}

static GtkWidget *password_view(Greeter *state) {
    GtkWidget *view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    GtkWidget *account = label(state->username, "account", 0);
    gtk_widget_set_margin_start(account, 21);
    gtk_box_append(GTK_BOX(view), account);
    state->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(state->row, "password-row");
    gtk_box_append(GTK_BOX(view), state->row);
    state->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->entry), _("Password"));
    gtk_entry_set_invisible_char(GTK_ENTRY(state->entry), 0x2022);
    gtk_entry_set_visibility(GTK_ENTRY(state->entry), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(state->entry), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_widget_set_hexpand(state->entry, TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(state->entry), 1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(state->entry), GTK_ACCESSIBLE_PROPERTY_LABEL, _("Password"), -1);
    g_signal_connect(state->entry, "activate", G_CALLBACK(submit), state);
    g_signal_connect(state->entry, "changed", G_CALLBACK(entry_changed), state);
    gtk_box_append(GTK_BOX(state->row), state->entry);
    state->eye = icon_button("view-reveal-symbolic", _("Show password"));
    state->submit = icon_button("go-next-symbolic", _("Sign in"));
    gtk_box_append(GTK_BOX(state->row), state->eye);
    gtk_box_append(GTK_BOX(state->row), state->submit);
    g_signal_connect(state->eye, "clicked", G_CALLBACK(show_secret), state);
    g_signal_connect(state->submit, "clicked", G_CALLBACK(submit), state);
    state->password_feedback = label("", "feedback", 0);
    gtk_widget_set_visible(state->password_feedback, FALSE);
    gtk_box_append(GTK_BOX(view), state->password_feedback);
    return view;
}

static GtkWidget *pin_view(Greeter *state) {
    state->pin_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(state->pin_card, "pin");
    gtk_box_append(GTK_BOX(state->pin_card), label(state->username, "account", 0.5));
    GtkWidget *dots = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(dots, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(dots, 8);
    for (unsigned i = 0; i < PIN_LENGTH; i++) {
        state->digits[i] = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(state->digits[i], "dot");
        gtk_box_append(GTK_BOX(dots), state->digits[i]);
    }
    gtk_box_append(GTK_BOX(state->pin_card), dots);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_box_append(GTK_BOX(state->pin_card), grid);
    for (int i = 0; i < 10; i++) {
        GtkWidget *button = gtk_button_new();
        gtk_widget_add_css_class(button, "plain");
        gtk_widget_add_css_class(button, "key");
        char digit[] = {'0' + i, 0};
        GtkWidget *content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
        gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(content), gtk_label_new(digit));
        state->prompts[i] = gtk_image_new();
        gtk_widget_add_css_class(state->prompts[i], "pad-prompt");
        gtk_image_set_pixel_size(GTK_IMAGE(state->prompts[i]), 24);
        gtk_box_append(GTK_BOX(content), state->prompts[i]);
        gtk_button_set_child(GTK_BUTTON(button), content);
        g_object_set_data(G_OBJECT(button), "digit", GINT_TO_POINTER(i));
        g_signal_connect(button, "clicked", G_CALLBACK(digit_clicked), state);
        gtk_grid_attach(GTK_GRID(grid), button, i ? (i-1)%3 : 1, i ? (i-1)/3 : 3, 1, 1);
    }
    GtkWidget *back = gtk_button_new();
    gtk_widget_add_css_class(back, "plain");
    gtk_widget_set_halign(back, GTK_ALIGN_END);
    GtkWidget *action = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    state->erase_icon = gtk_image_new();
    gtk_widget_add_css_class(state->erase_icon, "pad-prompt");
    gtk_image_set_pixel_size(GTK_IMAGE(state->erase_icon), 22);
    state->erase_label = gtk_label_new(_("Back"));
    gtk_box_append(GTK_BOX(action), state->erase_icon);
    gtk_box_append(GTK_BOX(action), state->erase_label);
    gtk_button_set_child(GTK_BUTTON(back), action);
    g_signal_connect(back, "clicked", G_CALLBACK(erase), state);
    gtk_box_append(GTK_BOX(state->pin_card), back);
    state->pin_feedback = label("", "feedback", 0.5);
    gtk_widget_set_visible(state->pin_feedback, FALSE);
    gtk_box_append(GTK_BOX(state->pin_card), state->pin_feedback);
    gamepad_icons(state);
    return state->pin_card;
}

static void activate(GtkApplication *app, Greeter *state) {
    state->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(state->window), _("NixOS · Sign in"));
    gtk_window_set_decorated(GTK_WINDOW(state->window), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(state->window), 1280, 800);
    g_object_get(gtk_widget_get_settings(state->window), "gtk-enable-animations", &state->animated, NULL);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_path(css, GREETER_DATA "/style.css");
    gtk_style_context_add_provider_for_display(gtk_widget_get_display(state->window),
        GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_window_set_child(GTK_WINDOW(state->window), overlay);
    state->clock = label("", "clock", 0);
    state->date = label("", "date", 0);
    gtk_widget_set_margin_start(state->clock, 21);
    gtk_widget_set_margin_start(state->date, 21);
    state->surface = glass_surface_new(GTK_LABEL(state->clock), g_getenv("LIQUID_GREETER_WALLPAPER"));
    gtk_overlay_set_child(GTK_OVERLAY(overlay), glass_surface_widget(state->surface));

    GtkWidget *logo = gtk_image_new_from_file(GREETER_DATA "/nix-snowflake.png");
    gtk_image_set_pixel_size(GTK_IMAGE(logo), 36);
    gtk_widget_set_halign(logo, GTK_ALIGN_START);
    gtk_widget_set_valign(logo, GTK_ALIGN_START);
    gtk_widget_set_margin_start(logo, 56);
    gtk_widget_set_margin_top(logo, 40);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), logo);

    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
    gtk_widget_set_halign(layout, GTK_ALIGN_START);
    gtk_widget_set_valign(layout, GTK_ALIGN_END);
    gtk_widget_set_size_request(layout, 386, -1);
    gtk_widget_set_margin_start(layout, 56);
    gtk_widget_set_margin_bottom(layout, 64);
    gtk_box_append(GTK_BOX(layout), state->clock);
    gtk_box_append(GTK_BOX(layout), state->date);
    state->revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(state->revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
    gtk_revealer_set_transition_duration(GTK_REVEALER(state->revealer), state->animated ? 390 : 0);
    gtk_box_append(GTK_BOX(layout), state->revealer);

    state->stack = gtk_stack_new();
    gtk_stack_set_vhomogeneous(GTK_STACK(state->stack), FALSE);
    gtk_stack_set_interpolate_size(GTK_STACK(state->stack), state->animated);
    gtk_stack_set_transition_type(GTK_STACK(state->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(state->stack), state->animated ? 390 : 0);
    gtk_stack_add_named(GTK_STACK(state->stack), password_view(state), "password");
    gtk_stack_add_named(GTK_STACK(state->stack), pin_view(state), "pin");
    gtk_revealer_set_child(GTK_REVEALER(state->revealer), state->stack);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), layout);

    GtkEventController *pointer = gtk_event_controller_motion_new();
    g_signal_connect(pointer, "motion", G_CALLBACK(motion), state);
    gtk_widget_add_controller(state->window, pointer);
    GtkEventController *keyboard = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keyboard, GTK_PHASE_CAPTURE);
    g_signal_connect(keyboard, "key-pressed", G_CALLBACK(key_pressed), state);
    gtk_widget_add_controller(state->window, keyboard);
    gtk_window_fullscreen(GTK_WINDOW(state->window));
    gtk_window_present(GTK_WINDOW(state->window));
    state->timer = g_timeout_add(33, tick, state);
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    bindtextdomain("liquid-greeter", GREETER_LOCALE);
    bind_textdomain_codeset("liquid-greeter", "UTF-8");
    textdomain("liquid-greeter");
    FcConfigAppFontAddDir(FcConfigGetCurrent(), (const FcChar8 *)GREETER_FONTS);
    Greeter state = {0};
    state.preview = argc == 2 && g_str_equal(argv[1], "--preview");
    state.socket_path = g_getenv("GREETD_SOCK");
    if (!state.preview && (argc < 3 || !state.socket_path || !g_path_is_absolute(argv[2]))) {
        g_printerr("Usage: liquid-greeter --preview | USER /absolute/session-command [ARG...]\n");
        return 2;
    }
    state.username = state.preview ? g_get_user_name() : argv[1];
    state.command = state.preview ? NULL : argv + 2;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    state.pin_enabled = state.preview || g_strcmp0(g_getenv("LIQUID_GREETER_PIN"), "1") == 0;
    state.sdl = state.pin_enabled && SDL_Init(SDL_INIT_GAMEPAD);
    g_autoptr(GtkApplication) app = gtk_application_new("de.lucsoft.LiquidGreeter", G_APPLICATION_NON_UNIQUE);
    state.app = app;
    g_signal_connect(app, "activate", G_CALLBACK(activate), &state);
    char *args[] = {argv[0], NULL};
    int status = g_application_run(G_APPLICATION(app), 1, args);
    if (state.timer) g_source_remove(state.timer);
    if (state.surface) glass_surface_free(state.surface);
    if (state.pad) SDL_CloseGamepad(state.pad);
    SDL_Quit();
    return status;
}
