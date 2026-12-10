#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
destination="$root/third_party/fdk-aac"
# Fedora's fdk-aac-free 2.0.3 (branch stripped5).
revision=9896ddc0d08bb3f764f01d5e372bec1c068ad8f5

if [[ -d "$destination/.git" ]]; then
  actual="$(git -C "$destination" rev-parse HEAD)"
  [[ "$actual" == "$revision" ]] || {
    echo "fdk-aac checkout has $actual; expected pinned $revision" >&2
    exit 1
  }
  echo "fdk-aac already pinned at $revision"
  exit 0
fi
if [[ -e "$destination" ]] &&
    [[ -n "$(find "$destination" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
  echo "Refusing to replace non-empty $destination" >&2
  exit 1
fi

rm -rf "$destination"
git clone --filter=blob:none --no-checkout \
  https://gitlab.freedesktop.org/wtaymans/fdk-aac-stripped.git "$destination"
git -C "$destination" fetch --depth 1 origin "$revision"
git -C "$destination" checkout --detach "$revision"
[[ "$(git -C "$destination" rev-parse HEAD)" == "$revision" ]]
echo "Fetched fdk-aac at $revision"
