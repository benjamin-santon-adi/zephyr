/** @file
 * @brief Switchdev public header file
 *
 * A switchdev is an Ethernet switch controlled by the host. It forwards the
 * frames between its ports in hardware. The host sees one network interface
 * per port and, optionally, one bridge interface that groups several ports
 * under a single MAC and IP configuration without any software forwarding.
 * The host can add static routes that send the frames of a destination MAC
 * address to chosen ports and/or to the host.
 */

/*
 * Copyright (c) 2026 Analog Devices, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZEPHYR_INCLUDE_NET_SWITCHDEV_H_
#define ZEPHYR_INCLUDE_NET_SWITCHDEV_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Switchdev API
 * @defgroup switchdev Switchdev API
 * @since 4.5
 * @version 0.1.0
 * @ingroup networking
 * @{
 */

/** Maximum number of ports of a switchdev */
#define SWITCHDEV_PORT_MAX_COUNT CONFIG_NET_SWITCHDEV_PORT_MAX_COUNT

/** Port bitmap bit of port @p n, the port index is the devicetree reg of the port */
#define SWITCHDEV_PORT(n) BIT(n)

/** Port index of the bridge interface, it is not a physical port */
#define SWITCHDEV_HOST_PORT (-1)

/** A static route */
struct switchdev_route {
	/** Destination MAC address, exact match */
	uint8_t mac[NET_ETH_ADDR_LEN];
	/** Ports the frame is forwarded to by the hardware, bit n is port n */
	uint32_t portmap;
	/** The frame is also delivered to the host */
	bool receive;
};

/**
 * @brief Switchdev driver API
 *
 * Implemented by the switch driver. The switch is driven as an Ethernet device: @c eth is the
 * Ethernet driver API, called with the switchdev device and the @c iface of the port, or of
 * the bridge, concerned. The driver finds the ports of an interface with
 * switchdev_iface_portmap() and switchdev_iface_port(). The callbacks are optional but @c send.
 *
 * A port is the port index of the devicetree reg.
 */
struct switchdev_driver_api {
	/**
	 * Ethernet API of the switch, it must be the first member.
	 *
	 * - @c send sends the frame on the ports of the interface of the packet
	 *   (net_pkt_iface()): its port, or the ports the bridge interface groups.
	 * - @c start is called when an interface comes up, the driver sets its carrier from the
	 *   link of its port with net_eth_carrier_set(), and then on every link change. The
	 *   carrier of the bridge interface follows the ports it groups.
	 * - @c get_capabilities adds the link speeds of the interface.
	 * - @c set_config is called with ETHERNET_CONFIG_TYPE_MAC_ADDRESS, also at init, before the
	 *   core uses the address, and for the types the core does not handle, such as the
	 *   multicast groups ETHERNET_CONFIG_TYPE_FILTER. The driver creates the routes of the
	 *   host: the MAC address of a host interface, see switchdev_iface_is_host(), the groups and
	 *   the broadcast address, with no route of its own for the ports grouped by a bridge.
	 * - The other callbacks are given the interface they are called for.
	 */
	struct ethernet_driver_api eth;

	/**
	 * @brief Program a static route
	 *
	 * The frames to @p mac must be forwarded to @p portmap by the hardware and, if
	 * @p receive is set, be given to the host, as any received frame, see switchdev_rx_iface().
	 */
	int (*route_add)(const struct device *dev, const uint8_t *mac, uint32_t portmap,
			 bool receive);

	/** Remove the static route of @p mac */
	int (*route_del)(const struct device *dev, const uint8_t *mac);

	/** Optional, the ports of @p ports are grouped by the bridge interface */
	int (*bridge_join)(const struct device *dev, uint32_t ports);
};

/** @cond INTERNAL_HIDDEN */

struct switchdev_route_slot {
	bool used;
	bool receive;
	uint32_t portmap;
	uint8_t mac[NET_ETH_ADDR_LEN];
};

/* A network interface of the switchdev: a port, or the bridge */
struct switchdev_if {
	struct net_if *iface;
	struct net_eth_mac_config mcfg;
	uint32_t portmap;    /* ports the interface sends on, bridge: the ports it groups */
	int8_t port;         /* port index or SWITCHDEV_HOST_PORT */
	bool set_default;
	bool mac_loaded;
	uint8_t mac[NET_ETH_ADDR_LEN];
};

