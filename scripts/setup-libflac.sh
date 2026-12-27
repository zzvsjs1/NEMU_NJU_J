#!/usr/bin/env bash
# Invoked by libs/libflac/Makefile only when the cached checkout is missing.
set -euo pipefail

version=$1
revision=$2
lib=$(cd -- "$(dirname -- "$0")/../navy-apps/libs/libflac" && pwd)
if [[ -e $lib/repo ]]; then
  echo "Incomplete libFLAC checkout in $lib/repo. Move it aside before retrying." >&2
  exit 1
fi

# Publish a complete source tree atomically. Concurrent recursive makes may
# fetch the same dependency, but must never see a partially populated repo.
work=$(mktemp -d "$lib/.fetch.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
git -c advice.detachedHead=false clone --depth=1 --branch "$version" --filter=blob:none --sparse \
  https://github.com/xiph/flac.git "$work/repo"
git -C "$work/repo" sparse-checkout set include src/libFLAC
[[ $(git -C "$work/repo" rev-parse HEAD) == "$revision" ]] || { echo 'Unexpected libFLAC release commit' >&2; exit 1; }
mv -nT "$work/repo" "$lib/repo"
