# Build the real device against a small MMIO bus, independent of NEMU's active ISA.
NET_TEST_FLAGS = -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter $(CXXFLAGS) -UNDEBUG \
  -I"$$work" -I../../include -DCONFIG_ISA_riscv=1
NET_DEVICE = ../../src/device/net.cc
PKG_CONFIG ?= pkg-config

.PHONY: test test-config test-slirp test-hostfwd
test:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	  mkdir "$$work/generated"; touch "$$work/generated/autoconf.h"; \
	  $(CXX) $(NET_TEST_FLAGS) test_net.cc $(NET_DEVICE) -o "$$work/test_net"; \
	  unset NEMU_NET; "$$work/test_net" absent; \
	  NEMU_NET= "$$work/test_net" absent; \
	  NEMU_NET=off "$$work/test_net" absent; \
	  NEMU_NET=loopback "$$work/test_net" loopback; \
	  if NEMU_NET=loopbak "$$work/test_net" absent >"$$work/invalid.log" 2>&1; then \
	    echo "Unexpected success for invalid NEMU_NET" >&2; exit 1; \
	  fi; \
	  grep -q 'NEMU_NET.*loopbak.*off.*loopback.*slirp' "$$work/invalid.log" || { cat "$$work/invalid.log" >&2; exit 1; }; \
	  if NEMU_NET=slirp "$$work/test_net" absent >"$$work/missing.log" 2>&1; then \
	    echo "Unexpected success without libslirp" >&2; exit 1; \
	  fi; \
	  grep -q 'NEMU_NET=slirp.*libslirp' "$$work/missing.log" || { cat "$$work/missing.log" >&2; exit 1; }; \
	  if NEMU_NET=tap "$$work/test_net" absent >"$$work/missing.log" 2>&1; then \
	    echo "Unexpected success without TAP" >&2; exit 1; \
	  fi; \
	  grep -q 'NEMU_NET=tap.*Linux' "$$work/missing.log" || { cat "$$work/missing.log" >&2; exit 1; }; \
	  echo "NET DEVICE PASS"

test-config:
	@bash test_config.sh

# The test supplies the libslirp entry points and drives the real callbacks.
test-slirp:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	  mkdir "$$work/generated"; touch "$$work/generated/autoconf.h"; \
	  $(PKG_CONFIG) --print-errors --exists 'slirp >= 4.7'; \
	  $(CXX) $(NET_TEST_FLAGS) -DNEMU_HAS_SLIRP=1 $$($(PKG_CONFIG) --cflags slirp) \
	    test_slirp.cc $(NET_DEVICE) ../../src/device/net-slirp.cc -o "$$work/test_slirp"; \
	  export NEMU_NET=slirp; \
	  unset NEMU_NET_HOST_LOOPBACK NEMU_NET_HOSTFWD TEST_ALLOW_HOST TEST_FORWARD; \
	  timeout 5s "$$work/test_slirp"; \
	  TEST_FORWARD=1 NEMU_NET_HOSTFWD=tcp:8080:80,udp:5353:53 timeout 5s "$$work/test_slirp"; \
	  NEMU_NET_HOST_LOOPBACK=0 timeout 5s "$$work/test_slirp"; \
	  TEST_ALLOW_HOST=1 NEMU_NET_HOST_LOOPBACK=1 timeout 5s "$$work/test_slirp"; \
	  if NEMU_NET_HOST_LOOPBACK=yes "$$work/test_slirp" >"$$work/invalid.log" 2>&1; then \
	    echo "Unexpected success for invalid NEMU_NET_HOST_LOOPBACK" >&2; exit 1; \
	  fi; \
	  grep -q 'Invalid NEMU_NET_HOST_LOOPBACK' "$$work/invalid.log" || { cat "$$work/invalid.log" >&2; exit 1; }; \
	  if TEST_SLIRP_FAIL=1 "$$work/test_slirp" >"$$work/init.log" 2>&1; then \
	    echo "Unexpected success after slirp_new failed" >&2; exit 1; \
	  fi; \
	  grep -q 'NEMU_NET=slirp.*slirp_new' "$$work/init.log" || { cat "$$work/init.log" >&2; exit 1; }; \
	  echo "NET SLIRP CALLBACKS PASS"

test-hostfwd:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	  $(PKG_CONFIG) --print-errors --exists 'slirp >= 4.7'; \
	  $(CXX) $(NET_TEST_FLAGS) $$($(PKG_CONFIG) --cflags slirp) test_hostfwd.cc \
	    ../../src/device/net-slirp.cc $$($(PKG_CONFIG) --libs slirp) -o "$$work/test_hostfwd"; \
	  timeout 5s "$$work/test_hostfwd" 2>"$$work/log" || { cat "$$work/log" >&2; exit 1; }; \
	  echo "NET SLIRP HOSTFWD PASS"

# The transport test wraps the Linux system calls. The MMIO test supplies
# a back-pressured TAP peer. Neither test touches a host interface.
.PHONY: test-tap
test-tap:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	  mkdir "$$work/generated"; touch "$$work/generated/autoconf.h"; \
	  $(CXX) $(NET_TEST_FLAGS) -DNEMU_HAS_TAP=1 test_tap_device.cc $(NET_DEVICE) -o "$$work/device"; \
	  export NEMU_NET=tap NEMU_TAP=tap0; unset NEMU_NET_MAC; \
	  "$$work/device"; \
	  NEMU_NET_MAC=02:1a:2B:3c:4D:5e "$$work/device"; \
	  for mac in 00:00:00:00:00:00 01:00:00:00:00:01 ff:ff:ff:ff:ff:ff 02:aa:bb:cc:dd 02:aa:bb:cc:dd:efX 02:aa:bb:cc:dd:gg; do \
	    if NEMU_NET_MAC="$$mac" "$$work/device" 2>"$$work/invalid"; then echo "Accepted invalid MAC $$mac" >&2; exit 1; fi; \
	    grep -q 'NEMU_NET_MAC' "$$work/invalid" || { cat "$$work/invalid" >&2; exit 1; }; \
	  done; \
	  $(CXX) $(NET_TEST_FLAGS) test_tap.cc ../../src/device/net-tap.cc \
	    -Wl,--wrap=open,--wrap=ioctl,--wrap=socket,--wrap=close,--wrap=read,--wrap=write -o "$$work/tap"; \
	  "$$work/tap" 2>"$$work/tap.log" || { cat "$$work/tap.log" >&2; exit 1; }; \
	  echo 'NET TAP PASS'
