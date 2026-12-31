#include "netlink.h"
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>

struct nl_req {
    struct nlmsghdr nlh;
    struct rtmsg    rtm;
    char            buf[256];
};

static void add_attr(struct nlmsghdr *nlh, int maxlen, int type, const void *data, int alen) {
    int len = RTA_LENGTH(alen);
    if (NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(len) > (unsigned int)maxlen) return;
    struct rtattr *rta = (struct rtattr *)(((char *)nlh) + NLMSG_ALIGN(nlh->nlmsg_len));
    rta->rta_type = (unsigned short)type;
    rta->rta_len = (unsigned short)len;
    memcpy(RTA_DATA(rta), data, (size_t)alen);
    nlh->nlmsg_len = NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(len);
}

static bool nl_route_cmd(uint16_t type, uint16_t flags, uint32_t dst, uint32_t gw, uint32_t metric) {
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    if (fd < 0) return false;

    struct nl_req req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len   = NLMSG_LENGTH(sizeof(struct rtmsg));
    req.nlh.nlmsg_type  = type;
    req.nlh.nlmsg_flags = NLM_F_REQUEST | flags;
    req.nlh.nlmsg_seq   = 1;

    req.rtm.rtm_family   = AF_INET;
    req.rtm.rtm_dst_len  = 32;
    req.rtm.rtm_table    = OLSRS_ROUTE_TABLE;
    req.rtm.rtm_protocol = RTPROT_BOOT;
    req.rtm.rtm_scope    = RT_SCOPE_UNIVERSE;
    req.rtm.rtm_type     = RTN_UNICAST;

    add_attr(&req.nlh, sizeof(req), RTA_DST, &dst, sizeof(dst));
    if (type == RTM_NEWROUTE) {
        if (gw != 0 && gw != dst) add_attr(&req.nlh, sizeof(req), RTA_GATEWAY, &gw, sizeof(gw));
        add_attr(&req.nlh, sizeof(req), RTA_PRIORITY, &metric, sizeof(metric));
    }

    ssize_t ok = send(fd, &req, req.nlh.nlmsg_len, 0);
    close(fd);
    return (ok > 0);
}

bool netlink_set_host_route(uint32_t dest_ip, uint32_t next_hop_ip, uint32_t metric) {
    return nl_route_cmd(RTM_NEWROUTE, NLM_F_CREATE | NLM_F_REPLACE, dest_ip, next_hop_ip, metric);
}

bool netlink_del_host_route(uint32_t dest_ip) {
    return nl_route_cmd(RTM_DELROUTE, 0, dest_ip, 0, 0);
}
