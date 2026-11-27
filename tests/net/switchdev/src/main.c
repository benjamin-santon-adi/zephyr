/*
 * Copyright (c) 2026 Analog Devices, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Switchdev core on a fake switch: ports 0, 1 and 2 have an interface, ports 1 and 2 are
 * grouped by the bridge interface.
 */

#define DT_DRV_COMPAT vnd_switchdev

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/net/switchdev.h>
#include <zephyr/ztest.h>

#define FAKE_ROUTES 64
#define TEST_PTYPE  0x88b5U
#define FRAME_LEN   60
#define SETTLE_MS   200

#define SW_NODE DT_NODELABEL(fake_switch)

static const uint8_t mac_port[3][NET_ETH_ADDR_LEN] = {
	{0x02, 0x00, 0x00, 0x00, 0x00, 0x10},
	{0x02, 0x00, 0x00, 0x00, 0x00, 0x11},
	{0x02, 0x00, 0x00, 0x00, 0x00, 0x12},
};
static const uint8_t mac_bridge[NET_ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x20};
static const uint8_t mac_bcast[NET_ETH_ADDR_LEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static const uint8_t mac_user[NET_ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x50};
static const uint8_t mac_user2[NET_ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x51};

/* Fake switch */

struct fake_route {
	bool used;
	bool receive;
	uint32_t portmap;
	uint8_t mac[NET_ETH_ADDR_LEN];
};

static struct {
	struct fake_route routes[FAKE_ROUTES];
	uint32_t last_xmit_portmap;
	int xmit_count;
	uint32_t joined_ports;
	int mac_set_port;
	int start_count;
} fake;

static struct fake_route *fake_find(const uint8_t *mac)
{
	ARRAY_FOR_EACH(fake.routes, i) {
		if (fake.routes[i].used && memcmp(fake.routes[i].mac, mac, NET_ETH_ADDR_LEN) == 0) {
			return &fake.routes[i];
		}
	}

	return NULL;
}

static int fake_send(const struct device *dev, struct net_pkt *pkt)
{
	ARG_UNUSED(dev);

	/* The interface of the packet decides the ports */
	fake.last_xmit_portmap = switchdev_iface_portmap(net_pkt_iface(pkt));
	fake.xmit_count++;
	return 0;
}

static int fake_route_add(const struct device *dev, const uint8_t *mac, uint32_t portmap,
			  bool receive)
{
	ARG_UNUSED(dev);

	ARRAY_FOR_EACH(fake.routes, i) {
		if (!fake.routes[i].used) {
			fake.routes[i].used = true;
			fake.routes[i].receive = receive;
			fake.routes[i].portmap = portmap;
			memcpy(fake.routes[i].mac, mac, NET_ETH_ADDR_LEN);
			return 0;
		}
	}

	return -ENOMEM;
}

static int fake_route_del(const struct device *dev, const uint8_t *mac)
{
	struct fake_route *r = fake_find(mac);

	ARG_UNUSED(dev);

	if (r == NULL) {
		return -ENOENT;
	}
	r->used = false;
	return 0;
}

static int fake_set_config(const struct device *dev, struct net_if *iface,
			   enum ethernet_config_type type, const struct ethernet_config *config)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(config);

	if (type != ETHERNET_CONFIG_TYPE_MAC_ADDRESS) {
		return -ENOTSUP;
	}

	fake.mac_set_port = switchdev_iface_port(iface);
	return 0;
}

static int fake_start(const struct device *dev, struct net_if *iface)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(iface);

	fake.start_count++;
	return 0;
}

static int fake_bridge_join(const struct device *dev, uint32_t ports)
{
	ARG_UNUSED(dev);

	fake.joined_ports = ports;
	return 0;
}

static const struct switchdev_driver_api fake_api = {
	.eth = {
		.start = fake_start,
		.send = fake_send,
		.set_config = fake_set_config,
	},
	.route_add = fake_route_add,
	.route_del = fake_route_del,
	.bridge_join = fake_bridge_join,
};

SWITCHDEV_DT_INST_DEFINE(0, NULL, NULL, NULL, 80, &fake_api, 81, NET_ETH_MTU);

/* Receive */

static K_SEM_DEFINE(rx_sem, 0, 1);
static struct net_if *rx_iface;

static enum net_verdict test_recv(struct net_if *iface, uint16_t ptype, struct net_pkt *pkt)
{
	ARG_UNUSED(ptype);
	ARG_UNUSED(pkt);

	rx_iface = iface;
	k_sem_give(&rx_sem);
	return NET_DROP;
}

ETH_NET_L3_REGISTER(TEST_SWITCHDEV, TEST_PTYPE, test_recv);

