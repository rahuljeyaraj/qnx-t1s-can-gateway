/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The 10BASE-T1S port and the local feed. See gw_eth.h.
 *
 * Raw Ethernet goes through BPF, as io-sock has no packet sockets. Each
 * io-sock instance has its own BPF device (<prefix>/dev/bpf), so the port
 * opens the device of the instance that runs the 10BASE-T1S driver by
 * path. The ioctls are those of FreeBSD bpf(4), which io-sock's BPF
 * follows.
 *
 * QNX only.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <net/bpf.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <netinet/in.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "acf.h"
#include "conf.h"
#include "gw_eth.h"
#include "gw_frame.h"
#include "gw_qnx.h"

/* Ethernet II header: destination, source, EtherType. */
#define ETH_ADDR_LEN 6
#define ETH_DST_OFF  0
#define ETH_SRC_OFF  6
#define ETH_TYPE_OFF 12
#define ETH_HDR_LEN  14
/* The shortest frame, without the FCS the MAC adds. */
#define ETH_MIN_LEN 60

/* The longest datagram read; longer ones are cut and fail to decode. */
#define UDP_BUF_LEN 2048

/* IEEE 1722-2016 NTSCF header: where stream_id starts. */
#define NTSCF_STREAM_ID_OFF 4

/*
 * Packets read per gw_eth_read() call, so that a busy bus cannot keep the
 * event loop from the other descriptors. A BPF read returns a whole
 * buffer of packets at once and counts as one.
 */
#define READ_MAX 32

/*
 * bpf(4) filter: accept frames whose EtherType is 0x22F0 (IEEE 1722),
 * whole, and nothing else. Frames with a VLAN tag would have their
 * EtherType 4 bytes later; the gateway sends and expects untagged frames.
 */
static struct bpf_insn eth_filter[] = {
	BPF_STMT(BPF_LD + BPF_H + BPF_ABS, ETH_TYPE_OFF),
	BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, ACF_ETHERTYPE, 0, 1),
	BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
	BPF_STMT(BPF_RET + BPF_K, 0),
};

static void
put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static uint16_t
get_be16(const uint8_t *p)
{
	return ((uint16_t)(p[0] << 8 | p[1]));
}

