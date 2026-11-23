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
data.

Native Snapmaker files, geometry-only loads, backup restores, and projects
with package signatures use standard import. Unavailable or incompatible
libraries and failures during probing or plan preparation fall back to standard
import. If a requested entry fails conversion during import, Orca logs the
entry error and stops that import.
