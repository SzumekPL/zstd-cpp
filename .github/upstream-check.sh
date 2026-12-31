#!/usr/bin/env bash
# Looks for an upstream release tag newer than the GIT_TAG in CMakeLists.txt. If there is one,
# bumps GIT_TAG in the working tree, builds, runs the tests and writes upstream-report.md.
# Writes tag= and status= (current | passed | failed) to $GITHUB_OUTPUT.
set -euo pipefail

out=${GITHUB_OUTPUT:-/dev/null}
# The wrapped library is the first FetchContent_Declare; later ones (the C++17 stand-ins) are not tracked.
get() { tr -d '\r' < CMakeLists.txt | sed -nE "s/^[[:space:]]*$1[[:space:]]+([^[:space:]#]+).*/\1/p" | head -n 1; }

repo=$(get GIT_REPOSITORY)
current=$(get GIT_TAG)
# Release tags have the same shape as the pinned one (v4.1.1 -> ^v[0-9]+[.][0-9]+[.][0-9]+$), so rc/beta tags drop out.
# shortcut: a renamed upstream tag scheme is not detected; re-pin by hand when upstream changes it.
regex="^$(printf '%s' "$current" | sed -E 's/[0-9]+/#/g; s/[.]/[.]/g; s/#/[0-9]+/g')\$"
latest=$(git ls-remote --tags --refs "$repo" | sed 's|.*refs/tags/||' | grep -E "$regex" | sort -V | tail -n 1)

if [ "$(printf '%s\n%s\n' "$current" "$latest" | sort -V | tail -n 1)" = "$current" ]; then
    echo "$repo: $current is the newest release tag"
    echo "status=current" >> "$out"
    exit 0
fi
echo "$repo: $latest is newer than the pinned $current"

sed -i -E "0,/^[[:space:]]*GIT_TAG[[:space:]]/s|^([[:space:]]*GIT_TAG[[:space:]]+)[^[:space:]#]+|\1$latest|" CMakeLists.txt

log=$(mktemp)
if { cmake -S . -B build-upstream -DCMAKE_BUILD_TYPE=Release &&
     cmake --build build-upstream --config Release --parallel &&
     ctest --test-dir build-upstream -C Release --output-on-failure; } > "$log" 2>&1; then
    status=passed
else
    status=failed
fi
echo "build and tests with $latest: $status"

{
    echo "Upstream \`$repo\` has a new release \`$latest\` (pinned: \`$current\`)."
    echo
    echo "Build and tests against \`$latest\` on $(uname -s): **$status**."
    echo
    echo "Change to apply in \`CMakeLists.txt\`:"
    echo
    echo '```diff'
    git diff -- CMakeLists.txt
    echo '```'
    echo
    echo '<details><summary>Last 100 lines of the build and test log</summary>'
    echo
    echo '```'
    tail -n 100 "$log"
    echo '```'
    echo
    echo '</details>'
} > upstream-report.md

echo "tag=$latest" >> "$out"
echo "status=$status" >> "$out"
