# U1 entry conversion

The U1 entry converter opens external editable 3MF projects through the regular
Orca import flow. Orca resolves `u1c_make_threemf_engine` and calls the entry
conversion methods on the returned `ThreemfEngine` interface.

The conversion adapter is always compiled into `libslic3r`, including non-GUI
builds, and requires the kernel submodule headers. No conversion-specific
compile definition is needed. Kernel library and asset deployment remain part
of the GUI build.

CMake configuration automatically initializes and updates the U1C submodule to the
commit recorded by the superproject, including nested submodules. This also runs
for non-GUI builds because the adapter needs the kernel headers. It does not follow
the remote branch tip or force overwrites of local changes. Concurrent configurations
serialize this checkout step. Git failures stop configuration with their diagnostics;
CI must have access to the kernel repository and the recorded commit.

Both `gitlab_pack_linux.sh` and `pack_linux.sh` run the same U1C synchronization
script on the host before starting Flatpak preparation. This supplies the kernel
checkout and Git objects to the manifests' local-directory source, so configuration
inside the build sandbox does not need to contact the kernel repository. Preparation
failures stop packaging before `flatpak-builder` starts. Direct `flatpak-builder`
users must initialize the submodule on the host first and include its Git metadata.

The same initialization can be run manually with
`git submodule update --init --checkout --recursive -- src/projectcore/3mf_engine`.
The GUI builds the kernel from `src/projectcore/3mf_engine`. Deploy the GUI and
kernel from the same build so they share the C++ runtime and ABI. The build
copies the library beside the executable, or into `Contents/Frameworks` for a
macOS bundle. Windows packages install `3mf_engine.dll` beside the executable;
CMake Linux installs place it under `${CMAKE_INSTALL_LIBDIR}/Snapmaker_Orca`.
Portable Linux and AppImage packages copy `lib3mf_engine.so` beside the executable
in `bin/` and fail packaging if the library is missing from the build directory.
The loader resolves the executable directory independently of the resource
directory and uses the configured installation path as a Linux fallback.
Rules and templates remain in `resources/u1c`.
For macOS bundles, the application's post-build step ad hoc signs the deployed
U1C dynamic library before Xcode signs the enclosing app. This runs for both
arm64 and x86_64, independently of Sentry, and stops the build if signing fails.
The release packaging scripts retain their existing final signing and notarization
flow.
The macOS release scripts merge the `arm64` and `x86_64` copies
of `lib3mf_engine.dylib`, verify both architectures, and ad hoc sign the merged
library. Migration rules come from the kernel submodule. Orca ships the
U1 template.

The initialization regression checks run without configuring or compiling Orca:
`python tests/cmake/test_sync_u1c_kernel.py`. They use temporary local Git repositories
and execute only the synchronization script with `cmake -P`. With Bash available,
they also exercise the Flatpak entry points' preparation sections and repeat the
synchronization from a copied source tree with Git network access disabled.

At import time, Orca gives `<data directory>/system/Snapmaker` directly to the
kernel. This installed system directory is the only preset source for entry
conversion; no separate preset snapshot is copied or packaged in `resources/u1c`.
Missing machine, process, or filament files, or unresolved required U1 presets,
stop conversion through the existing error-reporting path.

Orca detects preset updates through the installed `Snapmaker.json` manifest.
It refreshes the kernel's preset tables once active archive readers finish,
so the next import uses the updated system profiles without restarting Orca.
If the manifest timestamp cannot be read, the next import refreshes the tables
instead of reusing an unverifiable revision. Refresh always uses the same
installed directory.

Manual verification with a matching host and kernel build:
- Import a third-party project with installed Snapmaker presets and verify the
  log reports the system directory.
- Use a temporary data directory without Snapmaker presets and verify conversion
  fails, even if an old `resources/u1c/presets` directory exists.
- Update a system preset and the `Snapmaker.json` manifest between imports and
  verify the next import uses the updated settings.

For U1 entry conversion, Orca uses the ZIP already open in the BBS importer.
Root lookup in the U1 adapter supports case-insensitive names, native filename
encoding, and Unicode path extra fields. The resolved entry index is reused for
the header scan and conversion state. Project and model settings use case-insensitive names during
probing, cache reads, and conversion dispatch, matching the BBS metadata loop.
A bounded Expat header scan collects root metadata and stops at `resources` or
`build`, before model geometry. The source must place root metadata before these
elements, as required by the 3MF model layout. Only configuration bytes are cached.
The metadata-only root and project settings are probed and used to prepare a plan
in `modified` mode; geometry is completed later from Orca instance bounds.
The entry API has no model-reader callback or model XML converter. The factory
uses the current C++ interface without ABI version negotiation; deploy matching
host and kernel builds.