static uint64_t
get_be64(const uint8_t *p)
{
	uint64_t v = 0;
	int i;

	for (i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return (v);
}

/* Errors that mean the descriptor or the interface is gone. */
static bool
fatal_error(int error)
{
	return (error == ENETDOWN || error == EBADF || error == ENXIO ||
	    error == ENODEV);
}

/* The NTSCF stream_id: the EUI-48 of the interface, then the index. */
static uint64_t
stream_id(const uint8_t *mac, uint16_t index)
{
	uint64_t id = 0;
	int i;

	for (i = 0; i < ETH_ADDR_LEN; i++)
		id = id << 8 | mac[i];
	return (id << 16 | index);
}

/* Sets up a closed port. Called once, before the first gw_eth_open(). */
void
gw_eth_init(struct gw_eth *e)
{
	memset(e, 0, sizeof(*e));
	e->fd = -1;
	e->ctl = -1;
}

/*
 * Finds the MAC address of interface ifname in the io-sock instance at
 * sock, from its link-level address. Returns 0 or an errno value.
 */
static int
mac_by_name(const char *ifname, const char *sock, uint8_t *mac)
{
	struct ifaddrs *ifa, *p;
	struct sockaddr_dl *sdl;
	int error;

	if ((error = gw_qnx_sock_enter(sock)) != 0)
		return (error);
	if (getifaddrs(&ifa) != 0) {
		error = errno;
		gw_qnx_sock_leave();
		return (error);
	}
	gw_qnx_sock_leave();
	error = ENXIO;
	for (p = ifa; p != NULL; p = p->ifa_next) {
		if (p->ifa_addr == NULL || p->ifa_addr->sa_family != AF_LINK ||
		    strcmp(p->ifa_name, ifname) != 0)
			continue;
		sdl = (struct sockaddr_dl *)(void *)p->ifa_addr;
		if (sdl->sdl_alen != ETH_ADDR_LEN)
			continue;
		memcpy(mac, LLADDR(sdl), ETH_ADDR_LEN);
		error = 0;
		break;
	}
	freeifaddrs(ifa);
	return (error);
}

/*
 * Writes the io-sock prefix of the instance that owns BPF device path:
 * each instance creates its device as <prefix>/dev/bpf, so "/t1s/dev/bpf"
 * gives "/t1s", and "/dev/bpf" gives "" (the default instance).
 */
static void
bpf_prefix(const char *path, char *prefix, size_t size)
{
	const char *p, *last = NULL;
	size_t n;

	for (p = strstr(path, "/dev/bpf"); p != NULL;
	     p = strstr(p + 1, "/dev/bpf"))
		last = p;
	n = last != NULL ? (size_t)(last - path) : 0;
	if (n >= size)
		n = size - 1;
	memcpy(prefix, path, n);
	prefix[n] = '\0';
}

/*
 * Opens the BPF device and attaches it to the interface. The order is
 * that of bpf(4): the interface first, then the modes, then the filter.
 */
static int
open_l2(struct gw_eth *e)
{
	const struct gw_eth_conf *c = &e->conf;
	struct bpf_program prog;
	struct ifreq ifr;
	char prefix[CONF_PATH_MAX];
	u_int on = 1, blen, dir;
	int error, fd;

	fd = open(c->bpf, O_RDWR);
	if (fd == -1)
		return (errno);

	memset(&ifr, 0, sizeof(ifr));
	strlcpy(ifr.ifr_name, c->ifname, sizeof(ifr.ifr_name));
	if (ioctl(fd, BIOCSETIF, &ifr) == -1)
		goto out_errno;
	/* Hand each packet over as soon as it arrives, not when full. */
	if (ioctl(fd, BIOCIMMEDIATE, &on) == -1)
		goto out_errno;
	/* Our source address goes out as written, not replaced. */
	if (ioctl(fd, BIOCSHDRCMPLT, &on) == -1)
		goto out_errno;
	/*
	 * Only packets from other nodes, so that our own sends do not come
	 * back. If the device refuses, our own packets are recognised by
	 * their source address on receive instead.
	 */
	dir = c->see_sent ? BPF_D_INOUT : BPF_D_IN;
	e->dir_in = ioctl(fd, BIOCSDIRECTION, &dir) == 0 && dir == BPF_D_IN;
	prog.bf_len = sizeof(eth_filter) / sizeof(eth_filter[0]);
	prog.bf_insns = eth_filter;
	if (ioctl(fd, BIOCSETF, &prog) == -1)
		goto out_errno;
	/* A read must ask for exactly the buffer size (bpf(4), read). */
	if (ioctl(fd, BIOCGBLEN, &blen) == -1)
		goto out_errno;
	e->buf = malloc(blen);
	if (e->buf == NULL) {
		error = ENOMEM;
		goto out_close;
	}
	e->buflen = blen;

	/*
	 * io-sock's BPF does not pass SIOCGIFADDR on to the interface, as
	 * FreeBSD's does, so ask the instance that owns the device.
	 */
	bpf_prefix(c->bpf, prefix, sizeof(prefix));
	if ((error = mac_by_name(c->ifname, prefix, e->mac)) != 0)
		goto out_close;

	if ((error = gw_qnx_nonblock(fd)) != 0)
		goto out_close;
	e->fd = fd;
	return (0);

out_errno:
	error = errno;
out_close:
	free(e->buf);
	e->buf = NULL;
	close(fd);
	return (error);
}

/* Opens the UDP socket in the 10BASE-T1S instance. */
static int
open_udp(struct gw_eth *e)
{
	const struct gw_eth_conf *c = &e->conf;
	struct sockaddr_in sin;
	int on = 1;
	int error, s;

	if (c->ifname[0] != '\0' &&
	    (error = mac_by_name(c->ifname, c->sock, e->mac)) != 0)
		return (error);

	s = gw_qnx_socket(c->sock, AF_INET, SOCK_DGRAM, 0);
	if (s == -1)
		return (errno);
	/*
	 * The peer may be the broadcast address of the subnet. Another
	 * program on this machine (a test tool, say) may receive on the
	 * same port.
	 */
	if (setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) == -1 ||
	    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == -1 ||
	    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on)) == -1)
		goto out_errno;
	if (c->port != 0) {
		memset(&sin, 0, sizeof(sin));
		sin.sin_len = sizeof(sin);
		sin.sin_family = AF_INET;
		sin.sin_port = htons(c->port);
		sin.sin_addr = c->bind;
		if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) == -1)
			goto out_errno;
	}
	e->buf = malloc(UDP_BUF_LEN);
	if (e->buf == NULL) {
		error = ENOMEM;
		goto out_close;
	}
	e->buflen = UDP_BUF_LEN;
	if ((error = gw_qnx_nonblock(s)) != 0)
		goto out_close;

	memset(&e->to, 0, sizeof(e->to));
	e->to.sin_len = sizeof(e->to);
	e->to.sin_family = AF_INET;
	e->to.sin_port = htons(c->peer_port);
	e->to.sin_addr = c->peer;
	e->fd = s;
	return (0);

