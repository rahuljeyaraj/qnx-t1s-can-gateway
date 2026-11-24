/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Writes the golden IEEE 1722 frames to a pcap capture file, so that a
 * protocol analyser such as Wireshark can check them independently:
 *
 *	acf_pcap <file.pcap>
 *
 * V1, V2 and V4 to V9 go out as Ethernet frames with EtherType 0x22f0
 * (V10 already is one), and V3 as a UDP datagram to port 17220. The
 * addresses are documentation values: MAC 02:00:00:00:00:01 and :02,
 * IPv4 192.0.2.1 and 192.0.2.2 (RFC 5737). `make -C tests pcap` writes
 * build/host/acf-golden.pcap.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "acf.h"
#include "acf_vectors.h"

/* The classic pcap file format, link type 1 (Ethernet). */
#define PCAP_MAGIC	   0xa1b2c3d4U
#define PCAP_VERSION_MAJOR 2
#define PCAP_VERSION_MINOR 4
#define PCAP_SNAPLEN	   65535
#define PCAP_LINK_ETHERNET 1

#define ETH_ALEN	   6
#define ETH_HDR_LEN	   14
#define ETH_MIN_LEN	   60 /* without the frame check sequence */
#define ETHERTYPE_IPV4	   0x0800
#define IPV4_HDR_LEN	   20
#define IPV4_TTL	   64
#define IPV4_DF		   0x4000
#define IPPROTO_UDP_NUM	   17
#define UDP_HDR_LEN	   8

#define FRAME_MAX	   128

static const uint8_t mcast[ETH_ALEN] = { 0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00 };
static const uint8_t mac1[ETH_ALEN] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
static const uint8_t mac2[ETH_ALEN] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
static const uint8_t ip1[4] = { 192, 0, 2, 1 };
static const uint8_t ip2[4] = { 192, 0, 2, 2 };

static void
put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void
put_le32(uint8_t *p, uint32_t v)
{
	put_le16(p, (uint16_t)v);
	put_le16(p + 2, (uint16_t)(v >> 16));
}

static void
put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static size_t
eth_hdr(uint8_t *p, const uint8_t *dst, uint16_t type)
{
	memcpy(p, dst, ETH_ALEN);
	memcpy(p + ETH_ALEN, mac1, ETH_ALEN);
	put_be16(p + 2 * ETH_ALEN, type);
	return (ETH_HDR_LEN);
}

/* The IPv4 header checksum (RFC 791): ones' complement of the sum. */
static uint16_t
ip_sum(const uint8_t *p, size_t n)
{
	uint32_t sum = 0;
	size_t i;

	for (i = 0; i < n; i += 2)
		sum += (uint32_t)(p[i] << 8 | p[i + 1]);
	while (sum > 0xffff)
		sum = (sum & 0xffff) + (sum >> 16);
	return ((uint16_t)~sum);
}

/* Builds V3 as Ethernet + IPv4 + UDP. Returns the frame length. */
static size_t
udp_frame(uint8_t *f, const struct t_vec *v)
{
	uint8_t *ip, *udp;
	size_t n;

	n = eth_hdr(f, mac2, ETHERTYPE_IPV4);
	ip = f + n;
	memset(ip, 0, IPV4_HDR_LEN);
	ip[0] = 0x45; /* version 4, header 5 words */
	put_be16(ip + 2, (uint16_t)(IPV4_HDR_LEN + UDP_HDR_LEN + v->len));
	put_be16(ip + 6, IPV4_DF);
	ip[8] = IPV4_TTL;
	ip[9] = IPPROTO_UDP_NUM;
	memcpy(ip + 12, ip1, sizeof(ip1));
	memcpy(ip + 16, ip2, sizeof(ip2));
	put_be16(ip + 10, ip_sum(ip, IPV4_HDR_LEN));
	udp = ip + IPV4_HDR_LEN;
	put_be16(udp, ACF_UDP_PORT);
	put_be16(udp + 2, ACF_UDP_PORT);
	put_be16(udp + 4, (uint16_t)(UDP_HDR_LEN + v->len));
	/* A zero UDP checksum means "not computed" over IPv4. */
	put_be16(udp + 6, 0);
	memcpy(udp + UDP_HDR_LEN, v->buf, v->len);
	return (n + IPV4_HDR_LEN + UDP_HDR_LEN + v->len);
}

static int
put_record(FILE *fp, uint32_t sec, const uint8_t *f, size_t n)
{
	uint8_t rec[16];

	put_le32(rec, sec);
	put_le32(rec + 4, 0);
	put_le32(rec + 8, (uint32_t)n);
	put_le32(rec + 12, (uint32_t)n);
	if (fwrite(rec, sizeof(rec), 1, fp) != 1 || fwrite(f, n, 1, fp) != 1)
		return (EIO);
	return (0);
}

int
main(int argc, char **argv)
{
	static const enum t_vec_id order[] = { T_V1, T_V2, T_V3, T_V4, T_V5,
		T_V6, T_V7, T_V8, T_V9, T_V10 };
	uint8_t hdr[24], f[FRAME_MAX];
	const struct t_vec *v;
	size_t i, n;
	FILE *fp;
	int error = 0;

	if (argc != 2) {
		fprintf(stderr, "usage: acf_pcap <file.pcap>\n");
		return (1);
	}
	fp = fopen(argv[1], "wb");
	if (fp == NULL) {
		perror(argv[1]);
		return (1);
	}
	put_le32(hdr, PCAP_MAGIC);
	put_le16(hdr + 4, PCAP_VERSION_MAJOR);
	put_le16(hdr + 6, PCAP_VERSION_MINOR);
	put_le32(hdr + 8, 0);  /* thiszone */
	put_le32(hdr + 12, 0); /* sigfigs */
	put_le32(hdr + 16, PCAP_SNAPLEN);
	put_le32(hdr + 20, PCAP_LINK_ETHERNET);
	if (fwrite(hdr, sizeof(hdr), 1, fp) != 1)
		error = EIO;

	for (i = 0; i < sizeof(order) / sizeof(order[0]) && error == 0; i++) {
		v = &t_vecs[order[i]];
		if (order[i] == T_V10) {
			memcpy(f, v->buf, v->len);
			n = v->len;
		} else if (order[i] == T_V3) {
			n = udp_frame(f, v);
		} else {
			n = eth_hdr(f, mcast, ACF_ETHERTYPE);
			memcpy(f + n, v->buf, v->len);
			n += v->len;
		}
		if (n < ETH_MIN_LEN) {
			memset(f + n, 0, ETH_MIN_LEN - n);
			n = ETH_MIN_LEN;
		}
		/* One frame per second, numbered from 1, for easy reading. */
		error = put_record(fp, (uint32_t)(i + 1), f, n);
	}
	if (fclose(fp) != 0 && error == 0)
		error = EIO;
	if (error != 0) {
		fprintf(stderr, "acf_pcap: %s: %s\n", argv[1], strerror(error));
		return (1);
	}
	return (0);
}
