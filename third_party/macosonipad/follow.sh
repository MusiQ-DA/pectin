#!/bin/bash
# Look for a new revision of the cellular app. With --update, move the pin in source.sh to it.
# Prints the commits and files that concern Pectin. The last line is "new=true" or "new=false".
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/source.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git clone -q --bare --filter=blob:none --single-branch --branch "$BRANCH" "$REPOSITORY" "$work/git"
cd "$work/git"
latest=$(git rev-parse HEAD)
# A rewritten branch no longer holds the pinned commit, but the server may.
git cat-file -e "$REVISION^{commit}" 2>/dev/null || git fetch -q "$REPOSITORY" "$REVISION"
echo "$BRANCH: ${REVISION:0:12} -> ${latest:0:12}"
if git diff --quiet "$REVISION" "$latest" -- "${USED[@]}" "${RELATED[@]}"; then echo "new=false"; exit; fi
git log --no-merges --format='- %h %s' "$REVISION..$latest" -- "${USED[@]}" "${RELATED[@]}" | head -40
git diff --stat "$REVISION" "$latest" -- "${USED[@]}" "${RELATED[@]}"
if [[ ${1:-} == --update ]]; then
    sed "s/^REVISION=.*/REVISION=$latest/" "$here/source.sh" > "$work/source.sh" && cat "$work/source.sh" > "$here/source.sh"
fi
echo "new=true"
