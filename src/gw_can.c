/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The CAN port. See gw_can.h.
 *
 * The socket is a SocketCAN raw socket (hw/socketcan.h, PF_CAN, SOCK_RAW,
 * CAN_RAW) bound to one interface. It takes CAN FD frames as well as
 * classic ones, and the error frames that change the bus state.
 *
 * QNX only: the one file that includes hw/socketcan.h.
 */

#include <sys/ioctl.h>
#include <sys/socket.h>

#include <net/if.h>

#include <errno.h>
#include <hw/socketcan.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "acf.h"
#include "conf.h"
#include "gw.h"
#include "gw_can.h"
#include "gw_frame.h"
#include "gw_qnx.h"

/*
 * Frames read per gw_can_read() call, so that a busy CAN bus cannot keep
 * the event loop from the other descriptors.
 */
#define READ_MAX 32

/*
 * The error frames the port asks for (hw/socketcan.h, CAN_RAW_ERR_FILTER):
 * bus-off and its end, controller state changes (warning, error passive)
 * and missing acknowledgements. Bus error frames are left out: there can
 * be one per broken frame on the bus.
 */
#define ERR_MASK                                                              \
	((can_err_mask_t)(CAN_ERR_BUSOFF | CAN_ERR_RESTARTED | CAN_ERR_CRTL | \
	    CAN_ERR_ACK))

/* hw/socketcan.h, CAN_ERR_CRTL data[1]: either error-passive bit. */
#define CRTL_PASSIVE (CAN_ERR_CRTL_RX_PASSIVE | CAN_ERR_CRTL_TX_PASSIVE)

/*
 * One read or write: a struct can_frame (CAN_MTU bytes) or a struct
 * canfd_frame (CANFD_MTU bytes). The length tells them apart.
 */
union can_buf {
	struct can_frame cc;
	struct canfd_frame fd;
};

/* Sets up a closed port. Called once, before the first gw_can_open(). */
void
gw_can_init(struct gw_can *c)
{
	memset(c, 0, sizeof(*c));
	c->fd = -1;
	c->state = GW_STATE_DOWN;
}

/* Errors that mean the socket or the interface is gone. */
static bool
fatal_error(int error)
{
	return (error == ENETDOWN || error == EBADF || error == ENXIO ||
	    error == ENODEV);
}

/*
 * Opens a raw socket on interface ifname in the io-sock instance at sock
 * ("" for the default one). Returns 0, with the port up, or an errno
 * value, with the port still closed. Called by the event loop at start-up
 * and to reopen the port.
 */
int
gw_can_open(struct gw_can *c, const char *ifname, const char *sock)
{
	struct sockaddr_can addr;
	struct ifreq ifr;
	union can_buf b;
	can_err_mask_t mask = ERR_MASK;
	int on = 1, off = 0;
	int error, s;

	strlcpy(c->ifname, ifname, sizeof(c->ifname));
	s = gw_qnx_socket(sock, PF_CAN, SOCK_RAW, CAN_RAW);
	if (s == -1)
		return (errno);

	memset(&ifr, 0, sizeof(ifr));
	strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
	if (ioctl(s, SIOCGIFINDEX, &ifr) == -1)
		goto out_errno;

	/* hw/socketcan.h: unlike Linux, struct sockaddr_can has sa_len. */
	memset(&addr, 0, sizeof(addr));
	addr.sa_len = sizeof(addr);
	addr.can_family = AF_CAN;
	addr.can_ifindex = ifr.ifr_index;
	if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) == -1)
		goto out_errno;

	/*
	 * CAN FD frames reach only sockets that ask for them. Our own frames
	 * never come back to this socket (CAN_RAW_RECV_OWN_MSGS off, also the
	 * default), so nothing is routed twice. CAN_RAW_LOOPBACK stays on, so
	 * that other programs on this machine see the frames we send, as
	 * they would see those of any other node.
	 */
	if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof(on)) != 0)
		goto out_errno;
	if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_RECV_OWN_MSGS, &off,
		sizeof(off)) != 0)
		goto out_errno;
	if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_ERR_FILTER, &mask,
		sizeof(mask)) != 0)
		goto out_errno;
	if ((error = gw_qnx_nonblock(s)) != 0)
		goto out_close;

	/*
	 * bind() succeeds on an interface that is down; reads on it then fail
	 * with ENETDOWN. Look without taking a frame, so that the port only
	 * comes up on an interface that can carry frames.
	 */
	if (recv(s, &b, sizeof(b), MSG_PEEK) == -1 && errno != EWOULDBLOCK &&
	    errno != EAGAIN)
		goto out_errno;

	c->fd = s;
	c->ifindex = ifr.ifr_index;
	c->state = GW_STATE_UP;
	c->err = 0;
	c->ctrl = 0;
	return (0);