out_errno:
	error = errno;
out_close:
	free(e->buf);
	e->buf = NULL;
	close(s);
	return (error);
}

/*
 * Opens the port with the settings in conf, which are copied. Returns 0,
 * with the port open, or an errno value, with it still closed. Called by
 * the event loop at start-up and to reopen the port, and by the test
 * tool.
 */
int
gw_eth_open(struct gw_eth *e, const struct gw_eth_conf *conf)
{
	char prefix[CONF_PATH_MAX];
	int error;

	e->conf = *conf;
	strlcpy(e->ifname, conf->ifname, sizeof(e->ifname));
	e->conf.ifname = e->ifname;
	memset(e->mac, 0, sizeof(e->mac));
	e->dir_in = false;
	e->err = 0;
	error = conf->l2 ? open_l2(e) : open_udp(e);
	if (error != 0)
		return (error);
	e->tx.stream_id = stream_id(e->mac, conf->stream_index);
	e->tx.can_bus_id = conf->bus_id;

	/*
	 * The interface's flags and media status come from the instance
	 * that has the interface, through a socket of its own.
	 */
	if (e->ifname[0] != '\0') {
		if (conf->l2)
			bpf_prefix(conf->bpf, prefix, sizeof(prefix));
		else
			strlcpy(prefix, conf->sock, sizeof(prefix));
		e->ctl = gw_qnx_socket(prefix, AF_INET, SOCK_DGRAM, 0);
		if (e->ctl == -1) {
			error = errno;
			gw_eth_close(e);
			return (error);
		}
	}
	/* Open only on an interface that can carry frames now. */
	if ((error = gw_eth_check(e)) != 0) {
		gw_eth_close(e);
		return (error);
	}
	return (0);
}

/*
 * Checks that the port and its interface still work: a quiet bus gives no
 * read or write that would fail. The descriptor must answer an ioctl
 * (bpf(4) BIOCGBLEN, or getsockname() for UDP), which fails once its
 * io-sock instance has gone. The interface must be up (SIOCGIFFLAGS,
 * IFF_UP) and, if its driver reports a media status, have carrier
 * (SIOCGIFMEDIA, IFM_ACTIVE). Called from gw_eth_open(), and from the
 * event loop every "reopen" milliseconds and when select() reports a bad
 * descriptor. Returns 0, or the error (ENETDOWN for an interface that is
 * down, ENOLINK for one without carrier), which is also left in e->err.
 */
