// A mouse and a keyboard for a Wayland desktop, as a person uses them: one pointer and one keyboard that stay for
// the whole session (a button or key can be held across commands). wlroots desktops (sway): the virtual pointer and
// keyboard protocols; KDE (KWin): its fake input. Commands on stdin, one a line; each is answered "ok" once the
// compositor has it (or "error ..."):
//   move X Y            the pointer to X,Y of the output (the size given at start)
//   rel DX DY           relative motion
//   down|up BUTTON      left, right or middle
//   wheel STEPS         vertical wheel, notches (positive: towards the user)
//   hwheel STEPS        horizontal wheel
//   key COMBO           press and release, e.g. Return, ctrl+z, ctrl+shift+Tab, F5
//   keydown|keyup NAME  hold or release one key
//   type TEXT           the rest of the line, character by character
//   sleep MS
// usage: desk_input WIDTH HEIGHT
#define _GNU_SOURCE
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "fake-input-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static struct zwlr_virtual_pointer_manager_v1 *pointer_manager;
static struct zwp_virtual_keyboard_manager_v1 *keyboard_manager;
static struct org_kde_kwin_fake_input *fake;
static uint32_t fake_version;
static struct wl_seat *seat;
static struct wl_display *display;
static struct zwlr_virtual_pointer_v1 *pointer;
static struct zwp_virtual_keyboard_v1 *keyboard;
static struct xkb_keymap *keymap;
static struct xkb_state *state;
static int width, height;

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    if (!strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name))
        pointer_manager = wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
    else if (!strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name))
        keyboard_manager = wl_registry_bind(registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    else if (!strcmp(interface, org_kde_kwin_fake_input_interface.name)) {
        fake_version = version < 6 ? version : 6;
        fake = wl_registry_bind(registry, name, &org_kde_kwin_fake_input_interface, fake_version);
    } else if (!strcmp(interface, wl_seat_interface.name) && seat == NULL)
        seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
}
static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {}
static const struct wl_registry_listener registry_listener = {global, global_remove};

static uint32_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

// ---- the two ways in
static void pointer_to(int x, int y) {
    if (pointer) {
        zwlr_virtual_pointer_v1_motion_absolute(pointer, now(), x, y, width, height);
        zwlr_virtual_pointer_v1_frame(pointer);
    } else {
        org_kde_kwin_fake_input_pointer_motion_absolute(fake, wl_fixed_from_int(x), wl_fixed_from_int(y));
    }
}

static void pointer_by(int dx, int dy) {
    if (pointer) {
        zwlr_virtual_pointer_v1_motion(pointer, now(), wl_fixed_from_int(dx), wl_fixed_from_int(dy));
        zwlr_virtual_pointer_v1_frame(pointer);
    } else {
        org_kde_kwin_fake_input_pointer_motion(fake, wl_fixed_from_int(dx), wl_fixed_from_int(dy));
    }
}

static void pointer_button(int code, int down) {
    if (pointer) {
        zwlr_virtual_pointer_v1_button(pointer, now(), code,
                                       down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
        zwlr_virtual_pointer_v1_frame(pointer);
    } else {
        org_kde_kwin_fake_input_button(fake, code, down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    }
}

static void wheel(enum wl_pointer_axis axis, int steps) {
    if (pointer) {
        zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
        zwlr_virtual_pointer_v1_axis_discrete(pointer, now(), axis, wl_fixed_from_int(15 * steps), steps);
        zwlr_virtual_pointer_v1_frame(pointer);
    } else {
        org_kde_kwin_fake_input_axis(fake, axis, wl_fixed_from_int(15 * steps));
    }
}

static void send_modifiers(void) {
    zwp_virtual_keyboard_v1_modifiers(keyboard, xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED),
                                      xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED),
                                      xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED),
                                      xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE));
}