/* One per switchdev, in an iterable section so the shell and the API find it by device */
struct switchdev_ctx {
	/* The switchdev device, the only one: the interfaces are all bound to it */
	const struct device *dev;
	/* Init function and API of the driver */
	int (*init)(const struct device *dev);
	const struct switchdev_driver_api *api;
	/* Ports described in the devicetree */
	uint32_t port_mask;
	struct k_mutex lock;
	struct switchdev_route_slot routes[CONFIG_NET_SWITCHDEV_MAX_ROUTES];
	/* Interfaces of the ports and of the bridge, in the order of the devicetree */
	struct switchdev_if ifs[SWITCHDEV_PORT_MAX_COUNT + 1];
	uint8_t if_count;
	struct net_if *port_iface[SWITCHDEV_PORT_MAX_COUNT];
	struct net_if *bridge_iface;
	/* Ports grouped by the bridge interface */
	uint32_t host_ports;
};

int switchdev_init(const struct device *dev);

extern const struct ethernet_driver_api switchdev_eth_api;

#define Z_SWITCHDEV_PORT_BIT(node_id)                                                              \
	COND_CODE_1(DT_NODE_HAS_PROP(node_id, ports), (0 |), (BIT(DT_REG_ADDR(node_id)) |))

#define Z_SWITCHDEV_BRIDGE_MEMBER(node_id, prop, idx)                                              \
	BIT(DT_REG_ADDR(DT_PHANDLE_BY_IDX(node_id, prop, idx)))

/* The interfaces are sorted by this suffix in the interface list: the bridge is the first one,
 * then the ports by their index (up to 9).
 */
#define Z_SWITCHDEV_SFX(node_id)                                                                   \
	COND_CODE_1(DT_NODE_HAS_PROP(node_id, ports), (br), (_CONCAT(p, DT_REG_ADDR(node_id))))

/* Network interface of a child, bound to the device of the switchdev */
#define Z_SWITCHDEV_CHILD_DEFINE(node_id, _dev_id, _mtu)                                           \
	COND_CODE_1(DT_NODE_HAS_PROP(node_id, ports), (),                                          \
		    (BUILD_ASSERT(DT_REG_ADDR(node_id) < SWITCHDEV_PORT_MAX_COUNT,                 \
				  "Port above CONFIG_NET_SWITCHDEV_PORT_MAX_COUNT");))             \
	Z_NET_DEVICE_IF_INIT_INSTANCE(_dev_id, Z_SWITCHDEV_SFX(node_id), ETHERNET_L2,              \
				      NET_L2_GET_CTX_TYPE(ETHERNET_L2), _mtu)

#define Z_SWITCHDEV_IF_ENTRY(node_id, _dev_id)                                                     \
	{                                                                                          \
		.iface = NET_IF_GET(_dev_id, Z_SWITCHDEV_SFX(node_id)),                            \
		.mcfg = NET_ETH_MAC_DT_CONFIG_INIT(node_id),                                       \
		.portmap = COND_CODE_1(DT_NODE_HAS_PROP(node_id, ports),                           \
			(DT_FOREACH_PROP_ELEM_SEP(node_id, ports, Z_SWITCHDEV_BRIDGE_MEMBER, (|))),\
			(BIT(DT_REG_ADDR(node_id)))),                                              \
		.port = COND_CODE_1(DT_NODE_HAS_PROP(node_id, ports), (SWITCHDEV_HOST_PORT),     \
				    (DT_REG_ADDR(node_id))),                                       \
		.set_default = DT_PROP_OR(node_id, set_default, false),                            \
	},

/** @endcond */

/**
 * @brief Define a switchdev driver instance
 *
 * Defines the device of the devicetree node, as DEVICE_DT_INST_DEFINE() does, and creates from
 * the children of the node one network interface per port and, if a child has a @c ports
 * property, the bridge interface. All the interfaces are bound to this one device, whose
 * @p init_fn is called by the switchdev init. The node must include @c switchdev.yaml.
 * The bridge interface is the first one of the switchdev, then the ports by index (0 to 9).
 *
 * @param inst Driver instance number
 * @param init_fn Init function of the switchdev device
 * @param data Pointer to the data of the device
 * @param config Pointer to the config of the device
 * @param dev_prio Init priority of the switchdev device
 * @param drv_api Pointer to the @ref switchdev_driver_api of the driver
 * @param mtu MTU of the interfaces
 */
