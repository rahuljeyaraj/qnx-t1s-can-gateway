/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The configuration file parser.
 *
 * The file is line based: "key value" lines, "#" comments, and one
 * "route <name>" ... "end" block per route. docs/usage.md lists the keys.
 * The parser reports the first error as "file:line: message" and checks
 * the routes as a whole once the file is read, for example that no route
 * can send a frame back to the bus it came from.
 *
 * Portable C99: standard headers only.
 */

#ifndef CONF_H
#define CONF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gw_frame.h"
#include "route.h"

#define CONF_MAX_ROUTES 32
#define CONF_IFNAME_MAX 16    /* bytes with the NUL, as IFNAMSIZ */
#define CONF_PATH_MAX	64    /* bytes with the NUL */
#define CONF_NAME_MAX	48    /* app channel name, bytes with the NUL */
#define CONF_LINE_MAX	256   /* bytes with the NUL */
#define CONF_FILE_MAX	65536 /* bytes */
#define CONF_MAC_LEN	6

/* Log levels, most severe first. */
enum gw_log { GW_LOG_ERROR, GW_LOG_WARN, GW_LOG_INFO, GW_LOG_DEBUG };

/* How frames travel on 10BASE-T1S. */
enum conf_t1s_mode {
	CONF_T1S_L2, /* raw Ethernet through a BPF device */
	CONF_T1S_UDP /* UDP datagrams */
};

struct gw_conf {
	char can_if[CONF_IFNAME_MAX];
	char can_sock[CONF_PATH_MAX]; /* io-sock prefix; "" = default */
	char t1s_if[CONF_IFNAME_MAX];
	enum conf_t1s_mode t1s_mode;
	char t1s_bpf[CONF_PATH_MAX];   /* L2: the BPF device */
	uint8_t t1s_dst[CONF_MAC_LEN]; /* L2: destination MAC address */
	bool has_t1s_peer;
	uint8_t t1s_peer[4];	      /* UDP: IPv4 address, network order */
	char t1s_sock[CONF_PATH_MAX]; /* UDP: io-sock prefix; "" = default */
	uint8_t bus_id;		      /* ACF can_bus_id */
	uint16_t stream_index;	      /* low 16 bits of the stream_id */
	uint16_t local_port;	      /* local feed UDP port; 0 = none */
	uint32_t status_interval_ms;  /* GW_STATUS period; 0 = none */
	uint32_t reopen_ms;	      /* between tries to reopen a port */
	enum gw_log log_level;

	/* The name_attach() name of the app channel; "" = none. */
	char app_channel[CONF_NAME_MAX];

	unsigned nroutes;
	struct gw_route routes[CONF_MAX_ROUTES];
};

/*
 * Receives each error and warning, as "file:line: message". msg is valid
 * only during the call.
 */
typedef void conf_msg_cb_t(void *arg, enum gw_log level, const char *msg);

void conf_defaults(struct gw_conf *conf);
int conf_parse(struct gw_conf *conf, const char *text, size_t len,
    const char *name, conf_msg_cb_t *cb, void *arg);
int conf_load(struct gw_conf *conf, const char *path, conf_msg_cb_t *cb,
    void *arg);
const char *conf_bus_name(enum gw_bus bus);

#endif /* CONF_H */
