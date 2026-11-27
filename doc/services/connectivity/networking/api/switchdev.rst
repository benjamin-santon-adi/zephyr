.. _switchdev_interface:

Switchdev
#########

.. contents::
    :local:
    :depth: 2

Overview
********

A switchdev is an Ethernet switch controlled by the host. The switch forwards the frames between
its ports in hardware, the host never forwards frames between ports. Enable the support with
:kconfig:option:`CONFIG_NET_SWITCHDEV`.

A switch driver describes the switch with a single devicetree node that includes
``switchdev.yaml``. Each child node is a network interface:

* A child with a ``reg`` is the interface of a port. ``reg`` is the index of the port, bit
  ``reg`` of the port maps used by the API. Frames sent on the interface leave on this port only,
  and the host frames received on the port are given to the interface.
* A child with a ``ports`` property is the bridge interface, at most one per switchdev. It groups
  the listed ports under one MAC address and one IP configuration, like the interface of a Linux
  bridge. The host frames received on these ports are given to the bridge interface instead of the
  port interfaces. Frames sent on the bridge interface leave on all the ports it groups.

The switchdev bridge is not the :ref:`Ethernet bridge <ethernet_bridge_interface>`: it never
forwards frames in software, and it needs no promiscuous mode. The ports of a switchdev report
:c:enumerator:`ETHERNET_HW_PORT_FORWARDING` and not :c:enumerator:`ETHERNET_PROMISC_MODE`, so they
can't be added to an Ethernet bridge.

.. code-block:: devicetree

   switch {
           compatible = "vendor,switch";
           #address-cells = <1>;
           #size-cells = <0>;

           sw_p0: port@0 {
                   reg = <0>;
           };

           sw_p1: port@1 {
                   reg = <1>;
           };

           bridge {
                   ports = <&sw_p0 &sw_p1>;
                   set-default;
           };
   };

The MAC address of each interface comes from ``local-mac-address``, ``zephyr,random-mac-address``
or an NVMEM cell, as for any Ethernet device, and is random if none is given.

The carrier of a port interface follows the link of its port. The bridge interface has a carrier
while one of its ports has a link.

Static routes
*************

An application can steer the frames of a destination MAC address with
:c:func:`switchdev_route_add`. The frames are forwarded by the hardware to a port map and, with
``receive``, also given to the host: on the interface of the ingress port, or on the bridge
interface if the port is grouped by it. A route with an empty port map and no ``receive`` drops
the frames.

The switchdev adds routes for its own needs: the MAC address of each interface, the broadcast
address and the multicast groups joined by the IP stack. They are listed by
:c:func:`switchdev_route_get` and can't be removed. A MAC address has a single route.

With :kconfig:option:`CONFIG_NET_SWITCHDEV_SHELL`, the ``switchdev`` shell commands add, remove and
list routes:

.. code-block:: console

   uart:~$ switchdev route-add 02:00:00:00:00:50 5 1
   Route 6 added
   uart:~$ switchdev route-list
   uart:~$ switchdev route-del 6

Writing a driver
****************

The driver drives the switch as an Ethernet device. It calls :c:macro:`SWITCHDEV_DT_INST_DEFINE`
with a :c:struct:`switchdev_driver_api` as API, whose first member is the
:c:struct:`ethernet_driver_api` of the switch. The macro defines the device of the switch node and
creates the interfaces, which are initialized after the device. The Ethernet callbacks are called
with the switch device and the ``iface`` of the port, or of the bridge, concerned, and the driver
finds the ports of an interface with :c:func:`switchdev_iface_port` and
:c:func:`switchdev_iface_portmap`. The driver:

* Sends frames with ``eth.send``, on the ports of the interface of the packet
  (``net_pkt_iface()``): its port, or the ports it groups for the bridge interface.
* Reports the link speeds of an interface with ``eth.get_capabilities``, and follows the MAC
  address of an interface with ``eth.set_config`` and
  :c:enumerator:`ETHERNET_CONFIG_TYPE_MAC_ADDRESS`, which is also called at init. The switchdev
  handles the MAC address and the multicast filters itself, the other configuration types and
  ``eth.get_config``, ``eth.get_phy`` and ``eth.get_stats`` go to the driver.
* Programs and removes the routes with ``route_add`` and ``route_del``. The core checks that the
  port map holds ports of the switchdev and keeps the route table, the driver only programs
  the hardware.
* Receives the frames for the host as any Ethernet driver does, with
  ``net_pkt_rx_alloc_with_buffer()`` and ``net_recv_data()``, on the interface
  :c:func:`switchdev_rx_iface` gives for the ingress port: the bridge interface if it groups the
  port, the port interface otherwise.
* Sets the carrier of a port interface with ``net_eth_carrier_set()``, from ``eth.start`` and
  on every link change. The carrier of the bridge interface follows the carrier of the ports it
  groups.

The optional ``bridge_join`` callback tells the driver which ports the bridge interface groups.

API Reference
*************

.. doxygengroup:: switchdev
