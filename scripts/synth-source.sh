# Shared by the two synthesiser setup scripts. A caller may check the new
# revision before advancing the checkout used by offline builds.
update_synth_source() {
  local dir=$1 remote=$2 check=${3:-} changes revision
  if [[ -L $dir || ( -e $dir && ! -d $dir/.git ) ]]; then
    echo "Expected a Git checkout at $dir. Move it aside before running setup." >&2
    return 1
  fi

  if [[ -d $dir/.git ]]; then
    changes=$(git -C "$dir" status --porcelain --ignore-submodules=none)
    if [[ -n $changes ]]; then
      echo "Local changes in $dir. Preserve them before updating." >&2
      return 1
    fi

    git -C "$dir" fetch --no-tags --no-recurse-submodules "$remote" HEAD:refs/remotes/origin/HEAD
  else
    git clone --no-tags --depth 1 "$remote" "$dir"
  fi

  # A fast-forward merge can report success when local commits are ahead.
  # Require the installed version to be an ancestor of the remote tip.
  revision=$(git -C "$dir" rev-parse refs/remotes/origin/HEAD)
  if ! git -C "$dir" merge-base --is-ancestor HEAD "$revision"; then
    echo "Local commits in $dir differ from GitHub. Preserve them before updating." >&2
    return 1
  fi

  if [[ -n $check ]]; then
    "$check" "$dir" "$revision"
  fi

  git -C "$dir" merge --ff-only "$revision"
}
