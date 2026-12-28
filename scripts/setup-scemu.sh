#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: $0 --source-only | --rom-dir DIR" >&2
  echo "DIR contains SC-88Pro/ and/or SD-90/. No ROMs are downloaded." >&2
  exit 2
}

case "${1:-}" in
  --source-only) [[ $# == 1 ]] || usage ;;
  --rom-dir) [[ $# == 2 ]] || usage ;;
  *) usage ;;
esac

scripts=$(cd -- "$(dirname -- "$0")" && pwd)
source "$scripts/synth-source.sh"
base=$(cd -- "$scripts/../nemu/tools/scemu" && pwd)
source_dir=$base/upstream
remote=https://github.com/superctr/sound-carcass.git
work=$(mktemp -d -- "$base/.setup.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

# An explicit archive directory selects the verified offline release.
unpack() {
  local archive=$SCEMU_ARCHIVE_DIR/$1.tar.gz digest=$2 dest=$3
  echo "$digest  $archive" | sha256sum --check --strict
  mkdir -p "$dest"
  tar -xzf "$archive" -C "$dest" --touch --no-same-owner --strip-components=1
}

# A second fetch may see no new parent commits after an interrupted update.
# Check the incoming gitlink explicitly before advancing the installed tree.
check_sljit() {
  local dir=$1 revision=$2 sljit
  sljit=$(git -C "$dir" rev-parse "$revision:thirdparty/sljit")
  if [[ ! -e $dir/thirdparty/sljit/.git ]]; then
    git -C "$dir" submodule update --init --depth 1 -- thirdparty/sljit
  fi

  if ! git -C "$dir/thirdparty/sljit" cat-file -e "$sljit^{commit}" 2>/dev/null; then
    git -C "$dir/thirdparty/sljit" fetch --depth 1 --no-tags origin "$sljit"
  fi
}

prepare_sources() {
  local dir=$source_dir revision
  if [[ -L $dir || -f $dir/.git || ( -e $dir && ! -f $dir/.revision ) ]]; then
    echo "Unrecognised source directory at $dir. Move it aside before running setup." >&2
    exit 1
  fi

  if [[ -n ${SCEMU_ARCHIVE_DIR:-} ]]; then
    # Reuse an installed version offline without downgrading it.
    [[ -f $dir/.revision ]] && return 0
    dir=$work/src
    unpack sound-carcass 099ddfbfe8d9d6c83027996f784c1f1af65fd29c2570fca8de422e792c1f21b3 "$dir"
    unpack sljit f092c13343bd9aab1060c2750856de91126968f80f641f767735649091cbd508 "$dir/thirdparty/sljit"
    revision='bb178d1540d83e473df739a113c79d17699a7aaa a0020dd49a21020434ff838fc308626c48cd8f05'
  else
    if [[ ! -d $dir/.git ]]; then
      dir=$work/src
    fi

    update_synth_source "$dir" "$remote" check_sljit
    if [[ $dir != "$source_dir" ]]; then
      echo '/.revision' >> "$dir/.git/info/exclude"
    fi

    git -C "$dir" submodule update --checkout --no-fetch -- thirdparty/sljit
    revision="$(git -C "$dir" rev-parse HEAD) $(git -C "$dir/thirdparty/sljit" rev-parse HEAD)"
  fi

  if [[ ! -f $dir/.revision || $(<"$dir/.revision") != "$revision" ]]; then
    printf '%s\n' "$revision" > "$dir/.revision"
  fi

  if [[ $dir != "$source_dir" ]]; then
    if [[ -e $source_dir ]]; then
      # The old archive has no Git index to distinguish local edits.
      mv -T "$source_dir" "$base/upstream.archive"
      echo "Previous source snapshot preserved at $base/upstream.archive"
    fi
    mv -T "$dir" "$source_dir"
  fi
}

prepare_sources
read -r scemu sljit < "$source_dir/.revision"
echo "Sound Carcass $scemu, SLJIT $sljit"
[[ $1 == --rom-dir ]] || exit 0
rom_dir=$(realpath -e -- "$2")

# Stage and verify local copies before replacing any installed image. In
# particular, seeking on WSL must never reopen files on a Windows mount.
files=()
verify() {
  local path=$1 digest=$2
  mkdir -p -- "$work/roms/${path%/*}"
  # A Windows mount may mark every file as executable and world-readable.
  install -m 600 -- "$rom_dir/$path" "$work/roms/$path"
  (cd "$work/roms" && echo "$digest  $path" | sha256sum --check --strict)
  files+=("$path")
}

if [[ -d $rom_dir/SC-88Pro ]]; then
  verify 'SC-88Pro/sc88pro_control.bin' efcdbe43f5810d34cb774edfdd4e785a7ce77f5646e94addcf2ee5a217e53234
  verify 'SC-88Pro/Combined Wave/sc88pro_wave.bin' 51219f2163798a343ea5e0dfb72d1cf3e37ba7f289cb837e0c70916e07d89afe
fi

if [[ -d $rom_dir/SD-90 ]]; then
  verify 'SD-90/sd90_v1.03.bin' 717f9d279cdb112503e7359e0f7360f23ab26fe3fd4a4844db6a98f4b5b3debf
  verify 'SD-90/sd80wave.bin' a650637ea0ff9a8e746f5a994f78db468b2bb42f845ad8ff7c595eb19e51e204
fi

[[ ${#files[@]} -gt 0 ]] || usage
for path in "${files[@]}"; do
  dest=$base/roms/$path
  if [[ $(realpath -m -- "${dest%/*}") != "${dest%/*}" ]]; then
    echo "ROM destination directory must not be a symbolic link: ${dest%/*}" >&2
    exit 1
  fi
  mkdir -p -- "${dest%/*}"
  mv -fT -- "$work/roms/$path" "$dest"
done

echo "Verified ROMs installed at $base/roms. Rebuild NEMU to enable the backend."
