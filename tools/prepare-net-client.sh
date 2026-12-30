#!/usr/bin/env bash
# Build and package only. Nothing in this script launches NEMU or the client.
set -euo pipefail

source "$(dirname -- "${BASH_SOURCE[0]}")/net-test-common.sh"
if [[ ${!#} == --tap || ${!#} == --slirp ]]; then
    setup_net_test "$@"
else
    setup_net_test "$@" --slirp
fi
build_net_client

cp "$kernel_image" "$work/ready/kernel.bin"
cp "$nemu_binary" "$work/ready/nemu"
cp "$root/nanos-lite/vendor/lwip/COPYING" "$work/ready/lwip-COPYING"
client_build="$root/navy-apps/tests/net-api/build"
mkdir -p "$client_build"
output=$(mktemp -d "$client_build/ready-$profile.XXXXXX")
mv "$work/ready/"* "$output/"
printf 'Prepared %s client, kernel and emulator in %s\n' "$profile" "$output"
