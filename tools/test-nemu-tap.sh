#!/usr/bin/env bash
# All link changes disappear with this process, including after a failed check.
set -euo pipefail

helper=$(dirname -- "${BASH_SOURCE[0]}")/nemu-tap.sh
unshare --user --map-root-user --net bash -s -- "$helper" <<'TEST'
set -euo pipefail
helper=$1
unset SUDO_UID

reject() {
    if bash "$helper" "$@" 2>/dev/null; then
        printf 'Unexpected success running nemu-tap.sh %s\n' "$*" >&2
        exit 1
    fi
}

absent() {
    if ip link show dev "$1" >/dev/null 2>&1; then
        printf 'Unexpected interface %s\n' "$1" >&2
        exit 1
    fi
}

ip link add br0 type bridge
ip link add br1 type bridge
ip link set br1 up
ip link set lo up
reject up missing tap0
reject up lo tap0
reject up br0 tap0
ip link set br0 up
reject up br0 'tap%d'
reject up br0 tap0 -1
reject up br0 tap0 4294967295
absent tap0

ip tuntap add dev foreign mode tap
ip link set dev foreign master br0
reject up br0 foreign
reject down br0 foreign
ip link show dev foreign >/dev/null

bash "$helper" up br0 tap0
ip -j -d link show dev tap0 | python3 -c '
import json, sys
link, = json.load(sys.stdin)
assert link["master"] == "br0" and "UP" in link["flags"]
info = link["linkinfo"]
assert info["info_kind"] == "tun" and info["info_data"]["type"] == "tap"
assert info["info_data"]["persist"] and info["info_data"]["user"] in (0, "0", "root")
'
reject up br0 tap0
reject down br1 tap0
ip link set dev tap0 nomaster
reject down br0 tap0
ip link set dev tap0 master br0
ip link show dev tap0 >/dev/null
bash "$helper" down br0 tap0
absent tap0
ip link show dev br0 >/dev/null

# Fail after creation, while configuring the new link. Rollback must leave
# both the existing bridge and another user's TAP untouched.
ip() {
    if [[ $* == "link set dev tap-fail "* ]]; then
        return 1
    fi
    command ip "$@"
}
export -f ip
reject up br0 tap-fail 0
unset -f ip
absent tap-fail
ip link show dev foreign >/dev/null
ip link show dev br0 >/dev/null
echo 'NEMU TAP BRIDGE PASS'
TEST
