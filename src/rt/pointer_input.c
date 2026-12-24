#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "pointer_input.h"

#include "input_config.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCRIPT_HEADER "# psp-recomp mouse script v1"
#define SCRIPT_MAX_EVENTS 256
#define SCRIPT_MAX_BYTES (64u * 1024u)
#define FRAME_UNITS_W 480.0f
#define FRAME_UNITS_H 272.0f

typedef enum EventKind { EVENT_MOVE, EVENT_PRESS, EVENT_WHEEL } EventKind;

typedef struct ScriptEvent {
    uint32_t present;
    EventKind kind;
    float x, y;
    uint32_t button;
    int notches;
} ScriptEvent;

static SrPointerHandler s_handler;
static int s_enabled = -1;
static int s_seen_event;
static int s_used;
static uint32_t s_press_count;
static SrPointerState s_state;
static float s_wheel;
static ScriptEvent s_events[SCRIPT_MAX_EVENTS];
static int s_event_count;
static int s_event_next;

void sr_pointer_set_handler(SrPointerHandler handler) {
    s_handler = handler;
}

void sr_pointer_set_enabled(int enabled) {
    s_enabled = enabled;
}

int sr_pointer_active(void) {
    const char *override;
    if (!s_handler) return 0;
    override = getenv("SR_POINTER");
    if (override && override[0]) return strcmp(override, "0") != 0;
    if (s_enabled >= 0) return s_enabled;
    return sr_input_pointer_enabled();
}

int sr_pointer_used(void) {
    return s_used;
}

uint32_t sr_pointer_press_count(void) {
    return s_press_count;
}

void sr_pointer_note_pad_read(void) {
    s_state.pad_reads++;
}

void sr_pointer_host_motion(
    int inside, float u, float v, uint32_t frame_w, uint32_t frame_h) {
    s_state.inside = inside;
    s_state.u = u;
    s_state.v = v;
    s_state.frame_w = frame_w;
    s_state.frame_h = frame_h;
    s_state.moved = 1;
    s_seen_event = 1;
}

void sr_pointer_host_press(uint32_t button) {
    s_state.presses |= button;
    s_press_count++;
    s_seen_event = 1;
    s_used = 1;
}

void sr_pointer_host_wheel(float notches) {
    if (!isfinite(notches)) return;
    s_wheel += notches;
    s_seen_event = 1;
    s_used = 1;
}

void sr_pointer_host_clear(void) {
    s_state.presses = 0;
    s_state.moved = 0;
    s_wheel = 0.0f;
}

static int script_error(char *error, size_t error_size, int line, const char *message) {
    if (error && error_size) snprintf(error, error_size, "line %d: %s", line, message);
    return 0;
}

