# Official Sparkle 2.10.1 (prebuilt)

Source: https://github.com/sparkle-project/Sparkle/releases/tag/2.10.1
Artifact: `Sparkle-2.10.1.tar.xz` (do **not** build from source in this repo)

Contents:
- `Sparkle.framework` — universal (`x86_64` + `arm64`), official binary
- `Symbols/*.dSYM` — official debug symbols for the framework / helpers

Packaging re-signs the embedded framework with Snapmaker Developer ID (plan A).
