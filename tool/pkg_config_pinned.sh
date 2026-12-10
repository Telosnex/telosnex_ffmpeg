#!/usr/bin/env bash
# The pkg-config of FFmpeg's configure: it answers for the pinned static
# libaom (AOM_PREFIX) and fdk-aac (FDK_AAC_PREFIX) and fails for any other
# package, so configure cannot find a system library.
set -euo pipefail

: "${AOM_PREFIX:?AOM_PREFIX must point to the reduced libaom installation}"
: "${FDK_AAC_PREFIX:?FDK_AAC_PREFIX must point to the fdk-aac installation}"

if [[ "${1:-}" == --version ]]; then
  echo 1.8.0
  exit 0
fi
if [[ "${1:-}" == --atleast-pkgconfig-version ]]; then
  exit 0
fi

package=
for argument in "$@"; do
  case "$argument" in
    aom|aom\ *) package=aom ;;
    fdk-aac|fdk-aac\ *) package=fdk-aac ;;
  esac
done
[[ -n "$package" ]] || exit 1

if [[ "$package" == aom ]]; then
  prefix="$AOM_PREFIX"; libs="-laom"; version=3.15.3; archive=libaom.a
else
  prefix="$FDK_AAC_PREFIX"; libs="-lfdk-aac -lm"; version=2.0.3
  archive=libfdk-aac.a
fi

for argument in "$@"; do
  case "$argument" in
    --exists|--print-errors|--static|aom|aom\ *|fdk-aac|fdk-aac\ *|'>'|'>='|[0-9]*) ;;
    --cflags|--cflags-only-I)
      echo "-I$prefix/include"
      exit 0
      ;;
    --libs)
      echo "-L$prefix/lib $libs"
      exit 0
      ;;
    --variable=includedir)
      echo "$prefix/include"
      exit 0
      ;;
    --modversion)
      echo "$version"
      exit 0
      ;;
  esac
done

# --exists has no output; reaching here means the pinned installation exists.
test -f "$prefix/lib/$archive"