int sr_pointer_script_parse(const char *text, char *error, size_t error_size) {
    int saw_header = 0;
    int line_number = 0;
    uint32_t last_present = 0;

    s_event_count = 0;
    s_event_next = 0;
    if (!text) return script_error(error, error_size, 0, "missing text");
    while (*text) {
        char line[160];
        size_t length = strcspn(text, "\n");
        const char *next = text + length + (text[length] == '\n');
        ScriptEvent event = {0};
        char kind[16];
        char extra;
        int consumed = 0;

        line_number++;
        if (length >= sizeof(line))
            return script_error(error, error_size, line_number, "line is too long");
        memcpy(line, text, length);
        line[length] = '\0';
        text = next;
        line[strcspn(line, "\r")] = '\0';
        if (line[strspn(line, " \t")] == '\0') continue;
        if (line[0] == '#') {
            if (strcmp(line, SCRIPT_HEADER) == 0) saw_header = 1;
            continue;
        }
        if (line[strspn(line, " \t")] == '-' ||
            sscanf(line, "%u %15s %n", &event.present, kind, &consumed) < 2)
            return script_error(error, error_size, line_number, "expected <present> <event>");
        if (strcmp(kind, "move") == 0) {
            event.kind = EVENT_MOVE;
            if (sscanf(line + consumed, "%f %f %c", &event.x, &event.y, &extra) != 2 ||
                !(event.x >= 0.0f && event.x < FRAME_UNITS_W) ||
                !(event.y >= 0.0f && event.y < FRAME_UNITS_H))
                return script_error(
                    error, error_size, line_number, "expected move <0..479> <0..271>");
        } else if (strcmp(kind, "wheel") == 0) {
            event.kind = EVENT_WHEEL;
            if (sscanf(line + consumed, "%d %c", &event.notches, &extra) != 1 ||
                event.notches == 0 || abs(event.notches) > 100)
                return script_error(error, error_size, line_number, "expected wheel <notches>");
        } else if (strcmp(kind, "left") == 0 || strcmp(kind, "right") == 0) {
            event.kind = EVENT_PRESS;
            event.button = kind[0] == 'l' ? SR_POINTER_LEFT : SR_POINTER_RIGHT;
            if (line[consumed])
                return script_error(error, error_size, line_number, "unexpected argument");
        } else {
            return script_error(error, error_size, line_number, "unknown event");
        }
        if (event.present < last_present)
            return script_error(error, error_size, line_number, "events must be ordered");
        if (s_event_count == SCRIPT_MAX_EVENTS)
            return script_error(error, error_size, line_number, "too many events");
        last_present = event.present;
        s_events[s_event_count++] = event;
    }
    if (!saw_header) {
        s_event_count = 0;
        return script_error(error, error_size, 1, "missing '" SCRIPT_HEADER "' header");
    }
    return 1;
}

int sr_pointer_script_load(const char *path, char *error, size_t error_size) {
    char *text;
    size_t bytes;
    int ok;
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (error && error_size) snprintf(error, error_size, "cannot open %s", path);
        return 0;
    }
    text = (char *)malloc(SCRIPT_MAX_BYTES + 1u);
    if (!text) {
        fclose(file);
        if (error && error_size) snprintf(error, error_size, "out of memory");
        return 0;
    }
    bytes = fread(text, 1, SCRIPT_MAX_BYTES + 1u, file);
    ok = !ferror(file) && bytes <= SCRIPT_MAX_BYTES && !memchr(text, '\0', bytes);
    fclose(file);
    if (ok) {
        text[bytes] = '\0';
        ok = sr_pointer_script_parse(text, error, error_size);
    } else if (error && error_size) {
        snprintf(error, error_size, "%s is unreadable, too large or not text", path);
    }
    free(text);
    return ok;
}

static void apply_script(uint32_t present) {
    while (s_event_next < s_event_count && s_events[s_event_next].present <= present) {
        const ScriptEvent *event = &s_events[s_event_next++];
        switch (event->kind) {
        case EVENT_MOVE:
            sr_pointer_host_motion(
                1, event->x / FRAME_UNITS_W, event->y / FRAME_UNITS_H, 0u, 0u);
            break;
        case EVENT_PRESS: sr_pointer_host_press(event->button); break;
        case EVENT_WHEEL: sr_pointer_host_wheel((float)event->notches); break;
        }
    }
}

uint32_t sr_pointer_sample(uint32_t present, uint32_t buttons) {
    apply_script(present);
    if (!s_seen_event) return buttons;
    if (!sr_pointer_active()) {
        sr_pointer_host_clear();
        return buttons;
    }
    s_state.wheel = (int)s_wheel;
    s_wheel -= (float)s_state.wheel;
    buttons = s_handler(&s_state, buttons);
    s_state.presses = 0;
    s_state.moved = 0;
    s_state.wheel = 0;
    return buttons;
}

void sr_pointer_reset_for_test(void) {
    s_handler = NULL;
    s_enabled = -1;
    s_seen_event = 0;
    s_used = 0;
    memset(&s_state, 0, sizeof(s_state));
    s_wheel = 0.0f;
    s_event_count = 0;
    s_event_next = 0;
}
