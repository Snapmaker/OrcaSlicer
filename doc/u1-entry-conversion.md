# U1 entry conversion

The U1 entry converter opens external editable 3MF projects through the regular
Orca import flow. Orca resolves `u1c_make_threemf_engine` and calls the entry
conversion methods on the returned `ThreemfEngine` interface.

The conversion adapter is always compiled into `libslic3r`, including non-GUI
builds, and requires the kernel submodule headers. No conversion-specific
compile definition is needed. Kernel library and asset deployment remain part
of the GUI build.

Initialize the repository's submodules with `git submodule update --init --recursive`.
The GUI builds the kernel from `src/projectcore/3mf_engine`. Deploy the GUI and
kernel from the same build so they share the C++ runtime and ABI. The build
copies the library beside the executable, or into `Contents/Frameworks` for a
macOS bundle. Windows packages install `3mf_engine.dll` beside the executable;
Linux packages install it under `${CMAKE_INSTALL_LIBDIR}/Snapmaker_Orca`.
The loader resolves the executable directory independently of the resource
directory and uses the configured installation path as a Linux fallback.
Rules, templates, and presets remain in `resources/u1c`.
The macOS release scripts merge the `arm64` and `x86_64` copies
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
A bounded Expat header scan collects root metadata and stops at `resources` or
`build`, before model geometry. The source must place root metadata before these
elements, as required by the 3MF model layout. Only configuration bytes are cached.
The metadata-only root and project settings are probed and used to prepare a plan
in `modified` mode; geometry is completed later from Orca instance bounds.
The entry API has no model-reader callback or model XML converter. The factory
uses the current C++ interface without ABI version negotiation; deploy matching
host and kernel builds.

Root and child models are decompressed directly into the original Expat callbacks.
Triangle paint attributes are stored unchanged, following the original importer.
Geometry parsing and validation remain with the original Orca importer. No model XML is cached,
rewritten, or fed back from a complete replacement buffer. Application metadata
is normalized before source-version-dependent importer behavior runs.

For each root build item, Orca traverses the already-loaded vertices and component
transforms to calculate exact world bounds in its native coordinate precision.
It retains only the object ID and XY bounds/maximum Z, not another vertex array.
At the end of root-model parsing, `finish_entry_geometry` applies the kernel's
existing plate grouping and relocation algorithm to these summaries and returns
an immutable completed plan and per-instance offsets. Orca applies offsets before
its existing instance-transform step. Project settings are converted afterwards,
so wipe-tower positions use the same completed placement. Rotation, scale, shear,
and nested components are evaluated per vertex, not by transforming local AABBs.

When opening a project, Orca handles preset changes, removes the previous
project's embedded presets, and reloads the active selection. The loader
then captures the stored printer and process presets from that selection.
For a different active printer, Orca resolves the target U1's remembered
compatible process or system default without changing the active selection.
The plan receives the system machine ID and any compatible process baseline. When a local printer match is available, the kernel keeps
that target machine while choosing a process automatically if necessary.

`U1EntryConversion::instance()` provides the shared conversion entry point.
`Plater::load_project` calls `begin_import` before loading files and keeps the
session through configuration application and notification creation. File
loading uses `bind_file_load` to reuse an unstarted matching project session,
or create a batch scope for multiple files. Nested loads create fresh scopes,
even when they target the same path. `capture_presets` stores the local baseline in the session
before imported settings change the active selection; child archive sessions
inherit that snapshot. Plater does not pass snapshots or reports through its
loading interfaces.

The returned RAII scopes restore the enclosing import on exit, including
cancellation and unexpected exceptions. BBS calls `bind_import` to reuse the
archive session or create a scoped session for direct importer calls.
The singleton keeps the current session per calling thread. Each session owns
its snapshot, source cache, conversion plan, completion state, report and error.
Starting a new import creates fresh state, even for the same archive path.

