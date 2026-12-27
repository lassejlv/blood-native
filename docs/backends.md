# Controls and platforms

```mermaid
flowchart LR
    app["view and update"] --> core["src/ compares the new view with the last one"]
    core -->|"backend.h: create, set, place, remove"| backend["backends/macos/backend.m"]
    backend -->|"wait: press, change, submit, quit"| core
```

A view becomes a flat list of nodes. `reconcile` in `src/tree.blood` matches it with the last list and returns only the changes, so a control that's still there is never rebuilt. The backend applies them and reports what the user did. It knows nothing about messages or state.

## Add a platform

1. Read [`backends/backend.h`](../backends/backend.h). Its twelve functions are the whole job, and the comments say what each must do.
2. Replace `backends/windows/backend.c`. It holds only an `#error` today.
3. Add the libraries and flags to that platform's `Link` in `package.blood`.
4. Run the example and compare it with [`backends/macos/backend.m`](../backends/macos/backend.m) and [`backends/linux/backend.c`](../backends/linux/backend.c).

Nothing in `src/` or in an app should change.

The parts that are easy to get wrong:

- **Leftover space.** Text fields, spacers and lists grow, and so does a row or column holding one. If nothing in a row or column grows, its children keep their natural size at the start and the end stays empty.
- **`bn_wait` must wake up** for events that come from the platform's loop itself, such as a screen reader pressing a button.
- **No echo.** `bn_set_text` and `bn_set_number` must not queue a change event. GTK's `changed` signal fires for both, so block it.
- **Quit is an event**, for the close button, the menu and logging out. The core calls `bn_close` and `main` returns.

What I know about the toolchain (Blood 0.0.22):

- Blood picks `macos`, `linux` or `windows` from the target, but `c_flags` can't run `pkg-config`, and it refuses `-I` outside `/usr/include`, `/usr/lib` and a few others. So `package.blood` lists GTK's folders in `/usr/include`, and two small headers in `backends/linux/include` find the ones each distribution keeps next to its libraries. If yours keeps them somewhere else, put the folders in `CPATH`.
- Windows x86-64 is a real but experimental target, `x86_64-pc-windows-msvc`. Arm64 Windows is cross-compile only.
- A Mac can't link for Linux or Windows out of the box. Even a hello world fails without that system's linker and C library, so build on the platform you ship to.
- An `extern service` can't be faked in a test. That's why `reconcile` returns its changes as plain values.

## Add a control

1. Add it to `Kind` in `src/platform.blood` and to `backend.h`, with the same number. New properties go in `Property` and the second enum the same way.
2. If it has a new property, add a field to `Node` and a line to `compare` in `src/tree.blood`.
3. Add a `View` function in `src/view.blood`. If it sends a message, follow `checkbox`.
4. If it reports a new sort of value, handle it in `next_reaction` in `src/run.blood`.
5. Create it in `make` in each backend.

## Linux

- It uses libadwaita because plain GTK 4.14 ignores the desktop's dark setting. The setting comes through the desktop portal. Without one, the window is light.
- There's no translucent material, so glass is solid: a pane becomes a card, and the window and buttons look as usual.
- Return on a focused checkbox switches it, as in other GTK apps, and doesn't press the default button.

## Test without disturbing anyone

`BLOOD_NATIVE_BACKGROUND=1 ./tasks` opens the window without taking the keyboard. On a Mac, `./tasks -NSRequiresAquaSystemAppearance YES` shows it in light mode when the system is dark, without touching the system setting. The Linux backend ignores the variable. Run it in a nested display instead.
