# blood-native

I wanted to write a desktop app once in [Blood](https://github.com/anomalyco/blood) and have it look like it belongs on every computer. So this draws nothing itself: you describe the window, and each platform fills it with its own controls. On a Mac those are real AppKit buttons, fields and lists, with Liquid Glass if you want it. On Linux they're GTK, and on Windows they're the ones Windows has always had.

![The Tasks example on macOS](docs/tasks.png)

![The same example on Linux, light and dark](docs/tasks-linux.png)

![The same example on Windows, light and dark](docs/tasks-windows.png)

> It's an early prototype.

## Try it

You need [Blood](https://github.com/anomalyco/blood) and your platform's own libraries:

| | |
|---|---|
| macOS | Xcode Command Line Tools 26 or later |
| Ubuntu 24.04, Debian 13 | `sudo apt install git clang libadwaita-1-dev` |
| Fedora | `sudo dnf install git clang libadwaita-devel` |
| Arch | `sudo pacman -S git clang libadwaita` |
| Windows 11 | Git, LLVM, and Visual Studio Build Tools with C++ and the Windows 11 SDK ([how](docs/backends.md#windows)) |

```sh
git clone https://github.com/lassejlv/blood-native
cd blood-native
blood build tasks.main -o tasks
./tasks
```

In PowerShell on Windows, end with these instead:

```powershell
blood build tasks.main -o tasks.exe
.\tasks.exe
```

## Write an app

Add it to your `package.blood`, then run `blood pkg lock`:

```blood
Package {
    name: "counter"
    toolchain: "0.0.25"
    entry: "counter.main"
    deps: [
        Dep {
            name: "native"
            source: .Git { url: "https://github.com/lassejlv/blood-native.git", branch: "main" }
            allow_ffi: true
        }
    ]
}
```

An app is a state, a view of it, and an update for each message:

```blood
namespace counter

pub enum Msg { Add }

pub struct State { count: u64 = 0 }

fn view(s: State, mut v: native.View<Msg>) {
    v.window_glass(true)
    v.label("Count: ${s.count}")
    v.button("Add", .Add)
}

fn update(mut s: State, move msg: Msg, mut _commands: native.Commands<Msg>) {
    match msg { .Add => s.count += 1 }
}

pub fn main() -> u8 {
    provide { native.Platform } {
        native.run(native.Window { title: "Counter" }, State {}, view, update)
    }
}
```

`blood build` picks the controls for the target. The [guide](docs/guide.md) lists what you can put in a window.

Alerts, confirmations, file pickers, the clipboard and opening links go through `commands`. The answer comes back as a message:

```blood
.AskClear => commands.confirm(native.Confirm {
    title: "Remove 3 completed tasks?"
    message: "You can't undo this."
    buttons: [native.Choice { title: "Remove", role: .Destructive, send: .Clear }]
})
.Clear => s.tasks.retain { t => !t.done }
```

`blood build dialogs.main -o dialogs` builds a small app with a button for each of them.

## Platforms

| | Controls | Windows and controls | Dialogs, clipboard and links |
|---|---|---|---|
| macOS (Apple silicon) | AppKit | work | work |
| Linux (x86-64) | GTK 4 with libadwaita 1.5 or later | work on X11 and Wayland | work, tested on X11 |
| Windows (x86-64) | Win32 common controls | work, tested on Windows Server 2025 | not yet |

Where it says "not yet", no dialog appears and the app gets the same answer as if the user had cancelled. So on Windows, Clear Completed in Tasks does nothing for now.

## The code

- `src/` is the shared part, all Blood
- `backends/` has one folder per platform, behind [one small C header](backends/backend.h)
- `examples/tasks/` is the app in the picture, and `examples/dialogs/` shows every dialog

To add a control or a platform, read [docs/backends.md](docs/backends.md).
