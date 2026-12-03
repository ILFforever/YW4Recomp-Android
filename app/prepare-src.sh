#!/bin/bash
# Makes work/src: the main repo (upstream/, pinned to a commit of its master) with this repo's runtime changes on
# top (patches/upstream/*.patch, applied in order with git am). The Android build compiles from work/src, never from
# upstream/ itself, so upstream/ stays a clean copy of the main repo (decision 0001).
#
#   bash app/prepare-src.sh          (build.sh runs it; it redoes work/src only when the pin or a patch changed)
#
# To change the runtime: edit in work/src, commit there (git -C work/src commit), then
#   git -C work/src format-patch -o ../../patches/upstream <pin>..HEAD   (after deleting the old patch files)
# so the change lands in patches/upstream/. Uncommitted edits in work/src are lost when it is redone.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
command -v cygpath >/dev/null && ROOT="$(cygpath -m "$ROOT")"
UP="$ROOT/upstream"
SRC="$ROOT/work/src"
PATCHES="$ROOT/patches/upstream"
pin=$(git -C "$UP" rev-parse HEAD)
stamp="$pin $(cat "$PATCHES"/*.patch | sha256sum | cut -c1-16)"
if [ -f "$SRC/.yw4-src-stamp" ] && [ "$(cat "$SRC/.yw4-src-stamp")" = "$stamp" ]; then
    exit 0
fi
if [ ! -e "$SRC/.git" ]; then
    rm -rf "$SRC"
    git -C "$UP" worktree prune
    git -C "$UP" worktree add -q --detach "$SRC" "$pin"
else
    git -C "$SRC" am --abort 2>/dev/null || true
    git -C "$SRC" checkout -q --detach "$pin"
    git -C "$SRC" reset -q --hard "$pin"
fi
git -C "$SRC" -c user.name="yw4-android" -c user.email="yw4-android@localhost" am -q --committer-date-is-author-date \
    "$PATCHES"/*.patch
cp "$UP/config.local.toml" "$SRC/config.local.toml"
echo "$stamp" > "$SRC/.yw4-src-stamp"
echo "work/src: upstream $(git -C "$UP" log --oneline -1 | cut -c1-60) + $(ls "$PATCHES"/*.patch | wc -l) patch(es)"
