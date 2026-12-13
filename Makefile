# rtprobe build
#
#   make                     host build (Linux/macOS) -> build/host/rtprobe
#   make qnx                 QNX aarch64 (Raspberry Pi 5, QEMU aarch64) -> build/qnx-aarch64le/rtprobe
#   make qnx QNX_ARCH=x86_64 QNX x86_64 (QEMU x86_64)               -> build/qnx-x86_64/rtprobe
#   make test                build + run host tests (C self-check and Python report tests)
#
# For QNX targets, source the SDP environment first:
#   source ~/qnx800/qnxsdp-env.sh

SRCS    := src/main.c src/rtp_platform.c src/rtp_hist.c src/rtp_tests.c
HDRS    := $(wildcard src/*.h)
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Werror=implicit-function-declaration
LDLIBS  ?= -lm

QNX_ARCH ?= aarch64le

# ---- host ---------------------------------------------------------------
HOST_LDLIBS := $(LDLIBS) $(if $(filter Linux,$(shell uname -s)),-lpthread,)

build/host/rtprobe: $(SRCS) $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(HOST_LDLIBS)

# ---- QNX (qcc driver from the SDP) -------------------------------------
QCC := qcc -Vgcc_nto$(QNX_ARCH)

.PHONY: qnx
qnx: build/qnx-$(QNX_ARCH)/rtprobe

build/qnx-$(QNX_ARCH)/rtprobe: $(SRCS) $(HDRS)
	@test -n "$$QNX_HOST" || { echo "QNX_HOST not set: source qnxsdp-env.sh first"; exit 1; }
	@mkdir -p $(dir $@)
	$(QCC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

# ---- tests --------------------------------------------------------------
.PHONY: test
test: build/host/rtprobe
	python3 -m unittest discover -s tests -v

.PHONY: clean
clean:
	rm -rf build

# ---- QNX code-path check without the SDP --------------------------------
# Syntax- and type-checks every __QNX__ branch against stub headers that
# mirror the SDP 8.0 prototypes. Not a substitute for `make qnx`.
.PHONY: qnx-check
qnx-check:
	@for f in $(SRCS); do \
	  $(CC) -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations -D__QNX__ -Itests/qnx_stub -fsyntax-only $$f || exit 1; \
	done; echo "qnx-check: QNX code paths compile against stub headers"
