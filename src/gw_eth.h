/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The 10BASE-T1S port and the local feed.
 *
 * The 10BASE-T1S port carries each frame as one IEEE 1722 NTSCF packet
 * with one ACF CAN Brief message (acf.h), either as raw Ethernet with
 * EtherType 0x22F0 through the BPF device of the io-sock instance that
 * runs the 10BASE-T1S driver, or in a UDP datagram to port 17220.
 *
 * The local feed sends the same UDP datagrams to a port on the loopback
 * address, for a program on the same machine. It never receives.
 *
 * Like the CAN port, neither closes its descriptor on its own: a fatal
 * error is stored in err, and the event loop closes and reopens. The
 * 10BASE-T1S port also has gw_eth_check(), which the event loop calls now
 * and then to find an interface without carrier or an io-sock instance
 * that went away while the bus was quiet.
 *
 * QNX only.
 */

#ifndef GW_ETH_H
#define GW_ETH_H

#include <netinet/in.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acf.h"
#include "conf.h"
#include "gw_frame.h"
#include "gw_qnx.h"

/* What gw_eth_open() needs, taken from struct gw_conf by the caller. */
struct gw_eth_conf {
	bool l2;		   /* raw Ethernet through BPF, else UDP */
	const char *ifname;	   /* the 10BASE-T1S interface; "" = none */
	const char *bpf;	   /* L2: the BPF device */
	const char *sock;	   /* UDP: io-sock prefix; "" = default */
	uint8_t dst[CONF_MAC_LEN]; /* L2: destination address */
	struct in_addr peer;	   /* UDP: destination; INADDR_ANY = none */
	uint16_t peer_port;	   /* UDP: destination port */
	struct in_addr bind;	   /* UDP: address to receive on; INADDR_ANY */
	uint16_t port;		   /* UDP: port to receive on; 0 = none */
	uint16_t stream_index;	   /* low 16 bits of the stream_id */
	uint8_t bus_id;		   /* can_bus_id sent, and accepted */
	bool any_bus;		   /* accept every can_bus_id */
	bool see_sent;		   /* L2: also read frames sent from here */
};

struct gw_eth_stats {
	uint32_t rx_pkts;    /* Ethernet frames or datagrams read */
	uint32_t rx_bad;     /* of those, not a valid NTSCF packet */
	uint32_t rx_unknown; /* ACF messages of other types, skipped */
	uint32_t rx_other;   /* ACF CAN messages for another can_bus_id */
	uint32_t rx;	     /* CAN frames passed on */
	uint32_t tx;	     /* packets sent */
	uint32_t tx_err;     /* packets not sent: an error */
};

struct gw_eth {
	int fd;	 /* -1 when closed */
	int ctl; /* for interface ioctls; -1 when closed or no ifname */
	struct gw_eth_conf conf;
	char ifname[CONF_IFNAME_MAX];
	uint8_t mac[CONF_MAC_LEN]; /* ours, on ifname */
	bool dir_in;		   /* L2: BIOCSDIRECTION BPF_D_IN took */
	struct sockaddr_in to;	   /* UDP */
	struct acf_tx tx;
	uint32_t udp_seq;
	uint8_t *buf; /* read buffer */
	size_t buflen;
	int err; /* a fatal read or write error, or 0 */
	struct gw_eth_stats st;
	/* The packet being decoded. */
	gw_rx_cb_t *cb;
	void *cb_arg;
	bool rx_self;
};

struct gw_local {
	int fd; /* -1 when closed */
	uint16_t port;
	struct sockaddr_in to;
	struct acf_tx tx;
	uint32_t udp_seq;
	uint32_t tx_pkts, tx_err;
};

void gw_eth_init(struct gw_eth *e);
int gw_eth_open(struct gw_eth *e, const struct gw_eth_conf *conf);
void gw_eth_close(struct gw_eth *e);
int gw_eth_check(struct gw_eth *e);
int gw_eth_read(struct gw_eth *e, gw_rx_cb_t *cb, void *arg);
int gw_eth_send(struct gw_eth *e, const struct gw_frame *f);
void gw_eth_dump(const struct gw_eth *e);

void gw_local_init(struct gw_local *l);
int gw_local_open(struct gw_local *l, uint16_t port, uint8_t bus_id);
void gw_local_close(struct gw_local *l);
int gw_local_send(struct gw_local *l, const struct gw_frame *f,
    uint64_t stream_id);
void gw_local_dump(const struct gw_local *l);

#endif /* GW_ETH_H */
