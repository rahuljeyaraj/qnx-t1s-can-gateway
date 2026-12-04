# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# The node's component. The gateway's IEEE 1722 codec is built from the
# repository's src/ by path, so the node and the gateway share one copy.
# body.c, body_out.c and body_eth.c are portable C99 and are also built by
# the host tests in tests/.

set(gw_src "${CMAKE_CURRENT_LIST_DIR}/../../../src")

idf_component_register(
    SRCS "main.c" "body.c" "body_out.c" "body_eth.c" "net.c" "light.c"
         "needle.c" "vent.c" "console.c" "${gw_src}/acf.c"
    INCLUDE_DIRS "." "${gw_src}"
    REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_rmt esp_driver_spi
             esp_driver_usb_serial_jtag esp_eth esp_event esp_netif
             esp_timer vfs)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