/* A driver receives a frame as any Ethernet driver does, on the interface of the switchdev */
static int recv_frame(int port, const uint8_t *dst)
{
	uint8_t frame[FRAME_LEN] = {0};
	struct net_if *iface = switchdev_rx_iface(DEVICE_DT_GET(SW_NODE), port);
	struct net_pkt *pkt;
	int ret;

	if (iface == NULL) {
		return -ENODEV;
	}

	memcpy(frame, dst, NET_ETH_ADDR_LEN);
	memcpy(&frame[NET_ETH_ADDR_LEN], mac_user, NET_ETH_ADDR_LEN);
	frame[12] = TEST_PTYPE >> 8;
	frame[13] = TEST_PTYPE & 0xff;

	rx_iface = NULL;
	k_sem_reset(&rx_sem);

	pkt = net_pkt_rx_alloc_with_buffer(iface, sizeof(frame), NET_AF_UNSPEC, 0, K_NO_WAIT);
	zassert_not_null(pkt);
	zassert_ok(net_pkt_write(pkt, frame, sizeof(frame)));

	ret = net_recv_data(iface, pkt);
	if (ret < 0) {
		net_pkt_unref(pkt);
	}

	return ret;
}

static void set_link(int port, bool up)
{
	net_eth_carrier_set(switchdev_port_get_iface(DEVICE_DT_GET(SW_NODE), port), up);
}

/* Tests */

static void before(void *fixture)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);

	ARG_UNUSED(fixture);

	zassert_ok(switchdev_route_clear(sw));
	for (int port = 0; port < 3; port++) {
		set_link(port, false);
	}
	k_msleep(SETTLE_MS);
	fake.xmit_count = 0;
}

ZTEST_SUITE(switchdev, NULL, NULL, before, NULL, NULL);

ZTEST(switchdev, test_interfaces)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct net_if *bridge = switchdev_bridge_get_iface(sw);

	zassert_not_null(bridge);
	zassert_mem_equal(net_if_get_link_addr(bridge)->addr, mac_bridge, NET_ETH_ADDR_LEN);
	zassert_equal(fake.joined_ports, BIT(1) | BIT(2));

	for (int port = 0; port < 3; port++) {
		struct net_if *iface = switchdev_port_get_iface(sw, port);

		zassert_not_null(iface, "port %d", port);
		zassert_not_equal(iface, bridge);
		zassert_mem_equal(net_if_get_link_addr(iface)->addr, mac_port[port],
				  NET_ETH_ADDR_LEN);
	}

	zassert_is_null(switchdev_port_get_iface(sw, 3));
	zassert_is_null(switchdev_port_get_iface(sw, -1));

	/* The driver is started for each interface, 3 ports and the bridge */
	zassert_equal(fake.start_count, 4);

	/* The interface of a port, and the bridge for the ports it groups, receive */
	zassert_equal(switchdev_rx_iface(sw, 0), switchdev_port_get_iface(sw, 0));
	zassert_equal(switchdev_rx_iface(sw, 1), bridge);
	zassert_equal(switchdev_rx_iface(sw, 2), bridge);
	zassert_is_null(switchdev_rx_iface(sw, 3));
	zassert_is_null(switchdev_rx_iface(sw, -1));

	/* The driver finds the ports of the interface it works for */
	zassert_equal(switchdev_iface_port(bridge), SWITCHDEV_BRIDGE_PORT);
	zassert_equal(switchdev_iface_portmap(bridge), BIT(1) | BIT(2));
	zassert_equal(switchdev_iface_port(switchdev_port_get_iface(sw, 2)), 2);
	zassert_equal(switchdev_iface_portmap(switchdev_port_get_iface(sw, 2)), BIT(2));
}

ZTEST(switchdev, test_internal_routes)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct fake_route *r;
	int internal = 0;

	/* Every interface MAC is received by the host and not forwarded */
	r = fake_find(mac_bridge);
	zassert_not_null(r);
	zassert_true(r->receive);
	zassert_equal(r->portmap, 0);

	for (int port = 0; port < 3; port++) {
		r = fake_find(mac_port[port]);
		zassert_not_null(r, "port %d", port);
		zassert_true(r->receive);
		zassert_equal(r->portmap, 0);
	}

	/* Broadcast goes to every port of the switchdev and to the host */
	r = fake_find(mac_bcast);
	zassert_not_null(r);
	zassert_true(r->receive);
	zassert_equal(r->portmap, BIT(0) | BIT(1) | BIT(2));

	/* The routes of the switchdev can't be removed: broadcast and the 4 interfaces */
	for (uint32_t i = 0; i < CONFIG_NET_SWITCHDEV_MAX_ROUTES; i++) {
		struct switchdev_route route;

		if (switchdev_route_get(sw, i, &route) != 0) {
			continue;
		}
		zassert_true(route.internal);
		zassert_equal(switchdev_route_remove(sw, i), -EPERM);
		internal++;
	}
	zassert_equal(internal, 5);
}

