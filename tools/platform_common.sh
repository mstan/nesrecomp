#!/usr/bin/env bash
# Shared command execution; caller supplies title/profile/package policy.
nes_configure_build() {
    local project="$1" build="$2" target="$3" jobs="$4"; shift 4
    "${PYTHON3_EXECUTABLE:-python3}" "$NES_ENGINE/tools/build_record.py" prepare --build "$build"
    cmake -S "$project" -B "$build" "$@"
    if [ -n "$target" ]; then
        cmake --build "$build" --target "$target" --parallel "$jobs"
    else
        cmake --build "$build" --parallel "$jobs"
    fi
}

# Packages are always the optimized release profile (cmake/NesBuildProfile.cmake).
# nes_resolve_build_profile PACKAGING REQUESTED: prints the profile to build;
# a quick request while packaging is refused before anything is built.
nes_resolve_build_profile() {
    local packaging="$1" requested="$2"
    case "$requested" in ""|quick|release) ;; *) echo "--build-profile must be quick or release (got '$requested')" >&2; return 2;; esac
    if [ "$packaging" = "1" ]; then
        if [ "$requested" = "quick" ]; then
            echo "Refusing to package a quick build: published builds use the optimized release profile." >&2
            echo "Drop --build-profile quick / NESRECOMP_BUILD_PROFILE=quick to package (release is the default)," >&2
            echo "or add --no-package for a quick local build." >&2
            return 2
        fi
        echo release
    else
        echo "${requested:-quick}"
    fi
}

# nes_require_release_profile BUILD: refuse to package a tree whose CMake cache
# was not configured with NESRECOMP_BUILD_PROFILE=release.
nes_require_release_profile() {
    local build="$1" profile
    profile="$(sed -n 's/^NESRECOMP_BUILD_PROFILE:[^=]*=\(.*\)$/\1/p' "$build/CMakeCache.txt" 2>/dev/null | tr -d '\r' | head -1 || true)"
    if [ "$profile" != "release" ]; then
        echo "Refusing to package $build: it was configured with the '${profile:-none recorded}' build profile (NESRECOMP_BUILD_PROFILE), not 'release'." >&2
        echo "Quick builds are for local iteration and are never published. Rebuild with --build-profile release (the default when packaging)." >&2
        return 1
    fi
}

nes_fetch_checked_tool() {
    local url="$1" sha="$2" dest="$3"
    if [ ! -f "$dest" ] || [ "$(sha256sum "$dest" | awk '{print $1}')" != "$sha" ]; then
        curl -fL --retry 3 "$url" -o "$dest.tmp"
        printf '%s  %s\n' "$sha" "$dest.tmp" | sha256sum -c - >/dev/null
        mv "$dest.tmp" "$dest"
    fi
    chmod 0755 "$dest"
}
