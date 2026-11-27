/*
 * Copyright (c) 2026 Analog Devices, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(net_switchdev, CONFIG_NET_SWITCHDEV_LOG_LEVEL);

#include <errno.h>
#include <string.h>
#include <zephyr/init.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/ethernet_mgmt.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/net/switchdev.h>
#include <zephyr/random/random.h>

#if defined(CONFIG_NET_INTERFACE_NAME_LEN)
#define INTERFACE_NAME_LEN CONFIG_NET_INTERFACE_NAME_LEN
#else
#define INTERFACE_NAME_LEN 10
#endif

static const uint8_t mac_broadcast[NET_ETH_ADDR_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static inline const struct switchdev_driver_api *sw_api(const struct switchdev_ctx *ctx)
{
	return ctx->api;
}

static struct switchdev_ctx *switchdev_ctx_get(const struct device *dev)
{
	STRUCT_SECTION_FOREACH(switchdev_ctx, ctx) {
		if (ctx->dev == dev) {
			return ctx;
		}
	}

	return NULL;
}

/* ------------------------------------------------------------------------- */
/* Static routes                                                             */
/* ------------------------------------------------------------------------- */

/* Returns the slot index or a negative errno. An internal route is shared by
 * the interfaces needing it (joined multicast group), the driver route is
 * removed with the last user.
 */
static int route_add(struct switchdev_ctx *ctx, const uint8_t *mac, uint32_t portmap, bool receive,
		     bool internal)
{
	int free_slot = -1;
	int ret;

	if ((portmap & ~ctx->port_mask) != 0U) {
		return -EINVAL;
	}

	k_mutex_lock(&ctx->lock, K_FOREVER);

	ARRAY_FOR_EACH(ctx->routes, i) {
		struct switchdev_route_slot *r = &ctx->routes[i];

		if (!r->used) {
			if (free_slot < 0) {
				free_slot = i;
			}
			continue;
		}

		if (memcmp(r->mac, mac, NET_ETH_ADDR_LEN) != 0) {
			continue;
		}

		if (internal && r->internal && r->portmap == portmap && r->receive == receive) {
			r->refs++;
			ret = i;
		} else {
			ret = -EEXIST;
		}
		goto out;
	}

	if (free_slot < 0) {
		ret = -ENOMEM;
		goto out;
	}

	ret = sw_api(ctx)->route_add(ctx->dev, mac, portmap, receive);
	if (ret < 0) {
		LOG_ERR("%s: route add failed (%d)", ctx->dev->name, ret);
		goto out;
	}

	ctx->routes[free_slot] = (struct switchdev_route_slot){
		.used = true,
		.internal = internal,
		.receive = receive,
		.refs = 1,
		.portmap = portmap,
	};
	memcpy(ctx->routes[free_slot].mac, mac, NET_ETH_ADDR_LEN);
	ret = free_slot;

	LOG_DBG("%s: route %d %02x:%02x:%02x:%02x:%02x:%02x portmap 0x%x receive %d",
		ctx->dev->name, free_slot, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], portmap,
		receive);
out:
	k_mutex_unlock(&ctx->lock);
	return ret;
}

/* Called with the lock held */
static void route_del_slot(struct switchdev_ctx *ctx, int slot)
{
	struct switchdev_route_slot *r = &ctx->routes[slot];

	if (r->internal && r->refs > 1) {
		r->refs--;
		return;
	}

	if (sw_api(ctx)->route_del(ctx->dev, r->mac) < 0) {
		LOG_WRN("%s: route %d removal failed", ctx->dev->name, slot);
	}
	r->used = false;
}

static void route_del_internal(struct switchdev_ctx *ctx, const uint8_t *mac)
{
	k_mutex_lock(&ctx->lock, K_FOREVER);

	ARRAY_FOR_EACH(ctx->routes, i) {
		if (ctx->routes[i].used && ctx->routes[i].internal &&
		    memcmp(ctx->routes[i].mac, mac, NET_ETH_ADDR_LEN) == 0) {
			route_del_slot(ctx, i);
			break;
		}
	}

	k_mutex_unlock(&ctx->lock);
}