Library load failures retain `GetLastError()` on Windows or `dlerror()` on
macOS/Linux, along with the library path. Missing symbols and a null factory
result are logged separately. An unavailable library retains the existing
standard-import fallback.

Root and child models are decompressed directly into the original Expat callbacks.
Triangle paint attributes are parsed unchanged by the original importer. Changed
filament numbering is applied to the native paint data at import completion.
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

`U1EntryConversion::instance()` owns one current file's conversion state.
Imports run sequentially on one thread; concurrent and reentrant imports are
unsupported. There are no session scopes or previous states to restore.

At the start of each file-loading call and before each file, Plater calls
`reset` to discard the previous file's results. For a full 3MF project import,
`capture_presets` stores a pending local baseline associated with that file's
path before imported settings change the active selection. BBS calls
`begin_import` once at its file entry point: it always creates fresh state,
even for the same path, and consumes the pending snapshot only when the path
matches. Direct BBS calls also start fresh and use kernel defaults without a
pending snapshot. The next file never inherits a previous file's presets,
errors, completion flags, or report.

The singleton owns the current plan, preset generation, root model path,
kernel version, source cache, and report/error collector. No stored
entry-conversion callback is used. BBS project and object settings extraction
methods call `read_entry`; model extraction streams the original ZIP entry.
Without a plan, project configuration reads use cached source bytes when
available or request a standard ZIP read.

`prepare_reader` requires a matching current file, returns a success flag, and
installs the plan only after its supporting resources are ready. `active`
checks whether a plan exists. Parallel submodel reads use the original Orca
parser without accessing conversion state. Configuration preparation and
geometry completion run on the caller, with completion after workers join.

Geometry-only, configuration-only, and restore BBS imports reset conversion
state instead of creating a plan. AMF archive imports also clear conversion
state. Prusa archives use the same BBS importer as other 3MF files, without
Prusa-specific configuration handling. Archives without
`Metadata/project_settings.config` skip U1 conversion and use standard parsing;
Prusa-specific settings and painting are not translated by this path.
Thumbnail and G-code stream importers read XML directly,
without consulting retained conversion results or replacing them.

BBS releases the plan before its preset generation and clears source entries
after ZIP reads. Cleanup guards in BBS and the per-file Plater loop release
resources and unused pending snapshots on early returns or exceptions; they
do not restore previous state. Direct BBS callers can inspect errors and reports
until `reset` or the next `begin_import`. Plater clears unsuccessful file state
after handling an error, cancellation, or exception; successful file results
remain available after configuration application. The next file in a batch,
including a geometry-only 3MF, starts with no previous result.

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
are never thrown. The collector retains the first failure.
Readers distinguish failures from supplied bytes and a standard ZIP read, so
failed conversion cannot fall back to unconverted source bytes. Probe,
preparation and entry failures stop both interactive and direct BBS imports.
Failure to read or deserialize project settings also stops an active U1 import;
deserialization diagnostics are retained in its conversion error. Standard imports
keep their existing handling of project configuration failures.
Unexpected standard exceptions at the conversion boundary are also recorded.

BBS returns `false` on conversion failure. `Model::read_from_archive` keeps its
original signature and returns an empty model when the matching current file
contains a conversion error. Plater checks that result and displays the error.
Other loading failures retain their existing exception behavior.

`completed_report()` becomes available after successful BBS conversion. Plater
calls `mark_config_applied` only after applying the imported configuration;
`load_project` reads `applied_report()` after file loading succeeds. Failed
imports cannot publish either report. The notification callback captures the
final report JSON so its contents remain stable after the current state is reset or a
later import begins. Project naming and unsaved state remain owned by Plater.

When Creality mixed rows have missing components, the kernel removes their virtual
slots and maps their old IDs to zero instead of choosing a surviving component.
Converted object/part settings reset extruders and remove affected feature
overrides. The geometry result also supplies changed filament numbering; after
native parsing, Orca applies it once to paint, height-range settings, and layer
commands. Removed paint becomes NONE and removed tool changes are dropped.
Identity numbering bypasses this step. The mapping survives reader cleanup until
import completion and is cleared before the next file. Deploy matching host and
kernel builds because the geometry-result layout includes the mapping.
