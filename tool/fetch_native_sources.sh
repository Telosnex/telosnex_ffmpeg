#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
# hook/build.dart sets TELOSNEX_FFMPEG_THIRD_PARTY to a directory outside the
# package.
third_party="${TELOSNEX_FFMPEG_THIRD_PARTY:-$root/third_party}"
ffmpeg_commit=74e4393595cf2b5857f0da925c4e0dd74ea306e5
aom_commit=b141d9c45db236335351c8a4b2a14b3ade27c937
zlib_commit=99623ef7097352da7993ba614161fd6a311e046e
# Fedora's fdk-aac-free 2.0.3: the FDK AAC decoder without HE-AAC, HE-AAC v2
# and xHE-AAC (branch stripped5).
fdk_aac_commit=9896ddc0d08bb3f764f01d5e372bec1c068ad8f5

fetch_at_commit() {
  local name="$1"
  local url="$2"
  local commit="$3"
  local destination="$4"

  if [[ -d "$destination/.git" ]]; then
    local actual
    actual="$(git -C "$destination" rev-parse HEAD)"
    if [[ "$actual" == "$commit" ]]; then
      echo "$name already pinned at $commit"
      return
    fi
    echo "$name checkout has unexpected HEAD $actual; expected $commit" >&2
    echo "Remove $destination explicitly before replacing it." >&2
    exit 1
  fi
  if [[ -e "$destination" ]] &&
      [[ -n "$(find "$destination" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
    echo "Refusing to replace non-empty $destination" >&2
    exit 1
  fi

  # Fetch only the pinned commit into a temporary directory, then rename it,
  # so an interrupted fetch leaves no partial checkout at $destination.
  rm -rf "$destination"
  local partial="$destination.partial.$$"
  rm -rf "$partial"
  mkdir -p "$(dirname "$destination")"
  git init -q "$partial"
  git -C "$partial" remote add origin "$url"
  git -C "$partial" fetch -q --depth 1 origin "$commit"
  git -C "$partial" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
  local actual
  actual="$(git -C "$partial" rev-parse HEAD)"
  [[ "$actual" == "$commit" ]] || {
    echo "$name checkout verification failed: $actual" >&2
    rm -rf "$partial"
    exit 1
  }
  mv "$partial" "$destination"
  echo "Fetched $name at $commit"
}

fetch_at_commit FFmpeg https://github.com/FFmpeg/FFmpeg.git \
  "$ffmpeg_commit" "$third_party/ffmpeg"
fetch_at_commit libaom https://aomedia.googlesource.com/aom \
  "$aom_commit" "$third_party/aom"
fetch_at_commit zlib https://github.com/madler/zlib.git \
  "$zlib_commit" "$third_party/zlib"
fetch_at_commit fdk-aac https://gitlab.freedesktop.org/wtaymans/fdk-aac-stripped.git \
  "$fdk_aac_commit" "$third_party/fdk-aac"
fetch_at_commit opus https://github.com/xiph/opus.git 22244de5a79bd1d6d623c32e72bf1954b56235be "$third_party/opus"