static void press(xkb_keycode_t code, int down) {
    if (!keyboard && fake_version >= 6) {
        // (KWin: by keysym, the key's first level)
        const xkb_keysym_t *syms;
        if (xkb_keymap_key_get_syms_by_level(keymap, code, 0, 0, &syms) > 0)
            org_kde_kwin_fake_input_keyboard_keysym(fake, syms[0],
                                                    down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
        return;
    }
    if (keyboard) {
        zwp_virtual_keyboard_v1_key(keyboard, now(), code - 8,
                                    down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
        xkb_state_update_key(state, code, down ? XKB_KEY_DOWN : XKB_KEY_UP);
        send_modifiers();
    } else {
        org_kde_kwin_fake_input_keyboard_key(fake, code - 8,
                                             down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    }
}

// ---- keys by name, on a US layout
// the key giving a keysym, and whether it needs Shift (level 2)
static xkb_keycode_t find_key(xkb_keysym_t sym, int *shift) {
    for (xkb_keycode_t code = xkb_keymap_min_keycode(keymap); code <= xkb_keymap_max_keycode(keymap); ++code) {
        for (int level = 0; level < 2; ++level) {
            const xkb_keysym_t *syms;
            const int count = xkb_keymap_key_get_syms_by_level(keymap, code, 0, level, &syms);
            for (int index = 0; index < count; ++index) {
                if (syms[index] == sym) {
                    *shift = level;
                    return code;
                }
            }
        }
    }
    return 0;
}

static xkb_keysym_t named(const char *name) {
    if (!strcasecmp(name, "ctrl") || !strcasecmp(name, "control")) return XKB_KEY_Control_L;
    if (!strcasecmp(name, "shift")) return XKB_KEY_Shift_L;
    if (!strcasecmp(name, "alt")) return XKB_KEY_Alt_L;
    if (!strcasecmp(name, "super") || !strcasecmp(name, "meta")) return XKB_KEY_Super_L;
    if (!strcasecmp(name, "enter")) return XKB_KEY_Return;
    if (!strcasecmp(name, "esc")) return XKB_KEY_Escape;
    xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
    if (sym == XKB_KEY_NoSymbol) sym = xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
    return sym;
}

static int hold(const char *name, int down) {
    int shift = 0;
    const xkb_keycode_t code = find_key(named(name), &shift);
    if (code == 0) return 0;
    press(code, down);
    return 1;
}

static int combo(char *text) {
    char *names[8];
    int count = 0;
    for (char *part = strtok(text, "+"); part != NULL && count < 8; part = strtok(NULL, "+")) names[count++] = part;
    if (count == 0) return 0;
    int shift = 0;
    const xkb_keycode_t last = find_key(named(names[count - 1]), &shift);
    if (last == 0) return 0;
    for (int index = 0; index < count - 1; ++index)
        if (!hold(names[index], 1)) return 0;
    press(last, 1);
    press(last, 0);
    for (int index = count - 2; index >= 0; --index) hold(names[index], 0);
    return 1;
}

static int type_text(const char *text) {
    while (*text) {
        // one UTF-8 character
        unsigned char lead = (unsigned char)*text;
        uint32_t point = lead;
        int length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        if (length > 1) {
            point = lead & (0xff >> (length + 1));
            for (int index = 1; index < length; ++index) point = (point << 6) | ((unsigned char)text[index] & 0x3f);
        }
        text += length;
        const xkb_keysym_t sym = xkb_utf32_to_keysym(point);
        if (!keyboard && fake_version >= 6) {
            // (KWin types any character by its keysym, whatever its layout)
            org_kde_kwin_fake_input_keyboard_keysym(fake, sym, WL_KEYBOARD_KEY_STATE_PRESSED);
            org_kde_kwin_fake_input_keyboard_keysym(fake, sym, WL_KEYBOARD_KEY_STATE_RELEASED);
        } else {
            int shift = 0;
            const xkb_keycode_t code = find_key(sym, &shift);
            if (code == 0) return 0;
            if (shift) hold("shift", 1);
            press(code, 1);
            press(code, 0);
            if (shift) hold("shift", 0);
        }
        wl_display_flush(display);
        usleep(8000);
    }
    return 1;
}

static int button_code(const char *name) {
    if (!strcmp(name, "left")) return BTN_LEFT;
    if (!strcmp(name, "right")) return BTN_RIGHT;
    if (!strcmp(name, "middle")) return BTN_MIDDLE;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: desk_input WIDTH HEIGHT\n");
        return 2;
    }
    width = atoi(argv[1]);
    height = atoi(argv[2]);
    display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "no Wayland display\n");
        return 1;
    }
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    const struct xkb_rule_names names = {"evdev", "pc105", "us", "", ""};
    keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    state = xkb_state_new(keymap);
    if (pointer_manager && keyboard_manager && seat) {
        pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pointer_manager, seat);
        keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(keyboard_manager, seat);
        char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
        const size_t size = strlen(text) + 1;
        const int fd = memfd_create("keymap", MFD_CLOEXEC);
        if (fd < 0 || write(fd, text, size) != (ssize_t)size) return 1;
        zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
    } else if (fake && fake_version >= 4) {
        org_kde_kwin_fake_input_authenticate(fake, "ForeverTAS session test", "uses the app like a person");
    } else {
        fprintf(stderr, "the compositor has no virtual pointer and keyboard, nor KWin's fake input\n");
        return 1;
    }
    wl_display_roundtrip(display);

    char line[4096];
    setvbuf(stdout, NULL, _IOLBF, 0);
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        int a, b, done = 1;
        char word[64];
        if (sscanf(line, "move %d %d", &a, &b) == 2) {
            pointer_to(a, b);
        } else if (sscanf(line, "rel %d %d", &a, &b) == 2) {
            pointer_by(a, b);
        } else if (sscanf(line, "down %63s", word) == 1 && button_code(word)) {
            pointer_button(button_code(word), 1);
        } else if (sscanf(line, "up %63s", word) == 1 && button_code(word)) {
            pointer_button(button_code(word), 0);
        } else if (sscanf(line, "wheel %d", &a) == 1) {
            wheel(WL_POINTER_AXIS_VERTICAL_SCROLL, a);
        } else if (sscanf(line, "hwheel %d", &a) == 1) {
            wheel(WL_POINTER_AXIS_HORIZONTAL_SCROLL, a);
        } else if (!strncmp(line, "key ", 4)) {
            done = combo(line + 4);
        } else if (sscanf(line, "keydown %63s", word) == 1) {
            done = hold(word, 1);
        } else if (sscanf(line, "keyup %63s", word) == 1) {
            done = hold(word, 0);
        } else if (!strncmp(line, "type ", 5)) {
            done = type_text(line + 5);
        } else if (sscanf(line, "sleep %d", &a) == 1) {
            usleep(a * 1000);
        } else {
            done = 0;
        }
        if (wl_display_roundtrip(display) < 0) {
            printf("error the compositor went away\n");
            return 1;
        }
        printf(done ? "ok\n" : "error %s\n", line);
    }
    return 0;
}
