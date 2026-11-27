# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_include_directories(. .. ${ZEPHYR_BASE}/subsys/net/ip)

zephyr_library_sources(switchdev.c)
zephyr_library_sources_ifdef(CONFIG_NET_SWITCHDEV_SHELL switchdev_shell.c)

zephyr_linker_sources(DATA_SECTIONS switchdev.ld)
zephyr_iterable_section(NAME switchdev_ctx GROUP DATA_REGION ${XIP_ALIGN_WITH_INPUT})
