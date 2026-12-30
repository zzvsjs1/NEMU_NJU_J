#!/usr/bin/env bash
# Source this file and call setup_net_test once per ISA. The shell owns one
# build directory and, for tests that need it, one loopback server.
cleanup_net_test() {
    if [[ -n $server_pid ]]; then
        # The server may already have exited after reporting a protocol error.
        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi

    rm -rf -- "$work"
}

setup_net_test() {
    local preset nemu_isa profile=nanos expected_a='CONFIG_RV32E_A=y' standalone=0
    root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
    isa=riscv64

    if [[ ${1:-} == --bare ]]; then
        profile=am
        expected_a='# CONFIG_RV32E_A is not set'
        shift
    elif [[ ${1:-} == --standalone ]]; then
        standalone=1
        shift
    fi

    if (( $# )) && [[ $1 != --slirp && $1 != --tap ]]; then
        isa=$1
        shift
    fi

    suite=${1:-}
    if (( standalone )) && [[ -z $suite ]]; then
        suite=--slirp
    fi

    if [[ $profile == am && $suite == --tap ]]; then
        echo "Use tools/check-net-tap.sh for TAP guest tests" >&2
        return 2
    fi

    if (( $# > 1 )) || [[ -n $suite && $suite != --slirp && $suite != --tap ]]; then
        printf 'Usage: %s [riscv32|riscv32e|riscv64|x86|mips32] [--slirp|--tap]\n' "$0" >&2
        return 2
    fi

    unset ISA ARCH GUEST_ISA ENGINE RV32E_A NAVY_RUNTIME NEMU_NET NEMU_NET_HOST_LOOPBACK NEMU_NET_HOSTFWD NEMU_NET_MAC NEMU_TAP
    unset NEMU_DEFCONFIG COMPILE_COMMANDS NEMU_X86_JIT NEMU_DISK_SNAPSHOT NET_LAN_STANDBY NET_TEST_HOST NET_SERVER_TEST
    export PATH="$PATH:/opt/riscv/bin"
    export SDL_VIDEODRIVER=dummy NEMU_SDCARD=

    if [[ $suite == --slirp ]]; then
        # An explicit gateway test must never silently skip a missing dependency.
        export NEMU_SLIRP=1 NEMU_JIT_STATS=1
    elif [[ $suite == --tap ]]; then
        # Prove that the guest can reach the LAN without a userspace gateway.
        export NEMU_SLIRP=0 NEMU_JIT_STATS=1
    fi

    nemu_isa=$isa
    preset="$isa-am-headless-jit_defconfig"
    engines=(interpreter jit)
    jit_banner=

    case "$isa" in
        riscv64)
            jit_banner='jit: RISC-V64 native code arena ='

            if [[ -n $suite ]]; then
                preset=riscv64-am-headless-jit-stats_defconfig
            fi
            ;;
        riscv32)
            jit_banner='jit: RISC-V32 x86-64 code cache enabled'
            ;;
        x86)
            preset=x86-am-jit_defconfig
            jit_banner='jit: x86 x86-64 code cache enabled'

            # x86 only prints its disabled banner when statistics are requested.
            export NEMU_JIT_STATS=1
            ;;
        mips32)
            preset=mips32-am-headless_defconfig
            engines=(interpreter)
            ;;
        riscv32e)
            preset="riscv32e-$profile-headless_defconfig"
            nemu_isa=riscv32
            engines=(interpreter)
            ;;
        *)
            printf 'Unsupported ISA %s\n' "$isa" >&2
            return 2
            ;;
    esac

    server_pid=
    work=$(mktemp -d)
    trap cleanup_net_test EXIT
    export AM_HOME="$work/abstract-machine" NEMU_HOME="$work/nemu" NAVY_HOME="$work"
    nemu_binary="$NEMU_HOME/build/$nemu_isa-nemu-interpreter"

    prepare_net_sources

    if (( standalone )); then
        # A standalone emulator uses the headless CPU preset, but takes
        # the normal SDL audio default from Kconfig. Only edit a local copy.
        mkdir "$NEMU_HOME/configs"
        sed '/^CONFIG_AUDIO_DUMMY=/d' "$root/nemu/configs/$preset" > "$NEMU_HOME/configs/$preset"
    else
        ln -s "$root/nemu/configs" "$NEMU_HOME/"
        export SDL_AUDIODRIVER=dummy
    fi

    if ! make -s -C "$NEMU_HOME" "$preset" >"$work/build.log" 2>&1 ||
        ! make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app >>"$work/build.log" 2>&1; then
        cat "$work/build.log" >&2
        return 1
    fi

    # RV32E shares the RV32 binary name. Check the actual generated variant.
    if [[ $isa == riscv32e ]]; then
        if ! grep -qxF 'CONFIG_RVE=y' "$NEMU_HOME/.config" || ! grep -qxF "$expected_a" "$NEMU_HOME/.config"; then
            printf 'Unexpected RV32E configuration in %s\n' "$preset" >&2
            return 1
        fi
    fi
}

prepare_net_sources() {
    local dir entry lib

    # Recursive builds write under tools/ as well as the main build directory.
    # Reuse source inputs, including an existing SoftFloat checkout, but no outputs.
    mkdir -p "$NEMU_HOME/tools" "$AM_HOME"/{am,klib}
    ln -s "$root"/nemu/{Makefile,Kconfig,scripts,src} "$NEMU_HOME/"
    ln -s "$root/nemu/tools/difftest.mk" "$NEMU_HOME/tools/"

    for dir in include tools/kconfig tools/fixdep tools/softfloat; do
        mkdir -p "$NEMU_HOME/$dir"

        for entry in "$root/nemu/$dir"/*; do
            case "${entry##*/}" in
                config|generated|build) continue ;;
            esac

            ln -s "$entry" "$NEMU_HOME/$dir/"
        done
    done

    ln -s "$root"/abstract-machine/{Makefile,scripts} "$AM_HOME/"

    for lib in am klib; do
        ln -s "$root/abstract-machine/$lib"/{Makefile,include,src} "$AM_HOME/$lib/"
    done
}

