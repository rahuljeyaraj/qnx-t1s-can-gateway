/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Platform services shared by the QNX ports, the gateway process and the
 * test tool: a monotonic clock, the log, io-sock instance selection and
 * signal delivery through a pipe.
 *
 * QNX only.
 */

#ifndef GW_QNX_H
#define GW_QNX_H

#include <stdbool.h>
#include <stdint.h>

#include "conf.h"
#include "gw_frame.h"

/*
 * Called by a port for each frame it reads. from_self marks a frame the
 * gateway sent itself. f is valid only during the call.
 */
typedef void gw_rx_cb_t(void *arg, const struct gw_frame *f, bool from_self);

uint64_t gw_qnx_now_ms(void);

void gw_qnx_log_open(const char *name, bool use_slog2, bool verbose);
void gw_qnx_log_level(enum gw_log level);
void gw_qnx_log(void *arg, enum gw_log level, const char *msg);
void gw_qnx_logf(enum gw_log level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

int gw_qnx_sock_enter(const char *prefix);
void gw_qnx_sock_leave(void);
int gw_qnx_socket(const char *prefix, int domain, int type, int protocol);

int gw_qnx_signals_init(void);
int gw_qnx_signal_fd(void);
int gw_qnx_signal_next(void);

int gw_qnx_nonblock(int fd);

#endif /* GW_QNX_H */