#define SWITCHDEV_DT_INST_DEFINE(inst, init_fn, data, config, dev_prio, drv_api, mtu)              \
	BUILD_ASSERT(DT_INST_CHILD_NUM_STATUS_OKAY(inst) <= SWITCHDEV_PORT_MAX_COUNT + 1,          \
		     "Too many ports in the switchdev");                                           \
	DEVICE_DT_INST_DEFINE(inst, switchdev_init, NULL, data, config, POST_KERNEL, dev_prio,     \
			      &switchdev_eth_api);                                                 \
	DT_INST_FOREACH_CHILD_STATUS_OKAY_VARGS(inst, Z_SWITCHDEV_CHILD_DEFINE,                    \
						Z_DEVICE_DT_DEV_ID(DT_DRV_INST(inst)), mtu)        \
	static STRUCT_SECTION_ITERABLE(switchdev_ctx, switchdev_ctx_##inst) = {                    \
		.dev = DEVICE_DT_INST_GET(inst),                                                   \
		.init = init_fn,                                                                   \
		.api = drv_api,                                                                    \
		.lock = Z_MUTEX_INITIALIZER(switchdev_ctx_##inst.lock),                            \
		.port_mask = (DT_INST_FOREACH_CHILD_STATUS_OKAY(inst, Z_SWITCHDEV_PORT_BIT) 0),    \
		.ifs = {DT_INST_FOREACH_CHILD_STATUS_OKAY_VARGS(                                   \
			inst, Z_SWITCHDEV_IF_ENTRY, Z_DEVICE_DT_DEV_ID(DT_DRV_INST(inst)))},       \
		.if_count = DT_INST_CHILD_NUM_STATUS_OKAY(inst),                                   \
	};

/**
 * @name Application API
 * @{
 */

/**
 * @brief Add a static route
 *
 * The frames to @p mac are forwarded by the hardware to @p portmap and, if @p receive
 * is set, also received by the host on the interface of their ingress port, or on
 * the bridge interface if the port is grouped by the bridge.
 *
 * @param dev Switchdev device
 * @param mac Destination MAC address, exact match
 * @param portmap Ports to forward to, bit n is port n, may be 0
 * @param receive Also deliver to the host
 * @param index Where to store the route index, may be NULL
 *
 * @retval 0 OK
 * @retval -EEXIST @p mac already has a route
 * @retval -EINVAL Unknown port in @p portmap or unknown device
 * @retval -ENOMEM Route table full
 * @retval <0 Error of the driver
 */
int switchdev_route_add(const struct device *dev, const uint8_t *mac, uint32_t portmap,
			bool receive, uint32_t *index);

/**
 * @brief Remove a static route
 *
 * @retval -ENOENT No such route
 */
int switchdev_route_remove(const struct device *dev, uint32_t index);

/** @brief Remove all the routes added with switchdev_route_add() */
int switchdev_route_clear(const struct device *dev);

/**
 * @brief Get a route
 *
 * @retval -ENOENT The slot is free
 * @retval -EINVAL @p index is out of range, the table ends there
 */
int switchdev_route_get(const struct device *dev, uint32_t index, struct switchdev_route *route);

/** @brief Network interface of a port, NULL if the port has none */
struct net_if *switchdev_port_get_iface(const struct device *dev, int port);

/** @brief Bridge network interface, NULL if there is none */
struct net_if *switchdev_bridge_get_iface(const struct device *dev);

/** @} */

/**
 * @name Driver API
 * @{
 */

/**
 * @brief Port of an interface of a switchdev
 *
 * @param iface Network interface
 *
 * @return Port index, SWITCHDEV_HOST_PORT for the bridge interface,
 *         -ENODEV if @p iface is not an interface of a switchdev
 */
int switchdev_iface_port(struct net_if *iface);

/**
 * @brief Ports an interface of a switchdev sends on
 *
 * @param iface Network interface
 *
 * @return Its port for a port interface, the ports it groups for the bridge interface,
 *         0 if @p iface is not an interface of a switchdev
 */
uint32_t switchdev_iface_portmap(struct net_if *iface);

/**
 * @brief Whether an interface of a switchdev is a host interface
 *
 * A host interface has an IP configuration: the bridge interface, and the port interfaces no
 * bridge groups. The driver creates the routes of its MAC address and multicast groups so the
 * host receives the frames, the ports grouped by a bridge have none.
 *
 * @param iface Network interface
 *
 * @return true for a host interface, false otherwise or if @p iface is not an interface of a
 *         switchdev
 */
bool switchdev_iface_is_host(struct net_if *iface);

/**
 * @brief Ports of a switchdev
 *
 * @param dev Switchdev device
 *
 * @return Port map of the ports described in the devicetree, bit n is port n, 0 if @p dev is not
 *         a switchdev
 */
uint32_t switchdev_port_mask(const struct device *dev);


/**
 * @brief Interface that receives the frames of a port
 *
 * A driver receives frames as any Ethernet driver does, with net_recv_data(), on this
 * interface: the bridge interface if the port is grouped by it, the interface of the port
 * otherwise.
 *
 * @param dev Switchdev device
 * @param port Ingress port
 *
 * @return Network interface, NULL if the port has none
 */
struct net_if *switchdev_rx_iface(const struct device *dev, int port);


/** @} */

/**
 * @}
 */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_NET_SWITCHDEV_H_ */
