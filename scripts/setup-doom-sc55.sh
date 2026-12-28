#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: $0 --source-only | --rom-dir DIR | --rom-archive FILE" >&2
}

case "${1:-}" in
  --source-only) [[ $# == 1 ]] || { usage; exit 2; } ;;
  --rom-dir|--rom-archive) [[ $# == 2 ]] || { usage; exit 2; } ;;
  *) usage; exit 2 ;;
esac

mode=$1
scripts=$(cd -- "$(dirname -- "$0")" && pwd)
source "$scripts/synth-source.sh"
doom=$(cd -- "$scripts/../navy-apps/apps/doom" && pwd)
sc55=$doom/sc55
checkout=$sc55/upstream
remote=https://github.com/jcmoyer/Nuked-SC55.git

work=$(mktemp -d -- "$sc55/.setup.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

# The sound driver patch is based on this revision. Prepare a fresh checkout
# before make evaluates the list of Doom sources. Keep existing checkouts intact.
if [[ ! -e $doom/repo ]]; then
  doom_revision=548da4b0556470365582b709b1f8898a95782e0e
  git init -q "$work/doomgeneric"
  git -C "$work/doomgeneric" remote add origin https://github.com/zzvsjs1/doomgeneric.git
  git -C "$work/doomgeneric" fetch --depth=1 origin "$doom_revision"
  git -C "$work/doomgeneric" checkout -q --detach "$doom_revision"
  mv -T "$work/doomgeneric" "$doom/repo"
fi

# The old release was a shallow, detached clone with a tag-only refspec.
# Preserve the entire checkout, including any local test artefacts.
dir=$checkout
if [[ ! -e $checkout && ! -L $checkout ]]; then
  dir=$work/upstream
elif [[ ! -L $checkout && -d $checkout/.git &&
        $(git -C "$checkout" rev-parse HEAD) == 02f6e3d7bad89af33514bd48211bb950f8ad0e6b &&
        $(git -C "$checkout" config --get remote.origin.fetch) == '+refs/tags/0.7.0:refs/tags/0.7.0' ]]; then
  if ! git -C "$checkout" diff --quiet HEAD ||
     [[ -n $(git -C "$checkout" ls-files --others -- src/backend) ]]; then
    echo "Local changes in $checkout. Preserve them before updating." >&2
    exit 1
  fi
  dir=$work/upstream
fi

# Check the exact incoming sources before replacing a working emulator.
# The staged build uses the same strict patches as the NEMU build.
check_sc55_sources() {
  local repo=$1 revision=$2 backend=$work/src/backend generated=$work/sc55/generated
  git -C "$repo" archive "$revision" src/backend | tar -x -C "$work"
  mkdir -p "$generated"
  ln -s "$sc55"/{rules.mk,h8_rules.mk,*.patch} "$work/sc55/"

  sed 's|^#include "lcd.h"$|#include "headless_lcd.h" // Navy Doom adaptation (2026-11-28): use the headless LCD interface.|' \
    "$backend/mcu.cpp" > "$generated/mcu.cpp"

  # The rest of rom_io.cpp relies on the desktop file loader.
  {
    sed -n '1,/^ \*\//p' "$backend/rom_io.cpp"
    echo '// Navy Doom adaptation (2026-11-28): extract unscramble() from rom_io.cpp for the guest build.'
    echo '#include <cstdint>'
    sed -n '/^void unscramble(/,/^}/p' "$backend/rom_io.cpp"
  } > "$generated/unscramble.cpp"

  if ! grep -q '^#include "headless_lcd.h"' "$generated/mcu.cpp" ||
     ! grep -q '^void unscramble(' "$generated/unscramble.cpp"; then
    echo "Nuked-SC55 $revision needs an updated headless adapter." >&2
    exit 1
  fi

  awk '{printf "{\"%s\", SHA256_ToDigest(\"%s\")},\n", $2, $1}' "$sc55/SHA256SUMS" > "$generated/roms.inc"
  make -s -C "$work" -f sc55/rules.mk SC55_BACKEND=src/backend sc55-prepare
}

update_synth_source "$dir" "$remote" check_sc55_sources

if [[ $dir != "$checkout" ]]; then
  if [[ -e $checkout ]]; then
    mv -T "$checkout" "$sc55/upstream.0.7.0"
    echo "Previous release preserved at $sc55/upstream.0.7.0"
  fi
  mv -T "$dir" "$checkout"
fi

mkdir -p "$sc55/generated"
for name in mcu.cpp unscramble.cpp roms.inc; do
  if ! cmp -s "$work/sc55/generated/$name" "$sc55/generated/$name"; then
    mv -fT "$work/sc55/generated/$name" "$sc55/generated/$name"
  fi
done

printf 'Nuked-SC55 %s source ready at %s\n' "$(git -C "$checkout" rev-parse HEAD)" "$checkout"
[[ $mode != --source-only ]] || exit 0

rom_input=$(realpath -e -- "$2")
mkdir "$work/roms"
mapfile -t names < <(awk '{print $2}' "$sc55/SHA256SUMS")

if [[ $mode == --rom-archive ]]; then
  # Verify that every selected member is a single ordinary file before any
  # extraction. In particular, a link or duplicate must never redirect a write.
  cp -- "$rom_input" "$work/archive"
  LC_ALL=C cmake -E tar tvf "$work/archive" -- "${names[@]}" > "$work/members"

  for name in "${names[@]}"; do
    if ! awk -v name="$name" '$NF == name && /^-/ && NF == 9 {n++} END {exit n != 1}' "$work/members"; then
      echo "Expected one regular top-level archive member named $name" >&2; exit 1
    fi
  done

  [[ $(wc -l < "$work/members") == "${#names[@]}" ]] || { echo 'Unexpected archive members' >&2; exit 1; }
  (cd "$work/roms" && cmake -E tar xf "$work/archive" -- "${names[@]}")
else
  for name in "${names[@]}"; do cp -- "$rom_input/$name" "$work/roms/$name"; done
fi

for name in "${names[@]}"; do
  if [[ ! -f $work/roms/$name || -L $work/roms/$name ]]; then
    echo "Expected a regular SC-55 ROM file: $name" >&2; exit 1
  fi
done

(cd "$work/roms" && sha256sum --strict --check "$sc55/SHA256SUMS")

mkdir -p "$doom/game"
[[ ! -L $doom/game/sc55 ]] || { echo "ROM destination is a symbolic link: $doom/game/sc55" >&2; exit 1; }

if [[ -d $doom/game/sc55 ]]; then
  # Matching content always represents the same revision. Re-running setup
  # can repair individual missing files without disturbing other game assets.
  for name in "${names[@]}"; do mv -fT "$work/roms/$name" "$doom/game/sc55/$name"; done
else
  mv -T "$work/roms" "$doom/game/sc55"
fi

printf 'Verified SC-55 v1.21 ROMs installed at %s\n' "$doom/game/sc55"
