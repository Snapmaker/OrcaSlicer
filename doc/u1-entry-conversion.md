# U1 entry conversion

The U1 entry converter opens external editable 3MF projects through the regular
Orca import flow. Orca resolves `u1c_make_threemf_engine` and checks
`u1c_threemf_engine_abi_version` before calling the entry conversion methods on
the shared `ThreemfEngine` interface.

Initialize the repository's submodules with `git submodule update --init --recursive`.
The GUI builds the kernel from `src/projectcore/3mf_engine`. Deploy the GUI and
kernel from the same build so they share the C++ runtime and ABI. The build
copies the library into `resources/u1c` or into `Contents/Frameworks` for a
macOS bundle. Migration rules come from the kernel submodule. Orca ships the
U1 template and supplies the preset snapshot from its Snapmaker profiles.

For U1 entry conversion, Orca uses the ZIP already open in the BBS importer.
It locates the root model through the package relationships and passes its
bytes and the project settings to
`ThreemfEngine::probe_project`. For an external project, Orca reuses those bytes
to prepare one conversion plan in `modified` mode. It caches the model
settings and any child models read for placement during preparation.

The regular 3MF parser requests conversion when it reads the project settings,
object settings, root model, or a referenced child model. It uses cached source
bytes when available and reads the original ZIP on a cache miss. The parser
consumes the replacement bytes or the same source bytes for a `Keep` result.
Orca releases the preparation cache after reading the archive entries.
Converted imports skip source embedded presets and stale slicing data.

Native Snapmaker files, geometry-only loads, and backup restores use standard
import. External projects with per-layer overrides, custom per-layer G-code,
or package signatures also use standard import until those entries can be
migrated. Unavailable or incompatible libraries and failures during probing
or plan preparation fall back to standard import. If a requested entry fails
conversion during import, Orca logs the entry error and stops that import.
