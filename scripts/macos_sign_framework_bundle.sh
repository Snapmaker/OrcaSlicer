#!/bin/bash
# Helper sourced by macOS packaging scripts.
# Signs a .framework from the inside out (XPC -> Updater.app -> Autoupdate -> framework).
# Requires codesign_item() to be defined by the caller.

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
