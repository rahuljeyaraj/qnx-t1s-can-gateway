# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Builds the gateway t1s-gateway and the test tools gw-inject and gw-app
# for QNX SDP 8.0 (aarch64le) with qcc, and runs the host unit tests. See
# docs/build.md.
#
#   make          build build/aarch64le/t1s-gateway, gw-inject and gw-app
#                 (needs the SDP environment, source
#                 <sdp>/qnxsdp-env.sh, and SOCKETCAN_INC)
#   make check    build and run the host tests (gcc, no SDP needed)
#   make clean    remove build/
#   make help     list the targets

OUT	= build/aarch64le
GATEWAY	= $(OUT)/t1s-gateway
INJECT	= $(OUT)/gw-inject
GWAPP	= $(OUT)/gw-app

# Directory holding hw/socketcan.h from QNX's SocketCAN project
# (<checkout>/lib/can/public). Required: the header is not in the SDP and
# not in this repository.
SOCKETCAN_INC ?=
SOCKETCAN_URL = https://github.com/qnx/socketcan
# The qnx/socketcan commit the gateway is built and tested with.
SOCKETCAN_COMMIT = 6e86ea4

QCC	= qcc -Vgcc_ntoaarch64le
# Attaches the use message (the __USAGE block of a source file) and the
# version to a program, for "use" and "use -i" on the target.
USEMSG	= usemsg

# The version, from the one place it is set.
VERSION	:= $(shell sed -n 's/^.*GW_VERSION "\(.*\)".*$$/\1/p' src/version.h)

# Each source file is built with one of two flag sets:
#   QNX   process, SocketCAN and BPF ports, app channel, tools; QNX OS
#         and network headers, C11
#   PORT  portable C99 (codec, configuration, routing, core, ring); only
#         standard C headers, also built by the host tests
QNX_SRCS = src/gw_main.c src/gw_app.c src/gw_can.c src/gw_chan.c \
	   src/gw_eth.c src/gw_qnx.c
PORT_SRCS = src/acf.c src/conf.c src/gw.c src/ring.c src/route.c

QNX_CFLAGS = -std=gnu11 -Wall -Wextra -Werror -I$(SOCKETCAN_INC)
PORT_CFLAGS = -std=c99 -Wall -Wextra -Werror

COMMON_CFLAGS = -O2 -g $(DEPFLAGS)
# Header dependencies. qcc ignores a bare -MMD, so pass it to the
# preprocessor directly, which also needs the object name (-MT).
DEPFLAGS = -Wp,-MMD,$(@:.o=.d),-MP,-MT,$@
# The BSD socket API is in libsocket on QNX, not in libc; the system log
# API in libslog2.
LDLIBS	= -lsocket -lslog2

QNX_OBJS = $(QNX_SRCS:src/%.c=$(OUT)/%.o)
PORT_OBJS = $(PORT_SRCS:src/%.c=$(OUT)/%.o)
GATEWAY_OBJS = $(QNX_OBJS) $(PORT_OBJS)
# The tool shares the portable code and the 10BASE-T1S port, but not the
# gateway's process code or the CAN port.
INJECT_OBJS = $(OUT)/gw-inject.o $(OUT)/gw_eth.o $(OUT)/gw_qnx.o \
	      $(PORT_OBJS)
OBJS	= $(GATEWAY_OBJS) $(OUT)/gw-inject.o $(OUT)/gw-app.o

.DEFAULT_GOAL = all
.PHONY: all check clean help
# qcc can leave a partial object behind when the compiler fails.
.DELETE_ON_ERROR:

# Goals that run qcc. check, clean and help work without the SDP.
QCC_GOALS = $(filter-out check clean help,$(or $(MAKECMDGOALS),all))

ifneq ($(QCC_GOALS),)
ifeq ($(QNX_TARGET),)
$(error QNX_TARGET is not set. Run "source <sdp>/qnxsdp-env.sh" first; see docs/build.md)
endif
ifeq ($(SOCKETCAN_INC),)
$(error SOCKETCAN_INC is not set. Clone $(SOCKETCAN_URL) (tested at commit $(SOCKETCAN_COMMIT)) and pass SOCKETCAN_INC=<checkout>/lib/can/public; see docs/build.md)
endif
ifeq ($(wildcard $(SOCKETCAN_INC)/hw/socketcan.h),)
$(error $(SOCKETCAN_INC)/hw/socketcan.h not found. SOCKETCAN_INC must name <checkout>/lib/can/public of $(SOCKETCAN_URL))
endif
ifeq ($(VERSION),)
$(error GW_VERSION not found in src/version.h)
endif
endif

all: $(GATEWAY) $(INJECT) $(GWAPP)

$(GATEWAY): $(GATEWAY_OBJS) src/version.h
	$(QCC) -o $@ $(GATEWAY_OBJS) $(LDLIBS)
	$(USEMSG) -i VERSION=$(VERSION) $@ src/gw_main.c

$(INJECT): $(INJECT_OBJS) src/version.h
	$(QCC) -o $@ $(INJECT_OBJS) $(LDLIBS)
	$(USEMSG) -i VERSION=$(VERSION) $@ tools/gw-inject.c

# The app channel's test client needs only the message header.
$(GWAPP): $(OUT)/gw-app.o src/version.h
	$(QCC) -o $@ $(OUT)/gw-app.o
	$(USEMSG) -i VERSION=$(VERSION) $@ tools/gw-app.c

$(QNX_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -c -o $@ $<

$(OUT)/gw-inject.o $(OUT)/gw-app.o: $(OUT)/%.o: tools/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -Isrc -c -o $@ $<

$(PORT_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(OUT):
	mkdir -p $@

check:
	$(MAKE) -C tests check

clean:
	rm -rf build

help:
	@echo "Targets:"
	@echo "  all    build $(GATEWAY), $(INJECT) and $(GWAPP)"
	@echo "         (default; needs the QNX SDP and SOCKETCAN_INC)"
	@echo "  check  build and run the host tests (needs gcc)"
	@echo "  clean  remove build/"

# Header dependencies from the last qcc build. Read only for qcc goals: on
# Windows they hold drive-letter paths that other hosts' make rejects.
ifneq ($(QCC_GOALS),)
-include $(OBJS:.o=.d)
endif
