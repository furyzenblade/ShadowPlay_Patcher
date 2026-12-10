**NOTICE:** For a temporary workaround with media playing in chrome still disabling shadowplay with this mod active:  
Navigate to `chrome://flags/#enable-hardware-secure-decryption-experiment` and set the highlighted experiment to Disabled, then restart your browser.  
The Windhawk mod has been updated to fix this properly, we will try to update this standalone application soon.

# ShadowPlay Patcher

This program injects into Nvidia ShadowPlay (also known as "Instant Replay" in the new Nvidia App) to prevent ShadowPlay Instant Replay from disabling itself.  
No more missing good clips because your computer is forbidding you from recording!

## The situation

Normally, ShadowPlay will disable Instant Replay when detecting "protected content", which can mean two things:

1. A window which has requested to be hidden from screen captures exists
   - For example password managers like KeePassXC, but also some helper windows like the Zoom "You are currently sharing your screen" overlay
2. DRM-Protected (Widevine) Content is playing
   - For example watching Netflix

This is annoying, especially as Instant Replay doesn't always get re-enabled even after "protected content" disappears.  
Users previously tried to remedy the issue by automatically trying to re-enable Instant Replay when it's disabled, see [AlwaysShadow](https://github.com/Verpous/AlwaysShadow/).

This project instead addresses the issue directly by disabling the checks for protected content so Instant Replay will always keep recording.

## How to use
1. Download the executable `ShadowPlay_Patcher.exe` from the Releases tab
2. Run the executable
3. Look at the output. If you see no lines starting with "Error", everything succeeded and Instant Replay should stop turning itself off automatically.

The patch only modifies the running process and does not persist any changes to disk, meaning that it will have to be re-applied after every system reboot.  
You may want to auto-start the patcher, for example by dropping the exe (or a shortcut to it) into  
`%appdata%\Microsoft\Windows\Start Menu\Programs\Startup`  
You can add the CLI argument `--no-wait-for-keypress` to the shortcut target to make the window automatically close after patching has finished.

**Alternatively** the same patch is also available as a Windhawk mod instead of a standalone exe: https://windhawk.net/  
This mod patches the same checks, but Windhawk provides autostart functionality and the ability to unload/update the mod at any time without a driver/system restart.  

## Command line

| Option | Behavior |
| --- | --- |
| `--apply` | Apply only missing hooks. This is the default. |
| `--status` | Inspect the current process without modifying it. |
| `--undo` | Restore hooks installed by this version. |
| `--install-startup` | Copy the executable into the current user's Startup folder. |
| `--remove-startup` | Remove the Startup copy. Does not undo running hooks. |
| `--no-wait-for-keypress` | Exit without waiting for input. |
| `--help` | Show command-line options. |

The Startup copy waits up to 60 seconds for the NVIDIA process and exits without
waiting for input. It runs at login, not as a service. Reinstall the Startup copy
after upgrading. To stop automatic patching and restore running hooks, remove
the Startup copy first, then run `--undo`.

Hooks installed by older releases can be recognized, but their original bytes
were not recorded. Restart ShadowPlay before using undo on those hooks.
Unknown or incompatible hooks are left untouched. Undo restores the entry point;
the small stub allocation remains mapped until the NVIDIA process exits, so
threads already executing the stub do not jump into freed memory.

## How to compile
1. Open the solution file in VS
2. Make sure to have installed:
    - Windows SDK Version: 10.0 (latest installed version)
    - Platform Toolset: Visual Studio 2022 (v143) \
    _(though using older versions will probably still work fine)_
3. Build

## How does it work?
[Read a more complex explanation here](./re_research.md)

## Todo
There is a lot of room for improvement. The below listed things would be nice to have

- [x] Detect if the targeted ShadowPlay process has already been patched
- [x] Add option to undo hooks installed by this version
- [ ] Use a memory editing library to simplify doing things like
    - enumerate processes
    - enumerating a processes loaded modules
    - doing a basic trampoline hook
- [x] Add option to copy the executable into the startup folder
- [x] Consolidate hook inspection, application and restoration in the existing memory module


## Docker build

Run `build.bat` from Windows x64 with Docker Desktop running in Linux container
mode. The script creates a temporary BuildKit builder, cross-compiles with
MinGW-w64, exports the executable to this directory, and removes its builder
and temporary output. It leaves existing unrelated Docker images and caches alone.
The executable is a Windows x64 PE binary, not a Linux binary.

## Diagnostic logging

The program appends its console status and error output to
`ShadowPlay_Patcher.log` next to the running executable, including startup
copies. The log records invocations and local operation results, not the
original return values of NVIDIA's runtime checks. A successful Win32 API
call does not by itself mean ShadowPlay would stop recording.