int
gw_eth_check(struct gw_eth *e)
{
	struct ifmediareq ifm;
	struct sockaddr_in sin;
	struct ifreq ifr;
	socklen_t len;
	u_int blen;
	int r;

	if (e->fd == -1 || e->err != 0)
		return (e->err);
	if (e->conf.l2)
		r = ioctl(e->fd, BIOCGBLEN, &blen);
	else {
		len = sizeof(sin);
		r = getsockname(e->fd, (struct sockaddr *)&sin, &len);
	}
	if (r == -1)
		goto out_errno;
	if (e->ctl == -1)
		return (0);

	memset(&ifr, 0, sizeof(ifr));
	strlcpy(ifr.ifr_name, e->ifname, sizeof(ifr.ifr_name));
	if (ioctl(e->ctl, SIOCGIFFLAGS, &ifr) == -1)
		goto out_errno;
	if ((ifr.ifr_flags & IFF_UP) == 0) {
		e->err = ENETDOWN;
		return (e->err);
	}
	/* A driver without media support fails the call: no carrier test. */
	memset(&ifm, 0, sizeof(ifm));
	strlcpy(ifm.ifm_name, e->ifname, sizeof(ifm.ifm_name));
	if (ioctl(e->ctl, SIOCGIFMEDIA, &ifm) == 0 &&
	    (ifm.ifm_status & IFM_AVALID) != 0 &&
	    (ifm.ifm_status & IFM_ACTIVE) == 0)
		e->err = ENOLINK;
	return (e->err);

out_errno:
	e->err = errno != 0 ? errno : EIO;
	return (e->err);
}

/* Closes the port. Safe on a closed port. */
void
gw_eth_close(struct gw_eth *e)
{
	if (e->fd != -1)
		close(e->fd);
	e->fd = -1;
	if (e->ctl != -1)
		close(e->ctl);
	e->ctl = -1;
	free(e->buf);
	e->buf = NULL;
	e->buflen = 0;
	e->err = 0;
}

/* acf_decode() callback: one CAN frame from the packet being read. */
static void
rx_msg(void *arg, uint8_t can_bus_id, const struct gw_frame *f)
{
	struct gw_eth *e = arg;

	if (!e->conf.any_bus && can_bus_id != e->conf.bus_id) {
		e->st.rx_other++;
		return;
	}
	e->st.rx++;
	e->cb(e->cb_arg, f, e->rx_self);
}

/*
 * Decodes one NTSCF packet of len bytes. from_mac says the packet came
 * from our own address; a packet with our stream_id is ours too, which
 * catches our own UDP datagrams coming back.
 */
static void
rx_pdu(struct gw_eth *e, const uint8_t *p, size_t len, bool from_mac)
{
	struct acf_rx_info info;
	enum acf_err r;
	uint32_t unknown = 0;

	/*
	 * The callback cannot see info, so look at the stream_id here
	 * (IEEE 1722-2016 NTSCF, sv and stream_id).
	 */
	e->rx_self = from_mac;
	if (len >= ACF_NTSCF_HDR_LEN && (p[1] & ACF_NTSCF_SV) != 0 &&
	    get_be64(p + NTSCF_STREAM_ID_OFF) == e->tx.stream_id)
		e->rx_self = true;
	r = acf_decode(p, len, &info, rx_msg, e, &unknown);
	e->st.rx_unknown += unknown;
	if (r != ACF_OK) {
		e->st.rx_bad++;
		gw_qnx_logf(GW_LOG_DEBUG, "t1s: %s: bad packet (%d)", e->ifname,
		    (int)r);
	}
}

/* Handles one Ethernet frame from a BPF record. */
static void
rx_frame(struct gw_eth *e, const uint8_t *p, size_t len)
{
	e->st.rx_pkts++;
	if (len < ETH_HDR_LEN || get_be16(p + ETH_TYPE_OFF) != ACF_ETHERTYPE) {
		e->st.rx_bad++;
		return;
	}
	rx_pdu(e, p + ETH_HDR_LEN, len - ETH_HDR_LEN,
	    memcmp(p + ETH_SRC_OFF, e->mac, ETH_ADDR_LEN) == 0);
}

/*
 * Walks one BPF read: a run of records, each a struct bpf_hdr, the
 * captured bytes, and padding to BPF_WORDALIGN (bpf(4), "BPF HEADER").
 */