build_net_kernel() {
    # resources.S depends on a disk timestamp. Keep both it and the kernel
    # output private, including when building a normal client boot image.
    mkdir -p "$work/kernel/build"
    ln -s "$root"/nanos-lite/{Makefile,include,resources,tests,vendor} "$work/kernel/"
    cp -a "$root/nanos-lite/src" "$work/kernel/"
    : > "$work/kernel/build/ramdisk.img"
    kernel_image="$work/kernel/build/nanos-lite-$isa-nemu.bin"

    if ! NAVY_HOME="$root/navy-apps" make -s -j"${JOBS:-4}" -C "$work/kernel" ARCH="$isa-nemu" \
            FS_MODE=fat32 NANOS_NET=1 "$@" image >>"$work/build.log" 2>&1; then
        tail -100 "$work/build.log" >&2
        return 1
    fi
}

start_net_test_server() {
    # The server publishes its ports only after both protocols have bound.
    # Keep the sockets open throughout the guest build to avoid a port race.
    coproc SERVER {
        exec python3 "$root/tools/net-test-server.py" "$@"
    }
    server_pid=$SERVER_PID

    if ! read -r -t 5 port dns_port <&"${SERVER[0]}"; then
        echo "Local network fixture failed to start" >&2
        return 1
    fi
}

build_net_client() {
    local runtime=pthread app test_dns_port=${2:-}
    local -a options=(NET_THREAD_TEST=0)

    # The TAP test has a peer on an isolated subnet. A standalone LAN boot
    # must not send test traffic to an arbitrary machine on the real LAN.
    if [[ $suite == --tap ]]; then
        if (( $# )); then
            options+=(NET_TEST_HOST="$1" NET_TEST_PORT=18080 NET_SERVER_TEST=1)
        else
            options+=(NET_LAN_STANDBY=1)
        fi
    elif [[ -n $test_dns_port ]]; then
        options=(NET_THREAD_TEST=1 NET_TEST_PORT="$1")
    fi

    build_net_kernel NANOS_INIT=net-api NANOS_NET_TEST=0 NET_TEST_DNS_PORT="$test_dns_port"

    profile=$isa

    if [[ $isa == riscv64 ]]; then
        runtime=cxx-pthread
        profile=$isa-cxx
    fi

    # The selected peer port is compiled into main.o. Build in a fresh directory
    # so a previous port cannot leak into the executable via the Navy cache.
    mkdir "$work/client"
    ln -s "$root/navy-apps/tests/net-api"/{Makefile,main.c,lan.c,socket.cpp,thread_*} "$work/client/"

    if ! NAVY_HOME="$root/navy-apps" make -s -j"${JOBS:-4}" -C "$work/client" ISA="$isa" \
            NAVY_RUNTIME="$runtime" "${options[@]}" app >>"$work/build.log" 2>&1; then
        tail -80 "$work/build.log" >&2
        return 1
    fi

    app="$work/client/build/net-api-$profile"

    if [[ $runtime == cxx-pthread ]]; then
        python3 "$root/tools/check-navy-cxx-elf.py" "$app"
    fi

    # Keep the prepared image private. Client checks use a copy-on-write
    # view of this file, and the standalone bundle installs its own copy.
    mkdir -p "$work/fsimg/bin" "$work/ready/build"
    cp "$app" "$work/fsimg/bin/net-api"
    python3 "$root/navy-apps/scripts/mkfat32.py" "$work/fsimg" "$work/ready/build/ramdisk.img"
}

select_net_engine() {
    if [[ $1 == interpreter ]]; then
        export NEMU_DISABLE_JIT=1
    else
        export NEMU_DISABLE_JIT=0
    fi
}

check_net_engine() {
    local engine=$1 log=$2 disabled_banner='jit: disabled by NEMU_DISABLE_JIT=1'

    if [[ -z $jit_banner ]]; then
        # These presets have no JIT, so no run-time toggle banner is emitted.
        [[ $engine == interpreter ]] && grep -qx 'CONFIG_ENGINE_INTERPRETER=y' "$NEMU_HOME/.config" &&
            ! grep -Eq '^CONFIG_[A-Z0-9_]+_JIT=y$' "$NEMU_HOME/.config"
    elif [[ $engine == interpreter ]]; then
        [[ $(grep -Fc "$disabled_banner" "$log") == 1 ]] && ! grep -qF "$jit_banner" "$log"
    else
        if [[ $engine != jit || $(grep -Fc "$jit_banner" "$log") != 1 ]] || grep -qF "$disabled_banner" "$log"; then
            return 1
        fi

        # The gateway presets collect execution statistics on every JIT target.
        [[ -z $suite ]] || grep -Eq 'JIT instructions = [1-9][0-9]*' "$log"
    fi
}

check_net_trap() {
    local log=$1 expected=${2:-HIT GOOD TRAP}

    # A monitor quit can also return zero. Require exactly one guest halt.
    [[ $(grep -Ec 'HIT (GOOD|BAD) TRAP' "$log") == 1 ]] && grep -qF "$expected" "$log"
}