int switchdev_route_add(const struct device *dev, const uint8_t *mac, uint32_t portmap,
			bool receive, uint32_t *index)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	int ret;

	if (ctx == NULL || mac == NULL) {
		return -EINVAL;
	}

	ret = route_add(ctx, mac, portmap, receive, false);
	if (ret < 0) {
		return ret;
	}

	if (index != NULL) {
		*index = ret;
	}

	return 0;
}

int switchdev_route_remove(const struct device *dev, uint32_t index)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	int ret = 0;

	if (ctx == NULL || index >= ARRAY_SIZE(ctx->routes)) {
		return -EINVAL;
	}

	k_mutex_lock(&ctx->lock, K_FOREVER);
	if (!ctx->routes[index].used) {
		ret = -ENOENT;
	} else if (ctx->routes[index].internal) {
		ret = -EPERM;
	} else {
		route_del_slot(ctx, index);
	}
	k_mutex_unlock(&ctx->lock);

	return ret;
}

int switchdev_route_clear(const struct device *dev)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);

	if (ctx == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&ctx->lock, K_FOREVER);
	ARRAY_FOR_EACH(ctx->routes, i) {
		if (ctx->routes[i].used && !ctx->routes[i].internal) {
			route_del_slot(ctx, i);
		}
	}
	k_mutex_unlock(&ctx->lock);

	return 0;
}

int switchdev_route_get(const struct device *dev, uint32_t index, struct switchdev_route *route)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	int ret = 0;

	if (ctx == NULL || route == NULL || index >= ARRAY_SIZE(ctx->routes)) {
		return -EINVAL;
	}

	k_mutex_lock(&ctx->lock, K_FOREVER);
	if (!ctx->routes[index].used) {
		ret = -ENOENT;
	} else {
		memcpy(route->mac, ctx->routes[index].mac, sizeof(route->mac));
		route->portmap = ctx->routes[index].portmap;
		route->receive = ctx->routes[index].receive;
		route->internal = ctx->routes[index].internal;
	}
	k_mutex_unlock(&ctx->lock);

	return ret;
}

struct net_if *switchdev_port_get_iface(const struct device *dev, int port)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);

	if (ctx == NULL || port < 0 || port >= SWITCHDEV_PORT_MAX_COUNT) {
		return NULL;
	}

	return ctx->port_iface[port];
}

struct net_if *switchdev_bridge_get_iface(const struct device *dev)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);

	return ctx != NULL ? ctx->bridge_iface : NULL;
}

/* ------------------------------------------------------------------------- */
/* Receive and carrier                                                       */
/* ------------------------------------------------------------------------- */

struct net_if *switchdev_rx_iface(const struct device *dev, int port)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);

	if (ctx == NULL || port < 0 || port >= SWITCHDEV_PORT_MAX_COUNT) {
		return NULL;
	}

	/* The bridge interface takes the host frames of the ports it groups */
	if (ctx->bridge_iface != NULL && (ctx->bridge_ports & BIT(port)) != 0U) {
		return ctx->bridge_iface;
	}

	return ctx->port_iface[port];
}

/* The bridge has a carrier while one of its ports has */
static void bridge_carrier_update(struct switchdev_ctx *ctx)
{
	bool up = false;

	if (ctx->bridge_iface == NULL) {
		return;
	}

	ARRAY_FOR_EACH(ctx->port_iface, port) {
		if ((ctx->bridge_ports & BIT(port)) != 0U && ctx->port_iface[port] != NULL &&
		    net_if_is_carrier_ok(ctx->port_iface[port])) {
			up = true;
		}
	}

	net_eth_carrier_set(ctx->bridge_iface, up);
}

/* The drivers set the carrier of the port interfaces as any Ethernet driver does */
static void carrier_event_handler(uint64_t mgmt_event, struct net_if *iface, void *info,
				  size_t info_length, void *user_data)
{
	ARG_UNUSED(mgmt_event);
	ARG_UNUSED(info);
	ARG_UNUSED(info_length);
	ARG_UNUSED(user_data);

	STRUCT_SECTION_FOREACH(switchdev_ctx, ctx) {
		ARRAY_FOR_EACH(ctx->port_iface, port) {
			if (ctx->port_iface[port] == iface) {
				bridge_carrier_update(ctx);
				return;
			}
		}
	}
}

