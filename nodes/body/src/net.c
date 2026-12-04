/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's 10BASE-T1S interface. See net.h.
 *
 * The MAC-PHY needs a set-up time from CS_N going low to the first SCLK
 * edge (LAN8650/1 data sheet, SPI timing). With BODY_CS_GPIO the node
 * gives the lan865x component its own SPI functions, which drive chip
 * select as a GPIO and wait BODY_CS_SETUP_US before each transfer. The
 * component makes each OPEN Alliance TC6 transfer one SPI transaction,
 * so chip select frames each transfer as the protocol needs.
 */

#include <sys/ioctl.h>

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "acf.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_eth.h"
#include "esp_eth_mac_lan865x.h"
#include "esp_eth_phy_lan865x.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_vfs_l2tap.h"
#include "net.h"
#include "node.h"
#include "sdkconfig.h"

#define SPI_HOST  SPI2_HOST
#define SPI_QUEUE 4
/* BODY_PLCA_ID that turns PLCA off, as in qnx-t1s's hw.lan865x.plca_id. */
#define PLCA_OFF 255

static const char tag[] = "net";

#if CONFIG_BODY_CS_GPIO
/* What cs_spi_init() needs. */
struct cs_spi_cfg {
	spi_host_device_t host;
	spi_device_interface_config_t dev;
	int cs;
	uint32_t setup_us;
};

/* The context the component passes to the functions below. */
struct cs_spi {
	spi_device_handle_t dev;
	int cs;
	uint32_t setup_us;
};

/*
 * eth_spi_custom_driver_config_t, init: adds the MAC-PHY to the SPI bus
 * with no hardware chip select, and makes the chip select pin an output,
 * high (not selected). Called by esp_eth_mac_new_lan865x(). Returns the
 * context, or NULL.
 */
static void *
cs_spi_init(const void *arg)
{
	const struct cs_spi_cfg *cfg = arg;
	gpio_config_t io = {
		.pin_bit_mask = 1ULL << cfg->cs,
		.mode = GPIO_MODE_OUTPUT,
	};
	struct cs_spi *s;

	s = calloc(1, sizeof(*s));
	if (s == NULL)
		return (NULL);
	s->cs = cfg->cs;
	s->setup_us = cfg->setup_us;
	gpio_set_level(s->cs, 1);
	if (gpio_config(&io) != ESP_OK)
		goto out_free;
	if (spi_bus_add_device(cfg->host, &cfg->dev, &s->dev) != ESP_OK)
		goto out_free;
	return (s);

out_free:
	free(s);
	return (NULL);
}

/* eth_spi_custom_driver_config_t, deinit. */
static esp_err_t
cs_spi_deinit(void *ctx)
{
	struct cs_spi *s = ctx;
	esp_err_t err;

	err = spi_bus_remove_device(s->dev);
	gpio_set_level(s->cs, 1);
	free(s);
	return (err);
}

/*
 * One full-duplex transfer of len bytes, framed by chip select. The
 * component holds its SPI lock around every call, so transfers never
 * overlap.
 */
static esp_err_t
cs_spi_xfer(struct cs_spi *s, void *rx, const void *tx, uint32_t len)
{
	spi_transaction_t t = {
		.length = 8 * len,
		.tx_buffer = tx,
		.rx_buffer = rx,
	};
	esp_err_t err;

	gpio_set_level(s->cs, 0);
	esp_rom_delay_us(s->setup_us);
	err = spi_device_polling_transmit(s->dev, &t);
	gpio_set_level(s->cs, 1);
	return (err);
}

/*
 * eth_spi_custom_driver_config_t, read and write. The TC6 protocol has no
 * separate command or address phase: the component builds them into the
 * data, and a read sends its buffer while it receives into it.
 */
static esp_err_t
cs_spi_read(void *ctx, uint32_t cmd, uint32_t addr, void *data, uint32_t len)
{
	(void)cmd;
	(void)addr;
	return (cs_spi_xfer(ctx, data, data, len));
}

