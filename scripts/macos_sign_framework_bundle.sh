#!/bin/bash
# Helper sourced by macOS packaging scripts.
# Signs a .framework from the inside out (XPC -> Updater.app -> Autoupdate -> framework).
# Requires codesign_item() to be defined by the caller.

# cmake -E copy_directory dereferences framework symlinks (Versions/Current, Headers,
# Resources, Updater.app, ...). That makes codesign report:
#   bundle format is ambiguous (could be app or framework)
# Refresh from the vendored official framework with ditto before signing.
refresh_sparkle_framework_if_needed() {
    local app_bundle="$1"
    local project_dir="${2:-}"
    local dst="$app_bundle/Contents/Frameworks/Sparkle.framework"
    local src=""

    if [ -n "$project_dir" ] && [ -d "$project_dir/deps/Sparkle/Sparkle.framework" ]; then
        src="$project_dir/deps/Sparkle/Sparkle.framework"
    fi
    if [ -z "$src" ]; then
        return 0
    fi

    # Repair whenever Current/Resources/Updater.app were expanded into real directories.
    if [ -d "$dst" ] && [ -L "$dst/Versions/Current" ] && [ -L "$dst/Resources" ] && [ -L "$dst/Updater.app" ]; then
        return 0
    fi

    echo "Refreshing Sparkle.framework with symlink-preserving ditto..."
    mkdir -p "$app_bundle/Contents/Frameworks"
    rm -rf "$dst"
    /usr/bin/ditto "$src" "$dst"
}

sign_framework_bundle() {
    local framework="$1"
    if [ ! -d "$framework" ]; then
        return 0
    fi

    local ver_dir=""
    if [ -d "$framework/Versions/Current" ]; then
        ver_dir="$framework/Versions/Current"
    elif [ -d "$framework/Versions/B" ]; then
        ver_dir="$framework/Versions/B"
    else
        echo "  - Signing framework (flat): $(basename "$framework")"
        codesign_item "$framework"
        return 0
    fi

    if [ -d "$ver_dir/XPCServices" ]; then
        for xpc in "$ver_dir/XPCServices"/*.xpc; do
            if [ -d "$xpc" ]; then
                echo "  - Signing XPC: $(basename "$framework")/$(basename "$xpc")"
                codesign_item "$xpc"
            fi
        done
    fi

    if [ -d "$ver_dir/Updater.app" ]; then
        echo "  - Signing nested app: $(basename "$framework")/Updater.app"
        codesign_item "$ver_dir/Updater.app"
    fi

    if [ -f "$ver_dir/Autoupdate" ]; then
        echo "  - Signing helper: $(basename "$framework")/Autoupdate"
        codesign_item "$ver_dir/Autoupdate"
    fi

    echo "  - Signing framework: $(basename "$framework")"
    codesign_item "$framework"
}
