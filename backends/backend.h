// The interface between the shared Blood code and a platform. A backend implements these eighteen
// functions with the platform's own controls. src/platform.blood declares the same ones.
//
// Everything runs on the main thread. Text is UTF-8 with a length and no trailing NUL, and is only
// valid during the call. Sizes are in points (device-independent pixels).
#pragma once
#include <stddef.h>
#include <stdint.h>

// Code compiled for a phone, a browser or another unknown target would link and then do nothing.
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if !TARGET_OS_OSX
#error "blood-native has no backend for this Apple platform. Only macOS works today."
#endif
#endif

enum {
    BN_COLUMN = 1, // stacks children downwards, starting at the leading edge
    BN_ROW,        // lines children up from the leading edge, centred on each other
    BN_SPACER,     // takes the space that's left in its column or row
    BN_LABEL,      // one line, cut short with an ellipsis
    BN_BUTTON,
    BN_TEXT_FIELD, // one line; takes the width that's left
    BN_CHECKBOX,
    BN_LIST,       // scrolls; each child is one row; takes the width and height that's left
};

enum {
    BN_TEXT = 1,   // text:   label text, button or checkbox title, text field value
    BN_HINT,       // text:   placeholder of a text field
    BN_ENABLED,    // number: 0 or 1, starts at 1
    BN_CHECKED,    // number: 0 or 1, starts at 0
    BN_LOOK,       // number: label: 0 body, 1 title, 2 secondary
    BN_ROLE,       // number: button: 0 normal, 1 the window's default button, 2 destructive
    BN_QUIET,      // number: 0 or 1; 1 draws a button without its frame
    BN_GLASS,      // number: 0 or 1; 1 draws a button, column or row on the platform's translucent
                   //         material. On the column that fills the window it's the window's background.
                   //         Draw it solid where there's no such material, or the user turned it off.
    BN_SPACING,    // number: gap between the children of a column or row, starts at 0
    BN_PADDING,    // number: margin inside a column or row, starts at 0
};

enum {
    BN_QUIT = 1,   // the user closed the window or quit the app; id is 0
    BN_PRESS,      // a button was pressed
    BN_CHANGE,     // the user edited a text field or switched a checkbox
    BN_SUBMIT,     // Return was pressed in a text field
    BN_ANSWER,     // the answer to a request, described further down; id is the answer
};

enum {
    BN_INFO = 0,
    BN_WARNING,
    BN_ERROR,
};

enum {
    BN_PICK_FILE = 1, // one existing file
    BN_PICK_FILES,    // one or more existing files
    BN_PICK_FOLDER,   // one existing folder
    BN_PICK_SAVE,     // where to save a file, which may not exist yet
};

enum {
    BN_LAUNCH_URL = 1, // an http, https or mailto address; the core lets no other through
    BN_LAUNCH_FILE,    // a path
};

typedef struct {
    uint32_t kind;
    uint32_t id;
} BNEvent;

// Creates the app, its standard menus and one hidden window. Returns 0 if there's no display.
uint32_t bn_open(const uint8_t *title, size_t length, uint32_t width, uint32_t height);

// Creates a control. Ids start at 1 and are never reused. It isn't in the window until it's placed.
void bn_create(uint32_t id, uint32_t kind);

// Setting a text field must not move the insertion point more than the new text requires. The core
// only calls these when a value differs from what the control shows, and they must not queue events.
void bn_set_text(uint32_t id, uint32_t property, const uint8_t *text, size_t length);
void bn_set_number(uint32_t id, uint32_t property, uint32_t value);

// Makes a control the child at `index` of `parent`. If it's already there, it moves: `index` counts
// the other children only. Parent 0 is the window, which gets exactly one child, a column that
// fills it. Placing one control must not disturb focus or text in its siblings.
void bn_place(uint32_t parent, uint32_t id, uint32_t index);

// Destroys a control. A parent is always removed before the controls inside it, and each of those
// gets its own call.
void bn_remove(uint32_t id);

// Shows the window once its first content is in place, and gives its first text field the focus.
void bn_show(void);

void bn_focus(uint32_t id);

// Runs the platform's event loop until the user has done something, then returns the oldest event.
// Events that arrive while the platform runs a loop of its own, such as during a window resize,
// wait in a queue.
void bn_wait(BNEvent *event);

// Reads what a control shows right now, not what it showed when the event was queued. The text's
// full length is returned even if it doesn't fit; the core then asks again with a larger buffer.
size_t bn_read_text(uint32_t id, uint8_t *buffer, size_t capacity);
uint32_t bn_read_checked(uint32_t id);

// Closes the window and drops every control. A dialog that's still open goes with it, unanswered.
void bn_close(void);

// Requests: bn_alert, bn_pick, bn_read_clipboard and bn_launch.
//
// Each returns right away and gets exactly one BN_ANSWER event later, however it ends, also when it
// couldn't be started. Answer 0 always means the user cancelled, or it failed. The core waits for the
// answer before it makes the next request, so there's never more than one. It goes on calling every
// other function meanwhile, and no event may be lost.
//
// Dialogs belong to the window and block its controls, but the window must still redraw, and quitting
// must still queue BN_QUIT. When a dialog is gone, the control that had the focus has it again.

// Shows an alert. `labels` holds `count` button titles, each followed by a NUL, and `roles` their roles,
// numbered as for BN_ROLE. Label 0 is OK or Cancel: Escape and closing the dialog press it. Exactly one
// button has role 1, and Return presses it. It can be label 0, which then has both keys. Put the buttons
// in the platform's usual order. The answer is the number of the label.
void bn_alert(uint32_t style, const uint8_t *title, size_t title_length, const uint8_t *message, size_t message_length,
              const uint8_t *labels, size_t labels_length, const uint32_t *roles, size_t count);

// Lets the user pick a file or folder. `name` is the file name to suggest when saving. `extensions` has no
// dots and a NUL after each. If there are any, only those files can be picked, in upper or lower case, and
// a name typed without an extension gets the first one. The dialog asks before replacing a file, about the
// name with its extension. The answer is 1, and bn_read_answer then gives the absolute paths, each
// followed by a NUL.
void bn_pick(uint32_t kind, const uint8_t *name, size_t name_length, const uint8_t *extensions, size_t extensions_length);

// Replaces the clipboard with plain text. Lines end with \n here and in bn_read_clipboard, whatever the
// platform uses. Not a request: it has no answer.
void bn_write_clipboard(const uint8_t *text, size_t length);

// The answer is 1 if the clipboard holds text, and bn_read_answer then gives it. It has no NUL after it.
void bn_read_clipboard(void);

// Opens an address or a file in the user's default app. The answer is 1 once the platform has accepted it,
// and 0 if the file doesn't exist or nothing can open it. Never search for a file by name or run a command.
void bn_launch(uint32_t kind, const uint8_t *target, size_t length);

// The text that came with the last answer. Works like bn_read_text. The backend keeps the text until the
// next request, and the core copies it out.
size_t bn_read_answer(uint8_t *buffer, size_t capacity);
