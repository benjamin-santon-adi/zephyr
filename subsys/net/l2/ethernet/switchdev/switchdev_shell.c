/*
 * Copyright (c) 2026 Analog Devices, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/switchdev.h>
#include <zephyr/shell/shell.h>

/* The switchdev named by the optional last argument, the first one by default */
static const struct device *shell_switchdev(const struct shell *sh, size_t argc, char **argv,
					    size_t name_idx)
{
	const struct device *dev = NULL;

	STRUCT_SECTION_FOREACH(switchdev_ctx, ctx) {
		if (argc > name_idx) {
			if (strcmp(ctx->dev->name, argv[name_idx]) == 0) {
				dev = ctx->dev;
			}
		} else if (dev == NULL) {
			dev = ctx->dev;
		}
	}

	if (dev == NULL) {
		shell_error(sh, "No such switchdev");
	}

	return dev;
}

static int cmd_route_add(const struct shell *sh, size_t argc, char **argv)
{
	const struct device *dev = shell_switchdev(sh, argc, argv, 4);
	uint8_t mac[NET_ETH_ADDR_LEN];
	uint32_t index;
	int ret;

	if (dev == NULL) {
		return -ENODEV;
	}

	if (net_bytes_from_str(mac, sizeof(mac), argv[1]) < 0) {
		shell_error(sh, "Invalid MAC address %s", argv[1]);
		return -EINVAL;
	}

	ret = switchdev_route_add(dev, mac, strtoul(argv[2], NULL, 16),
				  strtoul(argv[3], NULL, 10) != 0, &index);
	if (ret < 0) {
		shell_error(sh, "Route not added (%d)", ret);
		return ret;
	}

	shell_print(sh, "Route %u added", index);
	return 0;
}

static int cmd_route_del(const struct shell *sh, size_t argc, char **argv)
{
	const struct device *dev = shell_switchdev(sh, argc, argv, 2);
	int ret;

	if (dev == NULL) {
		return -ENODEV;
	}

	ret = switchdev_route_remove(dev, strtoul(argv[1], NULL, 10));
	if (ret < 0) {
		shell_error(sh, "Route not removed (%d)", ret);
	}

	return ret;
}

static int cmd_route_clear(const struct shell *sh, size_t argc, char **argv)
{
	const struct device *dev = shell_switchdev(sh, argc, argv, 1);

	return dev != NULL ? switchdev_route_clear(dev) : -ENODEV;
}

static int cmd_route_list(const struct shell *sh, size_t argc, char **argv)
{
	const struct device *dev = shell_switchdev(sh, argc, argv, 1);
	struct switchdev_route route;
	int ret;

	if (dev == NULL) {
		return -ENODEV;
	}

	for (uint32_t i = 0; ; i++) {
		ret = switchdev_route_get(dev, i, &route);
		if (ret == -EINVAL) {
			break;
		}
		if (ret == 0) {
			shell_print(sh, "%2u: %02x:%02x:%02x:%02x:%02x:%02x portmap 0x%x receive %d%s",
				    i, route.mac[0], route.mac[1], route.mac[2], route.mac[3],
				    route.mac[4], route.mac[5], route.portmap, route.receive,
				    route.internal ? " (switchdev)" : "");
		}
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_switchdev,
	SHELL_CMD_ARG(route-add, NULL,
		      "<mac aa:bb:cc:dd:ee:ff> <portmap hex, bit n is port n> <receive 0|1> "
		      "[switchdev]", cmd_route_add, 4, 1),
	SHELL_CMD_ARG(route-del, NULL, "<index> [switchdev]", cmd_route_del, 2, 1),
	SHELL_CMD_ARG(route-list, NULL, "[switchdev]", cmd_route_list, 1, 1),
	SHELL_CMD_ARG(route-clear, NULL, "Remove the routes added by the user [switchdev]",
		      cmd_route_clear, 1, 1),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(switchdev, &sub_switchdev, "Switchdev commands", NULL);
