#!/usr/bin/env bash
# Looks for upstream release tags newer than the GIT_TAGs in CMakeLists.txt. If there are any, bumps
# them in the working tree, builds, runs the tests and writes upstream-report.md.
# Writes tag= and status= (current | passed | failed) to $GITHUB_OUTPUT.
set -euo pipefail

out=${GITHUB_OUTPUT:-/dev/null}

# The newest release tag of repository $1. It looks like the pinned tag $2, with two or three numbers
# whatever the pin has (v1.4 -> v1.4.1, v1.5), so rc/beta tags drop out.
# shortcut: four numbers count only when the pin has them, because in zlib they are development versions
# (a libjpeg-turbo 3.1.4.1 is missed); a beta named like a release (3.1.90) is reported as one, and hides
# lower releases after it (3.1.5); a renamed tag scheme is not detected, re-pin by hand.
newest() {
    local sep version regex more=2
    case $2 in *.*) sep='[.]' ;; *_*) sep=_ ;; *) sep=- ;; esac
    version=$(grep -oE "[0-9]+($sep[0-9]+)+" <<< "$2" | head -n 1)
    [ "$(grep -oE "$sep" <<< "$version" | wc -l)" -lt 3 ] || more=3
    regex="^$(sed -E "s/$version/#/; s/[.]/[.]/g; s/#/[0-9]+($sep[0-9]+){1,$more}/" <<< "$2")\$"
    git ls-remote --tags --refs "$1" | sed 's|.*refs/tags/||' | grep -E "$regex" | sort -V | tail -n 1
}

# "repository tag" of every C library: first the wrapped one, then those it needs. Not the C++17 stand-ins.
pins=$(tr -d '\r' < CMakeLists.txt | awk '$1 == "GIT_REPOSITORY" { r = $2 } $1 == "GIT_TAG" { print r, $2 }' |
       grep -vE '/(expected|span-lite)[.]git ')
tags='' news=''
while read -r repo current; do
    latest=$(newest "$repo" "$current")
    if [ "$(printf '%s\n%s\n' "$current" "$latest" | sort -V | tail -n 1)" = "$current" ]; then
        echo "$repo: $current is the newest release tag"
        continue
    fi
    echo "$repo: $latest is newer than the pinned $current"
    sed -i -E "\|GIT_REPOSITORY[[:space:]]+$repo|,/GIT_TAG/s|(GIT_TAG[[:space:]]+)[^[:space:]#]+|\1$latest|" CMakeLists.txt
    [ "$repo $current" = "$(head -n 1 <<< "$pins")" ] || latest="$(basename "$repo" .git) $latest"
    tags+="${tags:+, }$latest"
    news+="Upstream \`$repo\` has a new release \`$latest\` (pinned: \`$current\`)."$'\n\n'
done <<< "$pins"

if [ -z "$tags" ]; then
    echo "status=current" >> "$out"
    exit 0
fi

log=$(mktemp)
if { cmake -S . -B build-upstream -DCMAKE_BUILD_TYPE=Release &&
     cmake --build build-upstream --config Release --parallel &&
     ctest --test-dir build-upstream -C Release --output-on-failure; } > "$log" 2>&1; then
    status=passed
else
    status=failed
fi
echo "build and tests with $tags: $status"

{
    printf '%s' "$news"
    echo "Build and tests against \`$tags\` on $(uname -s): **$status**."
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

echo "tag=$tags" >> "$out"
echo "status=$status" >> "$out"
