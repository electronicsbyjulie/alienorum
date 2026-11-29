#!/usr/bin/env bash
# Builds a Windows setup.exe for Alienorum from Linux.
#
# One-time setup (only the first time, or after deleting vcpkg/):
#   git clone https://github.com/microsoft/vcpkg.git
#   ./vcpkg/bootstrap-vcpkg.sh -disableMetrics
#
# Also required (Ubuntu/Debian): apt install g++-mingw-w64-x86-64 nsis
# Install the native Linux build dependencies and GoogleTest for the release checks.
#
# Usage: package/build_windows_installer.sh
# Output: package/Alienorum-<version>-win64.exe (also left in build-win/)

set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

repository_status=$(git status --porcelain=v1 --untracked-files=no --ignore-submodules=untracked)
preflight_errors=0
if [ -n "$repository_status" ]; then
    echo "Installer build stopped: tracked files have uncommitted changes." >&2
    echo "It is important to commit and push all release changes before building an installer." >&2
    echo "Commit the tracked changes and push, then rerun this script." >&2
    printf '%s\n' "$repository_status" >&2
    preflight_errors=$((preflight_errors + 1))
fi

if [ ! -x vcpkg/vcpkg ]; then
    echo "vcpkg is not bootstrapped -- see the setup notes at the top of this script." >&2
    preflight_errors=$((preflight_errors + 1))
fi

VCPKG_TRIPLET=x64-mingw-static
export VCPKG_MAX_CONCURRENCY=2

# Every payload entry must exist and come from Git; generated caches and local
# working files cannot enter the installer through directory-wide copies.
while IFS= read -r runtime_file || [ -n "$runtime_file" ]; do
    case "$runtime_file" in
        ''|\#*) continue ;;
    esac
    tracked_source="$runtime_file"
    if [ "$runtime_file" = catalogs/soles_alienorum.dat ]; then
        tracked_source="$runtime_file.gz"
    fi
    if ! git ls-files --error-unmatch -- "$tracked_source" >/dev/null 2>&1; then
        echo "Installer payload is not tracked: $tracked_source" >&2
        preflight_errors=$((preflight_errors + 1))
    fi
    if [ ! -s "$tracked_source" ]; then
        echo "Missing or empty runtime source: $tracked_source" >&2
        preflight_errors=$((preflight_errors + 1))
    fi
done < package/runtime_files.txt

if [ "$preflight_errors" -gt 0 ]; then
    echo "Installer preflight found $preflight_errors issue(s). Resolve all entries above, then rerun this script." >&2
    exit 1
fi

# Install the current tracked stellar catalog, including its abundance metadata.
gzip -dc catalogs/soles_alienorum.dat.gz > catalogs/soles_alienorum.dat.tmp
mv catalogs/soles_alienorum.dat.tmp catalogs/soles_alienorum.dat

test_log=$(mktemp)
trap 'rm -f -- "$test_log"' EXIT

echo "Running the full native test suite before building the Windows installer."
if ! (
    if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
        export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-offscreen}"
    fi
    export GTEST_FILTER='*' GTEST_TOTAL_SHARDS=1 GTEST_SHARD_INDEX=0 GTEST_REPEAT=1
    export GTEST_COLOR=no GTEST_BRIEF=0 GTEST_FAIL_FAST=0 GTEST_BREAK_ON_FAILURE=0 GTEST_THROW_ON_FAILURE=0
    nice -n 10 make -j2 tests
) 2>&1 | tee "$test_log" || ! grep -Fxq '=== all test suites passed ===' "$test_log"; then
    echo "Windows installer build stopped because the test suite did not pass." >&2
    awk '
        function report(name)
        {
            if (name != "" && !reported[name]++) print "  " name
        }
        /^=== .* ===$/ { report(running); running = "" }
        {
            if ($1 != "[" || $3 != "]") next
            if ($2 == "RUN")
            {
                report(running)
                running = $4
            }
            if ($2 == "FAILED" && $4 ~ /[.]/) report($4)
            if ($4 == running && ($2 == "OK" || $2 == "FAILED" || $2 == "SKIPPED")) running = ""
        }
        END { report(running) }
    ' "$test_log" >&2
    exit 1
fi

nice -n 10 cmake -B build-win \
    -DCMAKE_TOOLCHAIN_FILE=vcpkg/scripts/buildsystems/vcpkg.cmake \
    -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$(pwd)/cmake/toolchain-mingw64.cmake" \
    -DVCPKG_TARGET_TRIPLET="$VCPKG_TRIPLET" \
    -DVCPKG_MANIFEST_INSTALL=ON \
    -DVCPKG_HOST_TRIPLET=x64-linux \
    -DCMAKE_BUILD_TYPE=Release

nice -n 10 cmake --build build-win --config Release --parallel 2

(cd build-win && nice -n 10 cpack -G NSIS)

mkdir -p package
mv build-win/Alienorum-*-win64.exe package/ 2>/dev/null || mv build-win/*.exe package/
echo "Installer written to package/"
ls -la package/*.exe