NET_MGMT_REGISTER_EVENT_HANDLER(switchdev_carrier_events,
				NET_EVENT_ETHERNET_CARRIER_ON | NET_EVENT_ETHERNET_CARRIER_OFF,
				carrier_event_handler, NULL);

/* ------------------------------------------------------------------------- */
/* Network interfaces                                                        */
/* ------------------------------------------------------------------------- */

/* Ethernet API of the switch driver */
static inline const struct ethernet_driver_api *sw_eth(const struct switchdev_ctx *ctx)
{
	return &sw_api(ctx)->eth;
}

static struct switchdev_if *ctx_if_get(struct switchdev_ctx *ctx, struct net_if *iface)
{
	if (ctx == NULL) {
		return NULL;
	}

	for (int i = 0; i < ctx->if_count; i++) {
		if (ctx->ifs[i].iface == iface) {
			return &ctx->ifs[i];
		}
	}

	return NULL;
}

/* A port grouped by the bridge has no IP and receives nothing by itself: its host frames are
 * received on the bridge interface, so its MAC address needs no host route.
 */
static bool if_grouped(const struct switchdev_ctx *ctx, const struct switchdev_if *sw)
{
	if (sw->port == SWITCHDEV_BRIDGE_PORT) {
		return false;
	}

	for (int i = 0; i < ctx->if_count; i++) {
		if (ctx->ifs[i].port == SWITCHDEV_BRIDGE_PORT &&
		    (ctx->ifs[i].portmap & BIT(sw->port)) != 0U) {
			return true;
		}
	}

	return false;
}

/* The interface of a switchdev, NULL if iface is not one */
static struct switchdev_if *iface_get(struct net_if *iface)
{
	return ctx_if_get(switchdev_ctx_get(net_if_get_device(iface)), iface);
}

int switchdev_iface_port(struct net_if *iface)
{
	struct switchdev_if *sw = iface_get(iface);

	return sw != NULL ? sw->port : -ENODEV;
}

uint32_t switchdev_iface_portmap(struct net_if *iface)
{
	struct switchdev_if *sw = iface_get(iface);

	return sw != NULL ? sw->portmap : 0U;
}

static int switchdev_if_send(const struct device *dev, struct net_pkt *pkt)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	const struct ethernet_driver_api *eth = sw_eth(ctx);

	if (eth->send == NULL) {
		return -ENOTSUP;
	}

	/* The driver sends on the ports of net_pkt_iface(pkt), the frame is not forwarded in
	 * software.
	 */
	return eth->send(dev, pkt);
}

static enum ethernet_hw_caps switchdev_if_get_capabilities(const struct device *dev,
							   struct net_if *iface)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));
	enum ethernet_hw_caps caps = ETHERNET_HW_FILTERING | ETHERNET_HW_PORT_FORWARDING;

	if (eth->get_capabilities != NULL) {
		caps |= eth->get_capabilities(dev, iface);
	}

	return caps;
}

/* The driver follows the MAC address of the interfaces, ignored if it does not need it */
static void driver_set_mac(struct switchdev_ctx *ctx, struct net_if *iface, const uint8_t *mac)
{
	const struct ethernet_driver_api *eth = sw_eth(ctx);
	struct ethernet_config config = {0};
	int ret;

	if (eth->set_config == NULL) {
		return;
	}

	memcpy(config.mac_address.addr, mac, NET_ETH_ADDR_LEN);
	ret = eth->set_config(ctx->dev, iface, ETHERNET_CONFIG_TYPE_MAC_ADDRESS, &config);
	if (ret < 0 && ret != -ENOTSUP) {
		LOG_WRN("%s: MAC address not set (%d)", ctx->dev->name, ret);
	}
}