static void
rx_bpf(struct gw_eth *e, size_t n)
{
	const uint8_t *p = e->buf, *end = e->buf + n;
	const struct bpf_hdr *bh;

	while ((size_t)(end - p) >= sizeof(*bh)) {
		bh = (const struct bpf_hdr *)(const void *)p;
		if (bh->bh_hdrlen > (size_t)(end - p) ||
		    bh->bh_caplen > (size_t)(end - p) - bh->bh_hdrlen)
			break;
		rx_frame(e, p + bh->bh_hdrlen, bh->bh_caplen);
		if (BPF_WORDALIGN(bh->bh_hdrlen + bh->bh_caplen) >
		    (size_t)(end - p))
			break;
		p += BPF_WORDALIGN(bh->bh_hdrlen + bh->bh_caplen);
	}
}

/* Handles one UDP datagram: the 1722 over UDP prefix, then the packet. */
static void
rx_datagram(struct gw_eth *e, size_t n)
{
	size_t off;

	e->st.rx_pkts++;
	off = acf_udp_unwrap(e->buf, n, NULL);
	if (off == 0) {
		e->st.rx_bad++;
		return;
	}
	rx_pdu(e, e->buf + off, n - off, false);
}

/*
 * Reads what is waiting on the descriptor and passes each CAN frame to
 * cb. Called from the event loop when the descriptor is readable.
 * Returns 0, or the errno value of a fatal error, also left in e->err.
 */
int
gw_eth_read(struct gw_eth *e, gw_rx_cb_t *cb, void *arg)
{
	ssize_t n;
	int i;

	e->cb = cb;
	e->cb_arg = arg;
	for (i = 0; i < READ_MAX && e->fd != -1 && e->err == 0; i++) {
		n = read(e->fd, e->buf, e->buflen);
		if (n == -1) {
			if (errno == EWOULDBLOCK || errno == EAGAIN ||
			    errno == EINTR)
				break;
			if (fatal_error(errno))
				e->err = errno;
			else
				gw_qnx_logf(GW_LOG_WARN, "t1s: %s: read: %s",
				    e->ifname, strerror(errno));
			break;
		}
		if (e->conf.l2)
			rx_bpf(e, (size_t)n);
		else
			rx_datagram(e, (size_t)n);
	}
	return (e->err);
}

/*
 * Sends one frame as one packet: a whole Ethernet frame written to the
 * BPF device (bpf(4), write), or one datagram. This is the 10BASE-T1S
 * part of the core's struct gw_env send function, so it must not call
 * back into the core. Returns 0 or an errno value; a fatal one is also
 * left in e->err for the event loop.
 */
int
gw_eth_send(struct gw_eth *e, const struct gw_frame *f)
{
	uint8_t pkt[ETH_HDR_LEN + ACF_PDU_MAX];
	size_t n, len;
	ssize_t w;
	int error;

	if (e->fd == -1)
		return (ENETDOWN);
	if (e->conf.l2) {
		memcpy(pkt + ETH_DST_OFF, e->conf.dst, ETH_ADDR_LEN);
		memcpy(pkt + ETH_SRC_OFF, e->mac, ETH_ADDR_LEN);
		put_be16(pkt + ETH_TYPE_OFF, ACF_ETHERTYPE);
		n = acf_encode(&e->tx, f, pkt + ETH_HDR_LEN,
		    sizeof(pkt) - ETH_HDR_LEN);
		if (n == 0)
			return (EINVAL);
		len = ETH_HDR_LEN + n;
		if (len < ETH_MIN_LEN) {
			memset(pkt + len, 0, ETH_MIN_LEN - len);
			len = ETH_MIN_LEN;
		}
		w = write(e->fd, pkt, len);
	} else {
		acf_udp_wrap(e->udp_seq, pkt);
		n = acf_encode(&e->tx, f, pkt + ACF_UDP_PREFIX_LEN,
		    sizeof(pkt) - ACF_UDP_PREFIX_LEN);
		if (n == 0)
			return (EINVAL);
		e->udp_seq++;
		len = ACF_UDP_PREFIX_LEN + n;
		w = sendto(e->fd, pkt, len, 0, (struct sockaddr *)&e->to,
		    sizeof(e->to));
	}
	if (w == (ssize_t)len) {
		e->st.tx++;
		return (0);
	}
	error = w == -1 ? errno : EIO;
	e->st.tx_err++;
	if (fatal_error(error))
		e->err = error;
	return (error);
}

