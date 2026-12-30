#!/usr/bin/env bash
set -euo pipefail

source "$(dirname -- "${BASH_SOURCE[0]}")/versions.mk"
revision=$NAVY_NEWLIB_REVISION
cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")/../../libs"
mkdir -p ../runtime/build
exec 8>../runtime/build/.newlib.lock
flock 8

if [[ ! -e libc ]]; then
    staging=$(mktemp -d ../runtime/build/newlib.XXXXXXXX)
    trap 'rm -rf -- "$staging"' EXIT
    git clone --no-checkout https://github.com/zzvsjs1/newlib-navy.git "$staging"
    git -C "$staging" checkout --detach "$revision"
    mv -T "$staging" libc
    trap - EXIT
fi

[[ -d libc/.git ]] || { echo 'Expected a newlib-navy checkout in libs/libc' >&2; exit 1; }
cd libc
git diff --quiet HEAD -- || { echo 'Save tracked changes in libs/libc before updating Newlib' >&2; exit 1; }
current=$(git rev-parse HEAD)
if [[ "$current" != "$revision" ]]; then
    # Only migrate the old, detached checkout installed by the previous build.
    # Never move a developer's branch or an unrelated checkout.
    if git symbolic-ref -q HEAD >/dev/null || [[ "$current" != d14546936d65f79f8f67661b9f1cfa44b21829cc ]]; then
        echo "Expected newlib-navy $revision in $PWD, found $current" >&2
        exit 1
    fi
    git cat-file -e "$revision^{commit}" 2>/dev/null || git fetch origin "$revision"
    git checkout --detach "$revision"
fi

printf '%s\n' "$revision"
