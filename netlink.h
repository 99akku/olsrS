#ifndef OLSRS_NETLINK_H
#define OLSRS_NETLINK_H

#include <stdint.h>
#include <stdbool.h>

#define OLSRS_ROUTE_TABLE   100

bool netlink_set_host_route(uint32_t dest_ip, uint32_t next_hop_ip, uint32_t metric);
bool netlink_del_host_route(uint32_t dest_ip);

#endif /* OLSRS_NETLINK_H */