out_errno:
	error = errno;
out_close:
	close(s);
	return (error);
}

/* Closes the port, which is then down. Safe on a closed port. */
void
gw_can_close(struct gw_can *c)
{
	if (c->fd != -1)
		close(c->fd);
	c->fd = -1;
	c->state = GW_STATE_DOWN;
	c->err = 0;
}

/*
 * Checks that the socket and its interface still work: a quiet bus gives
 * no read or write that would fail. Asks the CAN module for the
 * interface's flags (hw/socketcan.h, SIOCGCANDEVINFO): the call fails once
 * the io-sock instance or the interface has gone, and IFF_UP is clear
 * after "ifconfig down". Called from the event loop every "reopen"
 * milliseconds and when select() reports a bad descriptor. Returns 0, or
 * the error, which is also left in c->err.
 */
int
gw_can_check(struct gw_can *c)
{
	can_devinfo_t info;

	if (c->fd == -1 || c->err != 0)
		return (c->err);
	memset(&info, 0, sizeof(info));
	info.ifindex = c->ifindex;
	if (ioctl(c->fd, SIOCGCANDEVINFO, &info) == -1)
		c->err = errno != 0 ? errno : EIO;
	else if ((info.flags & IFF_UP) == 0)
		c->err = ENETDOWN;
	return (c->err);
}

/*
 * Acts on one error frame (hw/socketcan.h, CAN_ERR_FLAG): bus-off takes
 * the bus down until the controller reports a restart; error passive is
 * a state of its own in which frames are still sent. Each change is
 * logged once.
 */
static void
error_frame(struct gw_can *c, const struct can_frame *ef)
{
	uint32_t cls = ef->can_id & CAN_ERR_MASK;
	uint8_t ctrl;

	c->st.rx_err++;
	if ((cls & CAN_ERR_BUSOFF) != 0 && c->state != GW_STATE_DOWN) {
		gw_qnx_logf(GW_LOG_WARN, "can: %s: bus off", c->ifname);
		c->state = GW_STATE_DOWN;
	}
	if ((cls & CAN_ERR_RESTARTED) != 0) {
		gw_qnx_logf(GW_LOG_INFO, "can: %s: controller restarted",
		    c->ifname);
		c->state = GW_STATE_UP;
		c->ctrl = 0;
	}
	if ((cls & CAN_ERR_CRTL) != 0) {
		ctrl = ef->data[1];
		if (ctrl != c->ctrl)
			gw_qnx_logf(GW_LOG_INFO,
			    "can: %s: controller status 0x%02x", c->ifname,
			    ctrl);
		c->ctrl = ctrl;
		if ((ctrl & CRTL_PASSIVE) != 0 && c->state == GW_STATE_UP)
			c->state = GW_STATE_PASSIVE;
		else if ((ctrl & CRTL_PASSIVE) == 0 &&
		    c->state == GW_STATE_PASSIVE)
			c->state = GW_STATE_UP;
	}
	if ((cls & CAN_ERR_ACK) != 0)
		gw_qnx_logf(GW_LOG_DEBUG, "can: %s: no acknowledgement",
		    c->ifname);
}

/*
 * Converts a frame read from the socket, n bytes long, to the core's
 * frame. Returns false for a length or format the gateway cannot carry.
 */