static esp_err_t
cs_spi_write(void *ctx, uint32_t cmd, uint32_t addr, const void *data,
    uint32_t len)
{
	(void)cmd;
	(void)addr;
	return (cs_spi_xfer(ctx, NULL, data, len));
}
#endif /* CONFIG_BODY_CS_GPIO */

static esp_err_t
phy_ioctl(esp_eth_handle_t eth, int cmd, void *arg, const char *what)
{
	esp_err_t err;

	err = esp_eth_ioctl(eth, (esp_eth_io_cmd_t)cmd, arg);
	if (err != ESP_OK)
		ESP_LOGE(tag, "%s: %s", what, esp_err_to_name(err));
	return (err);
}

/*
 * PLCA (lan86xx_common README): every node needs a unique ID and the same
 * transmit opportunity timer; only the coordinator, ID 0, uses the node
 * count. Bursts stay off.
 */
static esp_err_t
plca_setup(esp_eth_handle_t eth)
{
	bool on = CONFIG_BODY_PLCA_ID != PLCA_OFF;
	uint8_t id = CONFIG_BODY_PLCA_ID;
	uint8_t count = CONFIG_BODY_PLCA_COUNT;
	uint8_t to = CONFIG_BODY_PLCA_TO;
	uint8_t burst = 0;
	esp_err_t err;

	if (on) {
		err = phy_ioctl(eth, LAN86XX_ETH_CMD_S_PLCA_ID, &id, "PLCA ID");
		if (err != ESP_OK)
			return (err);
		err = phy_ioctl(eth, LAN86XX_ETH_CMD_S_PLCA_TOT, &to,
		    "PLCA TO timer");
		if (err != ESP_OK)
			return (err);
		err = phy_ioctl(eth, LAN86XX_ETH_CMD_S_MAX_BURST_COUNT, &burst,
		    "PLCA burst");
		if (err != ESP_OK)
			return (err);
		if (id == 0) {
			err = phy_ioctl(eth, LAN86XX_ETH_CMD_S_PLCA_NCNT,
			    &count, "PLCA node count");
			if (err != ESP_OK)
				return (err);
		}
	}
	err = phy_ioctl(eth, LAN86XX_ETH_CMD_S_EN_PLCA, &on, "PLCA enable");
	if (err != ESP_OK)
		return (err);
	if (on && id == 0)
		ESP_LOGI(tag, "PLCA coordinator, node ID 0, node count %u",
		    (unsigned)count);
	else if (on)
		ESP_LOGI(tag, "PLCA follower, node ID %u", (unsigned)id);
	else
		ESP_LOGI(tag, "PLCA off (CSMA/CD)");
	return (ESP_OK);
}

/*
 * Sets up the SPI bus and the MAC-PHY. *absent is set when the driver
 * could not be installed, which is what happens when no MAC-PHY answers
 * on the bus.
 */