The snapshot contains serialized preset fields, printer differences, and the
process baseline values needed for comparison. The session directly owns the
plan, preset generation, root model path, kernel version, source cache and
synchronized report/error collector. No stored entry-conversion callback is
used. BBS configuration and metadata extraction methods call `read_entry`;
model extraction always streams the original ZIP entry. Without a plan,
configuration reads return cached source bytes or request a standard ZIP read.

`prepare_reader` returns a success flag and installs the plan only after its
supporting resources are ready. `active` checks whether a plan exists.
Preparation requires a matching bound import.

Parallel submodel reads use the original Orca parser without accessing conversion
state. No session handle is passed to TBB workers. Configuration preparation and
geometry completion run on the caller, with completion after workers join.
Resource release happens only after all worker reads have joined.

Geometry-only and restore entry points use `suspend_import` to disable conversion
for their scope and restore the enclosing import on exit. Thumbnail and G-code stream reads do not manage conversion sessions;
they are expected to run outside an active conversion on the calling thread.
BBS releases
the conversion plan before its preset generation, then clears source entries
and other conversion resources after ZIP reads. Scoped cleanup covers early
returns and exceptions. The report and error remain accessible until the import
session ends.

When Orca reads `Metadata/project_settings.config`, the kernel applies source
changes marked as modified and allowed by the migration rules over the saved
process values. Orca keeps those results, restores local options outside the
kernel schema, and writes the saved process name, inheritance and compatibility
metadata. It recalculates the process differences against the saved local
parent (or the stored process itself for a system preset). Orca also restores
the local printer name, inheritance, and printer-owned values, then
recalculates the printer differences against its stored baseline. Print host
settings stay in the local preset. The standard project configuration loader
selects the imported printer preset; conversion does not enable its variant in
the application configuration.

The regular 3MF parser requests conversion only for project and object settings.
It uses cached source bytes when available and reads the original ZIP on a
cache miss. The parser consumes replacement bytes or the same source bytes
for a `Keep` result. Model paint attributes remain unchanged in SAX callbacks.

All other metadata entries, including height ranges, per-layer G-code, layer
height profiles, brim ear points, and cut information, go directly through the
standard ZIP read and Orca parser. The kernel does not translate their options,
remap their filament numbers, filter stale plates, or validate their contents
on this import path. Their errors follow Orca's import handling.

Orca releases the preparation cache after reading the archive entries.
Converted imports skip source embedded presets and stale slicing
data. A project successfully opened through U1 conversion is marked unsaved,
with the source name and an `_U1` suffix. The first Save prompts for the
destination. After a successful interactive conversion, Orca shows
a completion notification with a conversion report. The report lists the
printer, nozzle, filament mappings, and process migration. Debug builds
include warning counts and details.

Native Snapmaker files, geometry-only loads, backup restores, and projects
with package signatures use standard import. An unavailable library or missing
engine factory also falls back to standard import. In the GUI, a U1 probe, plan
preparation, or entry conversion failure stops the import of that file.
The standard error dialog shows a localized message based on the error code.
Unrecognized codes and internal failures show an internal error message.
The log includes the source file, failed entry when applicable, original
diagnostic, error code, and kernel version when available.

Kernel `Result` failures are recorded as `U1EntryConversionError` values; they
are never thrown. The synchronized collector retains the first failure.
Readers distinguish failure from `Keep`, `Remove`, and a standard ZIP read, so
failed conversion cannot fall back to unconverted source bytes. Probe,
preparation and entry failures stop both interactive and direct BBS imports.
Unexpected standard exceptions at the conversion boundary are also recorded.

BBS returns `false` on conversion failure. `Model::read_from_archive` keeps its
original signature and returns an empty model when the matching bound session
contains a conversion error. Plater checks that session and displays the error.
Other loading failures retain their existing exception behavior.

`completed_report()` becomes available after successful BBS conversion. Plater
calls `mark_config_applied` only after applying the imported configuration;
`load_project` reads `applied_report()` after file loading succeeds. Failed
sessions cannot publish either report. The notification callback captures the
final report JSON so its contents remain stable after the session ends or a
later import begins. Project naming and unsaved state remain owned by Plater.
