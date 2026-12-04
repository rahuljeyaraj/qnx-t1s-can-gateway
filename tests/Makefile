# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Host unit tests for the portable gateway code and the portable logic of
# the node firmware in nodes/. Needs a C99 compiler and GNU make, no QNX
# SDP, no Arduino core and no ESP-IDF.
#
#   make check
#   make check CC=gcc CFLAGS="-Wall -Wextra -Werror -g \
#       -fsanitize=address,undefined -fno-sanitize-recover=all"
#   make pcap     write the golden IEEE 1722 frames to
#                 build/host/acf-golden.pcap, for Wireshark

CC	?= cc
CFLAGS	?= -Wall -Wextra -Werror -g
# Kept out of CFLAGS so a CFLAGS given on the command line cannot drop it.
STD	= -std=c99 -pedantic
# The app channel code is C11 and includes QNX's <sys/iomsg.h>, for which
# qnx/ holds a stand-in.
STD_test_app = -std=c11 -pedantic -Iqnx
CHASSIS	= ../nodes/chassis/src
BODY	= ../nodes/body/src
CPPFLAGS += -I../src -I$(CHASSIS) -I$(BODY)

BUILD	= ../build/host
# Files the tests read or write; relative to tests/, where make runs them.
CPPFLAGS += -DDEMO_CONF=\"../config/demo.conf.example\" \
	    -DLAYERS_CONF=\"../config/layers.conf.example\" \
	    -DT_BUILD_DIR=\"$(BUILD)\"
TESTS	= test_frame test_acf test_route test_ring test_app test_conf \
	  test_gw test_bench test_layers test_chassis \
	  test_body
BINS	= $(TESTS:%=$(BUILD)/%)

# Sources each test program links besides its own file and the harness.
SRCS_test_frame =
SRCS_test_acf = ../src/acf.c acf_vectors.c
SRCS_test_route = ../src/route.c
SRCS_test_ring = ../src/ring.c
SRCS_test_app = ../src/gw_app.c ../src/ring.c ../src/acf.c
SRCS_test_conf = ../src/conf.c ../src/route.c ../src/acf.c
SRCS_test_gw = ../src/gw.c ../src/conf.c ../src/route.c ../src/acf.c
SRCS_test_bench = bench.c ../src/gw.c ../src/conf.c ../src/route.c \
		  ../src/acf.c
SRCS_test_layers = $(SRCS_test_bench)
SRCS_test_chassis = $(CHASSIS)/chassis.c
SRCS_test_body = $(BODY)/body.c $(BODY)/body_out.c $(BODY)/body_eth.c \
		 ../src/acf.c

HARNESS	= t.c t.h
HDRS	= $(wildcard ../src/*.h) $(CHASSIS)/chassis.h \
	  $(wildcard $(BODY)/body*.h) acf_vectors.h bench.h qnx/sys/iomsg.h

.PHONY: all check clean pcap FORCE
.DELETE_ON_ERROR:

all: $(BINS)

check: $(BINS)
	@fail=0; \
	for t in $(BINS); do \
		echo "# $${t##*/}"; \
		$$t || fail=1; \
	done; \
	exit $$fail

# Rebuild everything when the compiler or the flags change, so a run with
# sanitizers never reuses binaries built without them.
$(BUILD)/flags: FORCE | $(BUILD)
	@echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' | \
	    cmp -s - $@ || \
	    echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' > $@

.SECONDEXPANSION:
$(BINS): $(BUILD)/%: %.c $$(SRCS_$$*) $(HARNESS) $(HDRS) $(BUILD)/flags \
    | $(BUILD)
	$(CC) $(or $(STD_$*),$(STD)) $(CPPFLAGS) $(CFLAGS) -o $@ $< t.c \
	    $(SRCS_$*) $(LDFLAGS)

PCAP	= $(BUILD)/acf-golden.pcap

pcap: $(PCAP)

$(PCAP): $(BUILD)/acf_pcap
	$(BUILD)/acf_pcap $@

$(BUILD)/acf_pcap: acf_pcap.c acf_vectors.c $(HDRS) $(BUILD)/flags | $(BUILD)
	$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) -o $@ acf_pcap.c acf_vectors.c 	    $(LDFLAGS)

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)
