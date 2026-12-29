# lwIP is a source-only dependency of NANOS_NET=1. Leave existing checkouts
# untouched, and reject a moved tag or locally modified stack explicitly.
LWIP_TAG := STABLE-2_2_1_RELEASE
LWIP_COMMIT := 77dcd25a72509eb83f72b033d219b1d40cd8eb95

.PHONY: prepare
prepare:
	@if [ ! -e lwip ]; then \
	    git clone --depth 1 --single-branch --branch $(LWIP_TAG) https://github.com/lwip-tcpip/lwip.git lwip; \
	fi
	@test -e lwip/.git && test "$$(git -C lwip rev-parse HEAD)" = "$(LWIP_COMMIT)" && \
	    git -C lwip diff --quiet HEAD -- src || { \
	    echo 'Expected unchanged lwIP $(LWIP_TAG) ($(LWIP_COMMIT)) in nanos-lite/vendor/lwip' >&2; exit 1; }
