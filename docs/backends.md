# Controls and platforms

```mermaid
flowchart LR
    app["view and update"] --> core["src/ compares the new view with the last one"]
    core -->|"backend.h: create, set, place, remove"| backend["backends/macos/backend.m"]
    backend -->|"wait: press, change, submit, quit"| core
```

A view becomes a flat list of nodes. `reconcile` in `src/tree.blood` matches it with the last list and returns only the changes, so a control that's still there is never rebuilt. The backend applies them and reports what the user did. It knows nothing about messages or state.

## Add a platform

1. Read [`backends/backend.h`](../backends/backend.h). Its eighteen functions are the whole job, and the comments say what each must do.
2. Write them in a new folder in `backends/`, with the libraries and flags in that platform's `Link` in `package.blood`.
3. Run the example and compare it with the other backends.

Nothing in `src/` or in an app should change.

The parts that are easy to get wrong:

- **Leftover space.** Text fields, spacers and lists grow, and so does a row or column holding one. If nothing in a row or column grows, its children keep their natural size at the start and the end stays empty.
- **`bn_wait` must wake up** for events that come from the platform's loop itself, such as a screen reader pressing a button.
- **No echo.** `bn_set_text` and `bn_set_number` must not queue a change event. GTK's `changed` signal and Win32's `EN_CHANGE` fire for text the app sets, so block them.
- **Quit is an event**, for the close button, the menu and logging out. The core calls `bn_close` and `main` returns.

## Requests

Alerts, pickers, the clipboard and links are requests. The app asks in `update`, `src/commands.blood` queues it, and `src/run.blood` gives the backend one at a time and waits for its `BN_ANSWER`.

- **One answer each, always.** A request without an answer blocks every later one. Send 0 when a dialog can't be shown, when it's destroyed, and when an asynchronous call fails.
- **Don't run a loop of your own.** Show the dialog, return, and send the answer from its callback. If the platform only has a blocking dialog, as Win32 does, start it once `bn_wait` is running, so `update` has finished and the window has been redrawn. Its loop then has to keep the window alive, and quitting has to end it.
- **Quitting with a dialog open.** `BN_QUIT` leads to `bn_close`, which takes the dialog down. Its callback may still fire then, and must not touch what's gone.
- **Return and Escape.** One button has role 1 and gets Return. Label 0 gets Escape. They can be the same button. Don't trust the platform's own choice of default, which may be the destructive one.
- **The extension when saving.** The path that comes back must have been checked against existing files with its extension on. GTK doesn't add one.
- **Line endings.** Windows keeps `\r\n` on the clipboard. Apps see `\n`.
- **Opening files.** Check that the file exists first. `ShellExecute` searches for a bare name and runs what it finds.

## Toolchain

What I know about Blood 0.0.22:

- Blood picks `macos`, `linux` or `windows` from the target, but `c_flags` can't run `pkg-config`, and it refuses `-I` outside `/usr/include`, `/usr/lib` and a few others. So `package.blood` lists GTK's folders in `/usr/include`, and two small headers in `backends/linux/include` find the ones each distribution keeps next to its libraries. If yours keeps them somewhere else, put the folders in `CPATH`.
- Windows x86-64 is a real but experimental target, `x86_64-pc-windows-msvc`. Arm64 Windows is cross-compile only.
- A Mac can't link for Linux or Windows out of the box. Even a hello world fails without that system's linker and C library, so build on the platform you ship to.
- An `extern service` can't be faked in a test. That's why `reconcile` returns its changes as plain values.

## Add a control

1. Add it to `Kind` in `src/platform.blood` and to `backend.h`, with the same number. New properties go in `Property` and the second enum the same way.
2. If it has a new property, add a field to `Node` and a line to `compare` in `src/tree.blood`.
3. Add a `View` function in `src/view.blood`. If it sends a message, follow `checkbox`.
4. If it reports a new sort of value, handle it in `next` in `src/run.blood`.
5. Create it in `make` in each backend.

## macOS

- Everything is a sheet on the window, and AppKit reports back through a block while `bn_wait` runs.
- The file panel runs in another process.
- `allowedContentTypes` treats "txt" as any plain text, `.md` and source code included, so the open panel checks extensions itself. The save panel adds the first extension, but lets someone who types `note.md` keep it.
- `NSAlert` looks the same for information and warnings, and gives Escape only to a button called Cancel. `bn_wait` handles Escape instead.
- Notifications need a bundle identifier, so they have to wait for a real `.app`.

## Linux

- It uses libadwaita because plain GTK 4.14 ignores the desktop's dark setting. The setting comes through the desktop portal. Without one, the window is light.
- There's no translucent material, so glass is solid: a pane becomes a card, and the window and buttons look as usual.
- Return on a focused checkbox switches it, as in other GTK apps, and doesn't press the default button.
- Alerts are `AdwAlertDialog`, which needs libadwaita 1.5. They open inside the window and have no icons, so information, warnings and errors look the same.
- The file picker is the desktop's own when there's a desktop portal, and GTK's otherwise. Ctrl+Q in it does nothing, but closing the app's window still quits.
- GTK's file picker asks about replacing the name as it was typed. When the backend adds an extension, it asks again about the full name.
- On X11 the clipboard's text goes away with the app unless a clipboard manager is running.

## Windows

To build, install [LLVM](https://github.com/llvm/llvm-project/releases) and the [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) with "Desktop development with C++", which includes the Windows 11 SDK. Then install Blood in PowerShell and open a new window:

```powershell
curl.exe -fsSLO https://raw.githubusercontent.com/anomalyco/blood/v0.0.25/tools/install/install.ps1
.\install.ps1 -Version 0.0.25
```

- Rows and columns are only layout. Every control is a child of the window, or of the list it scrolls in. That's how Tab and the default button expect it.
- Version 6 of the common controls comes from a manifest inside `shell32.dll`, because the one Blood writes doesn't ask for it and `package.blood` can't add to it.
- Dark controls use an undocumented Windows call, as Notepad++ does. If a future Windows drops it, apps stay light.
- Win32 controls can't draw on a transparent window. `paint_on_glass` has each control draw itself on black and on white, and works out the transparency from the difference.
- Glass needs Windows 11 22H2. Windows shows a flat colour instead when transparency is off, the window is inactive or there's no graphics card. Text fields and lists stay solid.
- Windows allows 10,000 controls per app, so a list tops out at a few thousand rows.
- The dialogs block, so `bn_wait` starts them. Closing the window while one is open sets a timer that closes whatever dialog is on top until none is left.
- Alerts are task dialogs. They stay light in dark mode, and a destructive button looks like the others. `TaskDialogIndirect` is looked up while running, because a program that links to it won't start with the manifest Blood writes.
- The file pickers do follow dark mode. When saving, a name with another extension gets the first allowed one added, so `note.md` becomes `note.md.txt`. When opening, a typed name with another extension is refused with a beep.
- A program that opens a window has no console, so `println` shows nothing in the terminal.

## Test without disturbing anyone

`BLOOD_NATIVE_BACKGROUND=1 ./tasks` opens the window without taking the keyboard. On a Mac, `./tasks -NSRequiresAquaSystemAppearance YES` shows it in light mode when the system is dark, without touching the system setting. The Mac's file pickers cancel when you pick a file in a background window, though saving works. The variable works on Windows too (`$env:BLOOD_NATIVE_BACKGROUND = 1`). The Linux backend ignores the variable. Run it in a nested display instead.