static bool
frame_from_can(const union can_buf *b, size_t n, struct gw_frame *f)
{
	canid_t id = b->cc.can_id;

	memset(f, 0, sizeof(*f));
	if ((id & CAN_EFF_FLAG) != 0) {
		f->flags |= GW_F_EFF;
		f->id = id & CAN_EFF_MASK;
	} else
		f->id = id & CAN_SFF_MASK;

	if (n == CANFD_MTU) {
		if (!acf_fd_len_ok(b->fd.len))
			return (false);
		f->flags |= GW_F_FD;
		if ((b->fd.flags & CANFD_FLAGS_BRS) != 0)
			f->flags |= GW_F_BRS;
		if ((b->fd.flags & CANFD_FLAGS_ESI) != 0)
			f->flags |= GW_F_ESI;
		f->len = b->fd.len;
		memcpy(f->data, b->fd.data, f->len);
		return (true);
	}
	if (n != CAN_MTU || b->cc.len > CAN_MAX_DLEN)
		return (false);
	if ((id & CAN_RTR_FLAG) != 0) {
		/*
		 * The core carries a remote frame with length 0: ACF CAN has
		 * no field for the length it requests.
		 */
		f->flags |= GW_F_RTR;
		return (true);
	}
	f->len = b->cc.len;
	memcpy(f->data, b->cc.data, f->len);
	return (true);
}

/*
 * Reads the frames waiting on the socket, up to READ_MAX, and passes
 * each data frame to cb. Error frames update the port's state. Called
 * from the event loop when the socket is readable. Returns 0, or the
 * errno value of a fatal error, which is also left in c->err.
 */
int
gw_can_read(struct gw_can *c, gw_rx_cb_t *cb, void *arg)
{
	struct gw_frame f;
	union can_buf b;
	ssize_t n;
	int i;

	for (i = 0; i < READ_MAX && c->fd != -1 && c->err == 0; i++) {
		n = read(c->fd, &b, sizeof(b));
		if (n == -1) {
			if (errno == EWOULDBLOCK || errno == EAGAIN ||
			    errno == EINTR)
				break;
			if (fatal_error(errno))
				c->err = errno;
			else
				gw_qnx_logf(GW_LOG_WARN, "can: %s: read: %s",
				    c->ifname, strerror(errno));
			break;
		}
		if ((size_t)n >= CAN_MTU && (b.cc.can_id & CAN_ERR_FLAG) != 0) {
			error_frame(c, &b.cc);
			continue;
		}
		if (!frame_from_can(&b, (size_t)n, &f)) {
			c->st.rx_bad++;
			continue;
		}
		c->st.rx++;
		cb(arg, &f, false);
	}
	return (c->err);
}

/*
 * Writes one frame: a struct can_frame for a classic frame, a struct
 * canfd_frame for a CAN FD frame. This is the CAN part of the core's
 * struct gw_env send function, so it must not call back into the core.
 * Returns 0 or an errno value; a fatal one is also left in c->err for
 * the event loop.
 */
int
gw_can_send(struct gw_can *c, const struct gw_frame *f)
{
	union can_buf b;
	size_t n;
	ssize_t w;
	int error;

	if (c->fd == -1)
		return (ENETDOWN);
	memset(&b, 0, sizeof(b));
	b.cc.can_id = f->id;
	if ((f->flags & GW_F_EFF) != 0)
		b.cc.can_id |= CAN_EFF_FLAG;
	if ((f->flags & GW_F_RTR) != 0)
		b.cc.can_id |= CAN_RTR_FLAG;
	if ((f->flags & GW_F_FD) != 0) {
		if ((f->flags & GW_F_BRS) != 0)
			b.fd.flags |= CANFD_FLAGS_BRS;
		if ((f->flags & GW_F_ESI) != 0)
			b.fd.flags |= CANFD_FLAGS_ESI;
		b.fd.len = f->len;
		memcpy(b.fd.data, f->data, f->len);
		n = CANFD_MTU;
	} else {
		b.cc.len = f->len;
		memcpy(b.cc.data, f->data, f->len);
		n = CAN_MTU;
	}

	w = write(c->fd, &b, n);
	if (w == (ssize_t)n) {
		c->st.tx++;
		return (0);
	}
	error = w == -1 ? errno : EIO;
	c->st.tx_err++;
	if (fatal_error(error))
		c->err = error;
	return (error);
}

/* Logs the port's counters at the info level. */
void
gw_can_dump(const struct gw_can *c)
{
	gw_qnx_logf(GW_LOG_INFO,
	    "can port %s: rx %lu, rx_err %lu, rx_bad %lu, tx %lu, tx_err %lu",
	    c->ifname, (unsigned long)c->st.rx, (unsigned long)c->st.rx_err,
	    (unsigned long)c->st.rx_bad, (unsigned long)c->st.tx,
	    (unsigned long)c->st.tx_err);
}