static int switchdev_if_set_config(const struct device *dev, struct net_if *iface,
				   enum ethernet_config_type type,
				   const struct ethernet_config *config)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	struct switchdev_if *sw = ctx_if_get(ctx, iface);
	const struct ethernet_driver_api *eth;
	int ret;

	if (sw == NULL) {
		return -EINVAL;
	}

	eth = sw_eth(ctx);

	switch (type) {
	case ETHERNET_CONFIG_TYPE_MAC_ADDRESS:
		/* Install the new address first, the old one stays if it fails */
		if (!if_grouped(ctx, sw)) {
			ret = route_add(ctx, config->mac_address.addr, 0, true, true);
			if (ret < 0) {
				return ret;
			}
			route_del_internal(ctx, sw->mac);
		}

		driver_set_mac(ctx, iface, config->mac_address.addr);

		memcpy(sw->mac, config->mac_address.addr, sizeof(sw->mac));
		return net_if_set_link_addr(iface, sw->mac, sizeof(sw->mac), NET_LINK_ETHERNET);

	case ETHERNET_CONFIG_TYPE_FILTER:
		/* Multicast group of the IP stack: forwarded to all ports, received by the host */
		if (config->filter.set) {
			ret = route_add(ctx, config->filter.mac_address.addr, ctx->port_mask, true,
					true);
			return ret < 0 ? ret : 0;
		}
		route_del_internal(ctx, config->filter.mac_address.addr);
		return 0;

	default:
		return eth->set_config != NULL ? eth->set_config(dev, iface, type, config)
					       : -ENOTSUP;
	}
}

static int switchdev_if_start(const struct device *dev, struct net_if *iface)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));

	return eth->start != NULL ? eth->start(dev, iface) : 0;
}

static int switchdev_if_stop(const struct device *dev, struct net_if *iface)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));

	return eth->stop != NULL ? eth->stop(dev, iface) : 0;
}

static int switchdev_if_get_config(const struct device *dev, struct net_if *iface,
				   enum ethernet_config_type type, struct ethernet_config *config)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));

	return eth->get_config != NULL ? eth->get_config(dev, iface, type, config) : -ENOTSUP;
}

static const struct device *switchdev_if_get_phy(const struct device *dev, struct net_if *iface)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));

	return eth->get_phy != NULL ? eth->get_phy(dev, iface) : NULL;
}

#if defined(CONFIG_NET_STATISTICS_ETHERNET)
static struct net_stats_eth *switchdev_if_get_stats(const struct device *dev, struct net_if *iface)
{
	const struct ethernet_driver_api *eth = sw_eth(switchdev_ctx_get(dev));

	return eth->get_stats != NULL ? eth->get_stats(dev, iface) : NULL;
}
#endif

/* The switchdev may be initialized before or after its interfaces, depending on the priorities */
static void if_mac_load(struct switchdev_if *sw)
{
	if (sw->mac_loaded) {
		return;
	}

	if (net_eth_mac_load(&sw->mcfg, sw->mac) < 0) {
		/* Nothing configured: random locally administered unicast address */
		sys_rand_get(sw->mac, sizeof(sw->mac));
		sw->mac[0] &= ~0x01;
		sw->mac[0] |= 0x02;
	}

	sw->mac_loaded = true;
}

/* The host frames of the ports grouped by the bridge are received on the bridge interface, so IP
 * is disabled on their interfaces. Called after each interface init, as the bridge and the ports
 * can be initialized in any order, always before the interfaces are up.
 */
static void bridge_ports_disable_ip(struct switchdev_ctx *ctx)
{
	if (ctx->bridge_iface == NULL) {
		return;
	}

	ARRAY_FOR_EACH(ctx->port_iface, port) {
		struct net_if *iface = ctx->port_iface[port];

		if (iface == NULL || (ctx->bridge_ports & BIT(port)) == 0U) {
			continue;
		}

		net_if_flag_clear(iface, NET_IF_IPV4);
		net_if_flag_clear(iface, NET_IF_IPV6);
	}
}

static void switchdev_if_iface_init(struct net_if *iface)
{
	static unsigned int port_idx, bridge_idx;
	struct switchdev_ctx *ctx = switchdev_ctx_get(net_if_get_device(iface));
	struct switchdev_if *sw = ctx_if_get(ctx, iface);
	char name[INTERFACE_NAME_LEN];

	if (sw == NULL) {
		return;
	}

	if (IS_ENABLED(CONFIG_NET_INTERFACE_NAME)) {
		if (sw->port == SWITCHDEV_BRIDGE_PORT) {
			if (bridge_idx++ == 0U) {
				snprintk(name, sizeof(name), "host");
			} else {
				snprintk(name, sizeof(name), "host%u", bridge_idx - 1U);
			}
		} else {
			snprintk(name, sizeof(name), "swp%u", port_idx++);
		}
		net_if_set_name(iface, name);
	}

	if_mac_load(sw);
	net_if_set_link_addr(iface, sw->mac, sizeof(sw->mac), NET_LINK_ETHERNET);

	ethernet_init(iface);
	/* The carrier follows the link of the port(s) */
	net_if_carrier_off(iface);

	if (sw->port != SWITCHDEV_BRIDGE_PORT && sw->port >= SWITCHDEV_PORT_MAX_COUNT) {
		return;
	}

	if (sw->port == SWITCHDEV_BRIDGE_PORT) {
		ctx->bridge_iface = iface;
		ctx->bridge_ports = sw->portmap;
	} else {
		ctx->port_iface[sw->port] = iface;
	}

	bridge_ports_disable_ip(ctx);

	/* Ports that have a carrier already */
	bridge_carrier_update(ctx);
}