static esp_err_t
eth_setup(const uint8_t *mac, const uint8_t *mcast, esp_eth_handle_t *ethp,
    bool *absent)
{
	spi_bus_config_t bus = {
		.mosi_io_num = CONFIG_BODY_PIN_SPI_MOSI,
		.miso_io_num = CONFIG_BODY_PIN_SPI_MISO,
		.sclk_io_num = CONFIG_BODY_PIN_SPI_SCLK,
		.quadwp_io_num = -1,
		.quadhd_io_num = -1,
	};
	spi_device_interface_config_t dev = {
		.mode = 0,
		.clock_speed_hz = CONFIG_BODY_SPI_HZ,
#if CONFIG_BODY_CS_GPIO
		.spics_io_num = -1,
#else
		.spics_io_num = CONFIG_BODY_PIN_SPI_CS,
#endif
		.queue_size = SPI_QUEUE,
	};
	eth_lan865x_config_t lan = ETH_LAN865X_DEFAULT_CONFIG(SPI_HOST, &dev);
	eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
	eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
	esp_eth_mac_t *mac_drv;
	esp_eth_phy_t *phy_drv;
	esp_eth_config_t eth_cfg;
	esp_err_t err;
#if CONFIG_BODY_CS_GPIO
	static struct cs_spi_cfg cs_cfg;

	cs_cfg.host = SPI_HOST;
	cs_cfg.dev = dev;
	cs_cfg.cs = CONFIG_BODY_PIN_SPI_CS;
	cs_cfg.setup_us = CONFIG_BODY_CS_SETUP_US;
	lan.custom_spi_driver.config = &cs_cfg;
	lan.custom_spi_driver.init = cs_spi_init;
	lan.custom_spi_driver.deinit = cs_spi_deinit;
	lan.custom_spi_driver.read = cs_spi_read;
	lan.custom_spi_driver.write = cs_spi_write;
#endif

	/* The component takes the MAC-PHY's interrupt through this service. */
	err = gpio_install_isr_service(0);
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
		return (err);
	err = spi_bus_initialize(SPI_HOST, &bus, SPI_DMA_CH_AUTO);
	if (err != ESP_OK)
		return (err);

	lan.int_gpio_num = CONFIG_BODY_PIN_INT;
	phy_cfg.reset_gpio_num = CONFIG_BODY_PIN_RST;
	mac_drv = esp_eth_mac_new_lan865x(&lan, &mac_cfg);
	if (mac_drv == NULL)
		return (ESP_FAIL);
	phy_drv = esp_eth_phy_new_lan865x(&phy_cfg);
	if (phy_drv == NULL)
		return (ESP_FAIL);
	eth_cfg = (esp_eth_config_t)ETH_DEFAULT_CONFIG(mac_drv, phy_drv);
	err = esp_eth_driver_install(&eth_cfg, ethp);
	if (err != ESP_OK) {
		/*
		 * The component's receive task polls the MAC-PHY whenever its
		 * interrupt line reads low; without a MAC-PHY it would log an
		 * error every second. Deleting the MAC stops the task and
		 * frees the SPI device.
		 */
		mac_drv->del(mac_drv);
		phy_drv->del(phy_drv);
		spi_bus_free(SPI_HOST);
		*absent = true;
		return (err);
	}

	err = esp_eth_ioctl(*ethp, ETH_CMD_S_MAC_ADDR, (void *)mac);
	if (err != ESP_OK)
		return (err);
	/* The frames from the gateway go to its multicast address. */
	err = esp_eth_ioctl(*ethp, ETH_CMD_ADD_MAC_FILTER, (void *)mcast);
	if (err != ESP_OK)
		return (err);
	return (plca_setup(*ethp));
}

static esp_err_t
netif_setup(esp_eth_handle_t eth)
{
	static esp_netif_ip_info_t ip;
	esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
	esp_netif_config_t cfg = {
		.base = &base,
		.stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
	};
	esp_netif_t *netif;
	esp_err_t err;

	/* A fixed address: there is no DHCP server on the bus. */
	err = esp_netif_str_to_ip4(CONFIG_BODY_IP, &ip.ip);
	if (err == ESP_OK)
		err = esp_netif_str_to_ip4(CONFIG_BODY_NETMASK, &ip.netmask);
	if (err != ESP_OK) {
		ESP_LOGE(tag, "bad address setting '%s'/'%s'", CONFIG_BODY_IP,
		    CONFIG_BODY_NETMASK);
		return (err);
	}
	base.flags = (esp_netif_flags_t)(base.flags & ~ESP_NETIF_DHCP_CLIENT);
	base.ip_info = &ip;

	err = esp_netif_init();
	if (err != ESP_OK)
		return (err);
	err = esp_event_loop_create_default();
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
		return (err);
	netif = esp_netif_new(&cfg);
	if (netif == NULL)
		return (ESP_FAIL);
	return (esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
}

/* ETH_EVENT handler: keeps the link state for the status task. */
static void
on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	(void)arg;
	(void)base;
	(void)data;
	switch (id) {
	case ETHERNET_EVENT_CONNECTED:
		ESP_LOGI(tag, "link up");
		body_node_lock();
		body_node.link = true;
		body_node_unlock();
		break;
	case ETHERNET_EVENT_DISCONNECTED:
		ESP_LOGW(tag, "link down");
		body_node_lock();
		body_node.link = false;
		body_node_unlock();
		break;
	default:
		break;
	}
}