/* Logs the port's counters at the info level. */
void
gw_eth_dump(const struct gw_eth *e)
{
	gw_qnx_logf(GW_LOG_INFO,
	    "t1s port %s: rx_pkts %lu, rx_bad %lu, rx_unknown %lu, "
	    "rx_other %lu, rx %lu, tx %lu, tx_err %lu",
	    e->ifname, (unsigned long)e->st.rx_pkts,
	    (unsigned long)e->st.rx_bad, (unsigned long)e->st.rx_unknown,
	    (unsigned long)e->st.rx_other, (unsigned long)e->st.rx,
	    (unsigned long)e->st.tx, (unsigned long)e->st.tx_err);
}

/* Sets up a closed local feed. Called once, before gw_local_open(). */
void
gw_local_init(struct gw_local *l)
{
	memset(l, 0, sizeof(*l));
	l->fd = -1;
}

/*
 * Opens the local feed to the loopback address, port port, in the
 * io-sock instance the process was started with. Returns 0 or an errno
 * value.
 */
int
gw_local_open(struct gw_local *l, uint16_t port, uint8_t bus_id)
{
	int error, s;

	s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s == -1)
		return (errno);
	if ((error = gw_qnx_nonblock(s)) != 0) {
		close(s);
		return (error);
	}
	memset(&l->to, 0, sizeof(l->to));
	l->to.sin_len = sizeof(l->to);
	l->to.sin_family = AF_INET;
	l->to.sin_port = htons(port);
	l->to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	l->tx.can_bus_id = bus_id;
	l->port = port;
	l->fd = s;
	return (0);
}

/* Closes the local feed. Safe when closed. */
void
gw_local_close(struct gw_local *l)
{
	if (l->fd != -1)
		close(l->fd);
	l->fd = -1;
}

/*
 * Sends one frame to the local feed, in the 10BASE-T1S port's UDP format
 * with the given stream_id. Part of the core's send function. Nothing
 * listening is not an error. Returns 0 or an errno value.
 */
int
gw_local_send(struct gw_local *l, const struct gw_frame *f, uint64_t stream_id)
{
	uint8_t pkt[ACF_UDP_PREFIX_LEN + ACF_PDU_MAX];
	size_t n;
	ssize_t w;

	if (l->fd == -1)
		return (ENETDOWN);
	l->tx.stream_id = stream_id;
	acf_udp_wrap(l->udp_seq, pkt);
	n = acf_encode(&l->tx, f, pkt + ACF_UDP_PREFIX_LEN,
	    sizeof(pkt) - ACF_UDP_PREFIX_LEN);
	if (n == 0)
		return (EINVAL);
	l->udp_seq++;
	w = sendto(l->fd, pkt, ACF_UDP_PREFIX_LEN + n, 0,
	    (struct sockaddr *)&l->to, sizeof(l->to));
	if (w == (ssize_t)(ACF_UDP_PREFIX_LEN + n)) {
		l->tx_pkts++;
		return (0);
	}
	/* An earlier datagram found no listener. */
	if (w == -1 && errno == ECONNREFUSED)
		return (0);
	l->tx_err++;
	return (w == -1 ? errno : EIO);
}

/* Logs the local feed's counters at the info level. */
void
gw_local_dump(const struct gw_local *l)
{
	gw_qnx_logf(GW_LOG_INFO, "local feed port %u: tx %lu, tx_err %lu",
	    (unsigned)l->port, (unsigned long)l->tx_pkts,
	    (unsigned long)l->tx_err);
}
