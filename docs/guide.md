# Guide

`examples/tasks/main.blood` uses nearly everything here in about 100 lines.

## Controls

| Call | What you get |
|---|---|
| `v.column { mut v => .. }` | children from top to bottom |
| `v.row { mut v => .. }` | children from left to right |
| `v.list { mut v => .. }` | a scrolling list, one row per child |
| `v.spacer()` | empty space that pushes its neighbours apart |
| `v.label("Hi")` | one line of text |
| `v.button("Add", .Add)` | a button that sends a message |
| `v.text_field(s.name, native.TextField {}) { move text => .Name(text) }` | a single-line text field |
| `v.checkbox("On", s.on) { on => .On(on) }` | a checkbox |

`column_with`, `row_with`, `label_with` and `button_with` take options:

- `native.Stack { spacing: 8, padding: 0, glass: false }`
- `.Body`, `.Title` or `.Secondary` for a label
- `native.Button { enabled: true, role: .Normal, quiet: false, glass: false }`. The role is `.Normal`, `.Primary` (Return presses it) or `.Destructive`. A quiet button has no frame.
- `native.TextField { placeholder: "", enabled: true, submit: .None }`. `submit` is the message for Return. Without one, Return presses the primary button.

On macOS the menu bar, with Quit, Close Window and the Edit commands, is there without asking. On Linux there's no menu bar, and Ctrl+Q and Ctrl+W quit. Windows has none either, and Alt+F4 quits.

## Glass

`v.window_glass(true)` turns the whole window to glass. `glass: true` on a row or column makes it a floating pane, and on a button it makes the button glass. On macOS 26 and later this is Liquid Glass. Older versions blur the window and keep the rest plain. On Linux everything stays solid, and a pane becomes a card. On Windows 11 the window is Acrylic, a pane is a light card on top of it, and buttons look as usual.

Everything is solid for people who turned on Reduce Transparency. Tie it to your state, as the example does, if you want a setting for it.

## Rules

- **`view` only reads.** It runs again for every event to find out which message to send, so it must describe the same controls for the same state.
- **Fields show the state.** If `update` ignores what was typed, the field goes back. If it changes it, for example to upper case, the field shows that. Focus and the insertion point stay.
- **Give list rows a key** with `v.key("${row.id}")` before the row, so each keeps its native controls when others come and go. `commands.focus("name")` moves the focus to a control with that key.
- **`commands.quit()`** closes the window, and `native.run` returns. The state is gone by then, and quitting from the menu sends no message, so save when something changes.
- **Files, network and so on** need an inline closure, because Blood can't pass a function with `needs` as a callback:

```blood
native.run(window, state, view) { mut s, move msg, mut c => update(mut s, move msg, mut c) }
```

- **`update` blocks the window** while it runs. There's no way to do work in the background yet.

To test an app, call `update` with `native.Commands.new()`, as in `examples/tasks/tasks_tests.blood`.

## Not there yet

One window only. No custom menus, dialogs, images, multi-line text, row selection, tables, sliders or pickers. The build makes a plain executable, not a signed `.app`.
