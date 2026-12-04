/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Messages between the Zonewire processes and the gateway's app channel.
 *
 * Every process here serves a name_attach() channel and speaks these
 * messages: the gateway (t1s-gateway), alarm (zw-alarm), steering
 * (zw-steering), climate (zw-climate), chime (zw-chime), runaway
 * (zw-runaway) and sysmon (zw-sysmon). The structures are in host byte
 * order with natural alignment, so client and server must be built for
 * the same target. The gateway keeps a copy of this file as
 * src/gw_app_msg.h.
 *
 * ZW_GW_WAIT and ZW_STATUS_WAIT are answered at once when there is
 * news, and otherwise held until there is; a client waits
 * REPLY-blocked and never polls.
 */

#ifndef ZW_MSG_H
#define ZW_MSG_H

#include <stdint.h>
#include <sys/iomsg.h>

/* Private message types start above QNX's I/O message range. */
#define ZW_MSG(n) ((uint16_t)(_IO_MAX + 1u + (n)))

typedef struct { uint16_t type; uint16_t subtype; } zw_hdr_t;   /* subtype 0 */

enum { ZW_BUS_CAN = 0, ZW_BUS_T1S = 1 };

typedef struct {
    uint32_t id;        /* 11-bit identifier */
    uint8_t  bus;       /* ZW_BUS_* */
    uint8_t  len;       /* 0 to 64 */
    uint8_t  fd;        /* 1 = CAN FD frame (with BRS on CAN) */
    uint8_t  rsvd;
    uint8_t  data[64];
} zw_frame_t;           /* 72 bytes */

typedef struct { uint8_t bus; uint8_t rsvd[3]; uint32_t id; } zw_sub_t;

/* t1s-gateway */
#define ZW_GW_WAIT  ZW_MSG(0)
typedef struct {
    zw_hdr_t hdr;
    uint32_t after_seq;   /* 0 = from now on */
    uint8_t  bus_up;      /* last bus_up the client saw */
    uint8_t  count;       /* 1 to 16 entries in sub[] */
    uint16_t rsvd;
    zw_sub_t sub[16];
} zw_gw_wait_t;
typedef struct {
    uint32_t last_seq;
    uint8_t  bus_up;      /* bit 0 CAN, bit 1 T1S */
    uint8_t  count;       /* 0 to 8 frames */
    uint16_t dropped;     /* matching frames lost from the ring */
    zw_frame_t f[8];
} zw_gw_wait_reply_t;

#define ZW_GW_SEND  ZW_MSG(1)
typedef struct { zw_hdr_t hdr; zw_frame_t f; } zw_gw_send_t;
/* Reply status: EOK, ENETDOWN (bus down), EINVAL (bad bus, id or len). */

/* Every status server below */
#define ZW_STATUS_WAIT ZW_MSG(10)
typedef struct { zw_hdr_t hdr; uint32_t after_gen; } zw_status_wait_t;
/* Reply: uint32_t gen, then the server's status struct. */

typedef struct { uint8_t state; uint8_t locked; uint16_t speed_dkmh;
                 int32_t tilt_mdeg; int32_t limit_mdeg; } zw_alarm_status_t;
/* state: 0 OFF, 1 ARMED, 2 ALARM */
typedef struct { int16_t knob_ddeg; int16_t wheel_ddeg;
                 uint8_t input_ok; uint8_t rsvd[3]; } zw_steering_status_t;
typedef struct { int32_t temp_mdegc; int32_t rh_mpct;
                 uint8_t heated; uint8_t vent_pct; uint16_t rsvd; } zw_climate_status_t;
typedef struct { int32_t t1s_pid; uint32_t restarts;
                 uint8_t t1s_state; uint8_t rsvd[3]; } zw_sysmon_status_t;
/* t1s_state: 0 unknown, 1 running, 2 stopped */
typedef struct { uint8_t running; uint8_t rsvd[3]; } zw_runaway_status_t;

/* Commands */
#define ZW_ALARM_LOCK    ZW_MSG(20)  /* zw_hdr_t + uint8_t locked + 3 rsvd; reply EOK */
#define ZW_RUNAWAY_START ZW_MSG(30)  /* zw_hdr_t; reply EOK, or EBUSY while running */
#define ZW_SYSMON_CRASH  ZW_MSG(40)  /* zw_hdr_t; reply EOK after kill(), or the error */

/* Pulse from alarm to chime: MsgSendPulse(coid, 18, ZW_PULSE_SIREN, 1 on / 0 off) */
#define ZW_PULSE_SIREN (_PULSE_CODE_MINAVAIL + 1)

/* The sizes are part of the interface. */
_Static_assert(sizeof(zw_hdr_t) == 4, "zw_hdr_t must be 4 bytes");
_Static_assert(sizeof(zw_frame_t) == 72, "zw_frame_t must be 72 bytes");
_Static_assert(sizeof(zw_sub_t) == 8, "zw_sub_t must be 8 bytes");
_Static_assert(sizeof(zw_gw_wait_t) == 140, "zw_gw_wait_t must be 140 bytes");
_Static_assert(sizeof(zw_gw_wait_reply_t) == 584,
    "zw_gw_wait_reply_t must be 584 bytes");
_Static_assert(sizeof(zw_gw_send_t) == 76, "zw_gw_send_t must be 76 bytes");
_Static_assert(sizeof(zw_status_wait_t) == 8,
    "zw_status_wait_t must be 8 bytes");
_Static_assert(sizeof(zw_alarm_status_t) == 12,
    "zw_alarm_status_t must be 12 bytes");
_Static_assert(sizeof(zw_steering_status_t) == 8,
    "zw_steering_status_t must be 8 bytes");
_Static_assert(sizeof(zw_climate_status_t) == 12,
    "zw_climate_status_t must be 12 bytes");
_Static_assert(sizeof(zw_sysmon_status_t) == 12,
    "zw_sysmon_status_t must be 12 bytes");
_Static_assert(sizeof(zw_runaway_status_t) == 4,
    "zw_runaway_status_t must be 4 bytes");

#endif /* ZW_MSG_H */