ZTEST(switchdev, test_route_api)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct switchdev_route route;
	struct fake_route *r;
	uint32_t index;

	zassert_ok(switchdev_route_add(sw, mac_user, BIT(0) | BIT(2), true, &index));
	r = fake_find(mac_user);
	zassert_not_null(r);
	zassert_equal(r->portmap, BIT(0) | BIT(2));
	zassert_true(r->receive);

	zassert_ok(switchdev_route_get(sw, index, &route));
	zassert_mem_equal(route.mac, mac_user, NET_ETH_ADDR_LEN);
	zassert_equal(route.portmap, BIT(0) | BIT(2));
	zassert_true(route.receive);
	zassert_false(route.internal);

	/* One route per MAC address, ports are the ones of the switchdev */
	zassert_equal(switchdev_route_add(sw, mac_user, BIT(1), false, NULL), -EEXIST);
	zassert_equal(switchdev_route_add(sw, mac_port[0], BIT(1), false, NULL), -EEXIST);
	zassert_equal(switchdev_route_add(sw, mac_bcast, 0, true, NULL), -EEXIST);
	zassert_equal(switchdev_route_add(sw, mac_user2, BIT(5), false, NULL), -EINVAL);
	zassert_equal(switchdev_route_add(sw, NULL, 0, false, NULL), -EINVAL);

	/* Without receive and without ports, the frames are dropped by the switch */
	zassert_ok(switchdev_route_add(sw, mac_user2, 0, false, NULL));
	zassert_not_null(fake_find(mac_user2));

	zassert_ok(switchdev_route_remove(sw, index));
	zassert_is_null(fake_find(mac_user));
	zassert_equal(switchdev_route_remove(sw, index), -ENOENT);
	zassert_equal(switchdev_route_get(sw, index, &route), -ENOENT);
	zassert_equal(switchdev_route_get(sw, CONFIG_NET_SWITCHDEV_MAX_ROUTES, &route), -EINVAL);

	zassert_ok(switchdev_route_clear(sw));
	zassert_is_null(fake_find(mac_user2));
	/* The routes of the interfaces stay */
	zassert_not_null(fake_find(mac_bridge));
}

ZTEST(switchdev, test_route_table_full)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	uint8_t mac[NET_ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x01, 0x00};
	int added = 0;
	int ret;

	do {
		mac[5] = added;
		ret = switchdev_route_add(sw, mac, 0, false, NULL);
		if (ret == 0) {
			added++;
		}
	} while (ret == 0 && added < CONFIG_NET_SWITCHDEV_MAX_ROUTES);

	zassert_true(added > 0);
	zassert_equal(ret, -ENOMEM);
}

ZTEST(switchdev, test_transmit)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct net_if *ifaces[] = {
		switchdev_port_get_iface(sw, 0),
		switchdev_port_get_iface(sw, 1),
		switchdev_port_get_iface(sw, 2),
		switchdev_bridge_get_iface(sw),
	};
	/* A port sends on its port, the bridge on the ports it groups */
	const uint32_t expected[] = {BIT(0), BIT(1), BIT(2), BIT(1) | BIT(2)};

	ARRAY_FOR_EACH(ifaces, i) {
		const struct device *dev = net_if_get_device(ifaces[i]);
		const struct ethernet_driver_api *api = dev->api;
		struct net_pkt *pkt = net_pkt_alloc_with_buffer(ifaces[i], FRAME_LEN,
								NET_AF_UNSPEC, 0, K_NO_WAIT);

		zassert_not_null(pkt);
		fake.last_xmit_portmap = 0xdead;
		zassert_ok(api->send(dev, pkt));
		zassert_equal(fake.last_xmit_portmap, expected[i], "iface %zu", i);
		net_pkt_unref(pkt);
	}
}

ZTEST(switchdev, test_receive_demux)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);

	for (int port = 0; port < 3; port++) {
		set_link(port, true);
	}
	k_msleep(SETTLE_MS);

	/* A standalone port gives the frame to its interface */
	zassert_ok(recv_frame(0, mac_port[0]));
	zassert_ok(k_sem_take(&rx_sem, K_MSEC(SETTLE_MS)));
	zassert_equal(rx_iface, switchdev_port_get_iface(sw, 0));

	/* The ports of the bridge give it to the bridge interface */
	zassert_ok(recv_frame(1, mac_bridge));
	zassert_ok(k_sem_take(&rx_sem, K_MSEC(SETTLE_MS)));
	zassert_equal(rx_iface, switchdev_bridge_get_iface(sw));

	zassert_ok(recv_frame(2, mac_bridge));
	zassert_ok(k_sem_take(&rx_sem, K_MSEC(SETTLE_MS)));
	zassert_equal(rx_iface, switchdev_bridge_get_iface(sw));

	/* No interface on port 3 and on invalid ports */
	zassert_equal(recv_frame(3, mac_bridge), -ENODEV);
	zassert_equal(recv_frame(-1, mac_bridge), -ENODEV);
	zassert_equal(recv_frame(SWITCHDEV_PORT_MAX_COUNT, mac_bridge), -ENODEV);
}

