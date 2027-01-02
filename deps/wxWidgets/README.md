# macOS startup wakeup backport

`0001-macos-startup-wakeup.patch` mirrors the code change from wxWidgets
[2f89cd2](https://github.com/wxWidgets/wxWidgets/commit/2f89cd2), fixing
[#26095](https://github.com/wxWidgets/wxWidgets/issues/26095).
Without another native event, the startup event loop may wait before returning
to the application's `OnInit()`, leaving application windows invisible until
the user moves the mouse or presses a key.

The macOS dependency build applies the patch to both downloaded sources and
`DEP_WXWIDGETS_SOURCE_DIR` overrides. Already patched sources are accepted;
unrecognized sources fail the patch step. Windows and Linux do not run it.

Reconfigure and rebuild macOS dependencies before rebuilding the application.
For a universal Ninja build, use:

```sh
./build_release_macos.sh -dx -a universal
./build_release_macos.sh -sx -a universal
```

Reusing a prebuilt dependency bundle requires rebuilding that bundle with this
patch first. Rebuilding only the application against old wxWidgets libraries
does not include the fix. The GitHub dependency cache key hashes `deps/**`, so
these changes invalidate the previous dependency cache.

Manual regression check on an affected macOS version, outside Xcode:

1. Fully quit Orca, then open the same 3MF through Finder's Open With menu.
   Keep the mouse still and avoid keyboard input; verify the window appears
   and the model loads without further input. Repeat ten times.
2. Repeat with a normal application launch and with a 3MF that opens a new
   instance while Orca is already running.
3. Check both arm64 and x86_64 builds where hardware is available.

Patch/build-step checks do not replace native macOS compilation and GUI testing.
