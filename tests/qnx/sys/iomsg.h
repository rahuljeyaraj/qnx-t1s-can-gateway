/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Stands in for QNX's <sys/iomsg.h> in the host tests. gw_app_msg.h
 * needs only _IO_MAX from it: message types 0 to _IO_MAX (0 to 511) are
 * QNX's own, as the name_attach() reference says, and the app channel's
 * types start above them.
 */

#ifndef T_SYS_IOMSG_H
#define T_SYS_IOMSG_H

#define _IO_MAX 0x1ff

#endif /* T_SYS_IOMSG_H */