ZTEST(switchdev, test_carrier)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct net_if *port0 = switchdev_port_get_iface(sw, 0);
	struct net_if *port1 = switchdev_port_get_iface(sw, 1);
	struct net_if *bridge = switchdev_bridge_get_iface(sw);

	zassert_false(net_if_is_carrier_ok(port0));
	zassert_false(net_if_is_carrier_ok(bridge));

	set_link(0, true);
	k_msleep(SETTLE_MS);
	zassert_true(net_if_is_carrier_ok(port0));
	/* Port 0 is not in the bridge */
	zassert_false(net_if_is_carrier_ok(bridge));

	set_link(2, true);
	k_msleep(SETTLE_MS);
	zassert_true(net_if_is_carrier_ok(bridge));
	zassert_false(net_if_is_carrier_ok(port1));

	/* The bridge follows its ports */
	set_link(1, true);
	set_link(2, false);
	k_msleep(SETTLE_MS);
	zassert_true(net_if_is_carrier_ok(bridge));
	zassert_true(net_if_is_carrier_ok(port1));

	set_link(1, false);
	k_msleep(SETTLE_MS);
	zassert_false(net_if_is_carrier_ok(bridge));
	zassert_true(net_if_is_carrier_ok(port0));
}

ZTEST(switchdev, test_set_mac_address)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct net_if *port1 = switchdev_port_get_iface(sw, 1);
	const struct device *dev = net_if_get_device(port1);
	const struct ethernet_driver_api *api = dev->api;
	struct ethernet_config cfg = {0};

	memcpy(cfg.mac_address.addr, mac_user, NET_ETH_ADDR_LEN);
	fake.mac_set_port = -1;
	zassert_ok(api->set_config(dev, port1, ETHERNET_CONFIG_TYPE_MAC_ADDRESS, &cfg));

	zassert_equal(fake.mac_set_port, 1);
	zassert_mem_equal(net_if_get_link_addr(port1)->addr, mac_user, NET_ETH_ADDR_LEN);
	zassert_not_null(fake_find(mac_user));
	zassert_is_null(fake_find(mac_port[1]));

	/* Back to the initial address */
	memcpy(cfg.mac_address.addr, mac_port[1], NET_ETH_ADDR_LEN);
	zassert_ok(api->set_config(dev, port1, ETHERNET_CONFIG_TYPE_MAC_ADDRESS, &cfg));
	zassert_not_null(fake_find(mac_port[1]));
	zassert_is_null(fake_find(mac_user));
}

ZTEST(switchdev, test_multicast_filter)
{
	const struct device *sw = DEVICE_DT_GET(SW_NODE);
	struct net_if *bridge = switchdev_bridge_get_iface(sw);
	const struct device *dev = net_if_get_device(bridge);
	const struct ethernet_driver_api *api = dev->api;
	struct ethernet_config cfg = {
		.filter = {
			.set = true,
			.type = ETHERNET_FILTER_TYPE_DST_MAC_ADDRESS,
			.mac_address = {{0x01, 0x00, 0x5e, 0x00, 0x00, 0x01}},
		},
	};
	struct fake_route *r;

	/* A joined group is forwarded everywhere and received by the host */
	zassert_ok(api->set_config(dev, bridge, ETHERNET_CONFIG_TYPE_FILTER, &cfg));
	r = fake_find(cfg.filter.mac_address.addr);
	zassert_not_null(r);
	zassert_true(r->receive);
	zassert_equal(r->portmap, BIT(0) | BIT(1) | BIT(2));

	/* Joined by two interfaces, it stays until both left */
	zassert_ok(api->set_config(dev, bridge, ETHERNET_CONFIG_TYPE_FILTER, &cfg));
	cfg.filter.set = false;
	zassert_ok(api->set_config(dev, bridge, ETHERNET_CONFIG_TYPE_FILTER, &cfg));
	zassert_not_null(fake_find(cfg.filter.mac_address.addr));
	zassert_ok(api->set_config(dev, bridge, ETHERNET_CONFIG_TYPE_FILTER, &cfg));
	zassert_is_null(fake_find(cfg.filter.mac_address.addr));
}