/* Device init: the driver first, then the routes and the MAC addresses of the interfaces */
int switchdev_init(const struct device *dev)
{
	struct switchdev_ctx *ctx = switchdev_ctx_get(dev);
	int ret;

	if (ctx == NULL) {
		return -ENODEV;
	}

	if (ctx->init != NULL) {
		ret = ctx->init(dev);
		if (ret < 0) {
			return ret;
		}
	}

	/* Forwarded to every port and received by the host */
	ret = route_add(ctx, mac_broadcast, ctx->port_mask, true, true);
	if (ret < 0) {
		LOG_ERR("%s: broadcast route failed (%d)", dev->name, ret);
		return ret;
	}

	for (int i = 0; i < ctx->if_count; i++) {
		struct switchdev_if *sw = &ctx->ifs[i];

		if (sw->port != SWITCHDEV_BRIDGE_PORT && sw->port >= SWITCHDEV_PORT_MAX_COUNT) {
			LOG_ERR("%s: port %d above CONFIG_NET_SWITCHDEV_PORT_MAX_COUNT", dev->name,
				sw->port);
			return -EINVAL;
		}

		if_mac_load(sw);

		/* The host receives the frames sent to the address of the interface */
		ret = if_grouped(ctx, sw) ? 0 : route_add(ctx, sw->mac, 0, true, true);
		if (ret < 0) {
			LOG_ERR("%s: host route of %s %d failed (%d)", dev->name,
				sw->port == SWITCHDEV_BRIDGE_PORT ? "bridge" : "port", sw->port,
				ret);
			return ret;
		}

		if (sw->port == SWITCHDEV_BRIDGE_PORT && sw_api(ctx)->bridge_join != NULL) {
			ret = sw_api(ctx)->bridge_join(dev, sw->portmap);
			if (ret < 0) {
				return ret;
			}
		}

		driver_set_mac(ctx, sw->iface, sw->mac);

		LOG_INF("%s: %s ready", dev->name,
			sw->port == SWITCHDEV_BRIDGE_PORT ? "bridge" : "port");
	}

	return 0;
}

DEVICE_API(ethernet, switchdev_eth_api) = {
	.iface_api.init = switchdev_if_iface_init,
	.start = switchdev_if_start,
	.stop = switchdev_if_stop,
	.get_capabilities = switchdev_if_get_capabilities,
	.set_config = switchdev_if_set_config,
	.get_config = switchdev_if_get_config,
	.get_phy = switchdev_if_get_phy,
#if defined(CONFIG_NET_STATISTICS_ETHERNET)
	.get_stats = switchdev_if_get_stats,
#endif
	.send = switchdev_if_send,
};

/* ------------------------------------------------------------------------- */
/* Start                                                                     */
/* ------------------------------------------------------------------------- */

/* Interfaces of devices initialized after the network stack are not started by it */
static int switchdev_post_init(void)
{
	STRUCT_SECTION_FOREACH(switchdev_ctx, ctx) {
		if (!device_is_ready(ctx->dev)) {
			continue;
		}

		for (int i = 0; i < ctx->if_count; i++) {
			struct switchdev_if *sw = &ctx->ifs[i];

			/* -EALREADY if the network stack already did it */
			(void)net_if_up(sw->iface);

			if (sw->set_default) {
				net_if_set_default(sw->iface);
			}
		}
	}

	return 0;
}

SYS_INIT(switchdev_post_init, POST_KERNEL, CONFIG_NET_SWITCHDEV_POST_INIT_PRIORITY);
