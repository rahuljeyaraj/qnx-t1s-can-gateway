/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's 10BASE-T1S interface: the LAN8650/1 MAC-PHY on SPI,
 * driven by Espressif's lan865x component, with PLCA, a static IPv4
 * address and an L2 TAP file descriptor for the IEEE 1722 frames
 * (EtherType 0x22F0).
 *
 * ESP-IDF code: called once at start-up.
 */

#ifndef BODY_NET_H
#define BODY_NET_H

#include <stdint.h>

#include "node.h"

enum body_net_state body_net_start(const uint8_t *mac, const uint8_t *mcast,
    int *fd);

#endif /* BODY_NET_H */
