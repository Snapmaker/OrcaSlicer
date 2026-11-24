# U1 entry conversion

The U1 entry converter opens external editable 3MF projects through the regular
Orca import flow. Orca resolves `u1c_make_threemf_engine` and checks
`u1c_threemf_engine_abi_version` before calling the entry conversion methods on
the shared `ThreemfEngine` interface.

Initialize the repository's submodules with `git submodule update --init --recursive`.
The GUI builds the kernel from `src/projectcore/3mf_engine`. Deploy the GUI and
kernel from the same build so they share the C++ runtime and ABI. The build
copies the library into `resources/u1c` or into `Contents/Frameworks` for a
macOS bundle. The macOS release scripts merge the `arm64` and `x86_64` copies
of `lib3mf_engine.dylib`, verify both architectures, and ad hoc sign the merged
library. Migration rules come from the kernel submodule. Orca ships the
U1 template and supplies the preset snapshot from its Snapmaker profiles.

Run the preset sync independently from the repository root.

```sh
cmake -P cmake/SyncU1CPresets.cmake
```

The command mirrors machine, process, and filament JSON presets from
`resources/profiles/Snapmaker` into `resources/u1c/presets/snapmaker`.
Pass `-DSOURCE=<Snapmaker profiles directory>` or `-DDESTINATION=<snapshot>`
before `-P` to use a different resource tree.

At import time, Orca looks for the installed Snapmaker system presets under
`<data directory>/system/Snapmaker` first and gives that directory directly
to the kernel. It uses the bundled snapshot when the installed tree is
unavailable or cannot resolve the required U1 presets. Orca detects updates
through the installed `Snapmaker.json` manifest or the bundled sync marker.
It refreshes the kernel's preset tables once active archive readers finish,
so the next import can use the updated profiles without restarting Orca.

For U1 entry conversion, Orca uses the ZIP already open in the BBS importer.
It locates the root model through the package relationships and passes its
bytes and the project settings to
`ThreemfEngine::probe_project`. For an external project, Orca reuses those bytes
to prepare one conversion plan in `modified` mode. It caches the model
settings and any child models read for placement during preparation.

When opening a project, Orca handles preset changes, removes the previous
project's embedded presets, and reloads the active selection. The loader
then captures the stored printer and process presets from that selection.
For a different active printer, Orca resolves the target U1's remembered
compatible process or system default without changing the active selection.
The plan receives the system machine ID and any compatible process baseline. When a local printer match is available, the kernel keeps
that target machine while choosing a process automatically if necessary.

Plater binds the snapshot to the synchronous archive import. It contains
serialized preset fields, printer differences, and the process baseline
values needed for comparison. Preparation takes the matching snapshot
from the calling thread's import context. Entry readers share the
immutable snapshot.
When the archive call exits, the context restores any enclosing import.

When Orca reads `Metadata/project_settings.config`, the kernel applies source
changes marked as modified and allowed by the migration rules over the saved
process values. Orca keeps those results, restores local options outside the
kernel schema, and writes the saved process name, inheritance and compatibility
metadata. It recalculates the process differences against the saved local
parent (or the stored process itself for a system preset). Orca also restores
the local printer name, inheritance, and printer-owned values, then
recalculates the printer differences against its stored baseline. Print host
settings stay in the local preset. After a successful project import, Orca
registers the system U1 nozzle variant and refreshes the printer list.

The regular 3MF parser requests conversion when it reads project or object
settings, a model, or one of these `Metadata/` entries.

- `custom_gcode_per_layer.xml`
- `layer_config_ranges.xml`
- `layer_heights_profile.txt`
- `brim_ear_points.txt`
- `cut_information.xml`

It uses cached source bytes when available and reads the original ZIP on a
cache miss. The parser consumes the replacement bytes or the same source
bytes for a `Keep` result. A `Remove` result skips the metadata entry before
parsing. Orca releases the preparation cache after reading the archive
entries. Converted imports skip source embedded presets and stale slicing
data. A project successfully opened through U1 conversion is marked unsaved,
with the source name and an `_U1` suffix. The first Save prompts for the
destination. After a successful interactive conversion, Orca shows
a completion notification with a conversion report. The report lists the
printer, nozzle, filament mappings, and process migration. Debug builds
include warning counts and details.

Native Snapmaker files, geometry-only loads, backup restores, and projects
with package signatures use standard import. Unavailable or incompatible
libraries also fall back to standard import. In the GUI, a U1 probe, plan
preparation, or entry conversion failure stops the import of that file.
Orca shows a localized message based on the error code. Unrecognized codes
and internal failures show an internal error message. The log includes the
source file, failed entry when applicable, original diagnostic, error code,
and kernel version when available. Debug builds also show expandable,
copyable details in the error dialog. Without a GUI import context, probe
and preparation failures fall back to standard import, and entry conversion
failures use the regular importer error path.