/*
 * Opens an L2 TAP file descriptor on the interface that receives
 * EtherType 0x22F0 and sends whole Ethernet frames of that type. The IP
 * stack never sees these frames.
 */
static esp_err_t
tap_open(esp_eth_handle_t eth, int *fdp)
{
	uint16_t type = ACF_ETHERTYPE;
	esp_err_t err;
	int fd;

	err = esp_vfs_l2tap_intf_register(NULL);
	if (err != ESP_OK)
		return (err);
	fd = open(L2TAP_VFS_DEFAULT_PATH, O_RDWR);
	if (fd < 0)
		return (ESP_FAIL);
	if (ioctl(fd, L2TAP_S_DEVICE_DRV_HNDL, eth) < 0 ||
	    ioctl(fd, L2TAP_S_RCV_FILTER, &type) < 0) {
		close(fd);
		return (ESP_FAIL);
	}
	*fdp = fd;
	return (ESP_OK);
}

/*
 * Brings up the interface with MAC address mac, accepting frames to the
 * multicast address mcast, and returns in *fd an L2 TAP file descriptor
 * for the EtherType 0x22F0 frames. Both addresses are BODY_ETH_ADDR_LEN
 * bytes.
 *
 * Called once from app_main(). Returns BODY_NET_UP, BODY_NET_ABSENT when
 * no MAC-PHY answered on SPI (no Click, or a wiring fault), or
 * BODY_NET_FAILED when a later step failed. Nothing is retried; the
 * node's outputs run either way.
 */
enum body_net_state
body_net_start(const uint8_t *mac, const uint8_t *mcast, int *fd)
{
	esp_eth_handle_t eth = NULL;
	bool absent = false;
	esp_err_t err;

	err = eth_setup(mac, mcast, &eth, &absent);
	if (err != ESP_OK) {
		if (absent) {
			ESP_LOGE(tag,
			    "Click absent: the MAC-PHY did not answer "
			    "on SPI (%s)",
			    esp_err_to_name(err));
			return (BODY_NET_ABSENT);
		}
		ESP_LOGE(tag, "MAC-PHY set-up: %s", esp_err_to_name(err));
		return (BODY_NET_FAILED);
	}
	err = netif_setup(eth);
	if (err != ESP_OK) {
		ESP_LOGE(tag, "network interface: %s", esp_err_to_name(err));
		return (BODY_NET_FAILED);
	}
	err = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID,
	    on_eth_event, NULL);
	if (err != ESP_OK) {
		ESP_LOGE(tag, "link events: %s", esp_err_to_name(err));
		return (BODY_NET_FAILED);
	}
	err = esp_eth_start(eth);
	if (err != ESP_OK) {
		ESP_LOGE(tag, "start: %s", esp_err_to_name(err));
		return (BODY_NET_FAILED);
	}
	err = tap_open(eth, fd);
	if (err != ESP_OK) {
		ESP_LOGE(tag, "L2 TAP: %s", esp_err_to_name(err));
		return (BODY_NET_FAILED);
	}
	ESP_LOGI(tag, "up: %s, raw frames on EtherType 0x%04x", CONFIG_BODY_IP,
	    (unsigned)ACF_ETHERTYPE);
	return (BODY_NET_UP);
}
