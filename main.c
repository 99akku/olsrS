#define _GNU_SOURCE
#include "olsrs.h"
#include "routing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <syslog.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <arpa/inet.h>

static volatile bool running = true;
static struct neighbor_entry neighbors[MAX_NEIGHBORS];
static uint32_t local_node_id = 0;
static uint16_t local_seq_num = 0;
static uint32_t local_probe_counter = 1;

static void handle_signal(int sig) {
    (void)sig;
    running = false;
}

/* Nanosekunden-Zeitstempel für hochpräzise 10G/100G-Burst-Messung */
static uint64_t get_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* =========================================================================
 * SPEED-SCORE BERECHNUNG (Hoch = besser, nach oben offen)
 * ========================================================================= */
static float calculate_speed_score(struct neighbor_entry *nb) {
    if (nb->is_legacy_olsrd) {
        float reserve = nb->packet_reliability * LEGACY_MAX_SCORE;
        return (reserve > LEGACY_MAX_SCORE) ? LEGACY_MAX_SCORE : reserve;
    }

    float rel = nb->packet_reliability;
    return nb->measured_bw_mbps * (rel * rel);
}

static struct neighbor_entry *get_or_create_neighbor(uint32_t node_id, struct in_addr ip, bool is_legacy) {
    int free_slot = -1;

    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (neighbors[i].active && neighbors[i].node_id == node_id) {
            return &neighbors[i];
        }
        if (!neighbors[i].active && free_slot == -1) {
            free_slot = i;
        }
    }

    if (free_slot == -1) return NULL;

    struct neighbor_entry *nb = &neighbors[free_slot];
    memset(nb, 0, sizeof(*nb));
    nb->active = true;
    nb->node_id = node_id;
    nb->ip_addr = ip;
    nb->is_legacy_olsrd = is_legacy;
    nb->packet_reliability = 1.0f;
    nb->measured_bw_mbps = is_legacy ? 1.0f : 100.0f;
    nb->last_seen = time(NULL);
    nb->last_probe_sent = 0;

    char ip_str[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &ip, ip_str, sizeof(ip_str));
    syslog(LOG_INFO, "Neuer Nachbar: %s (%s)", ip_str, is_legacy ? "LEGACY Reserve" : "olsrS");
    return nb;
}

/* =========================================================================
 * 10-MINUTEN MINI-SPEEDTEST (Burst senden & auswerten)
 * ========================================================================= */
static void send_speed_probe_burst(int sock_fd, struct neighbor_entry *nb) {
    uint8_t buf[sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_pkt)];
    memset(buf, 0xAA, sizeof(buf));

    struct olsrs_pkt_header *hdr = (struct olsrs_pkt_header *)buf;
    struct olsrs_probe_pkt *prb = (struct olsrs_probe_pkt *)(buf + sizeof(struct olsrs_pkt_header));

    uint32_t pid = ++local_probe_counter;
    hdr->magic = htons(OLSRS_MAGIC);
    hdr->version = OLSRS_VERSION;
    hdr->msg_type = MSG_TYPE_PROBE;
    hdr->sender_id = local_node_id;
    hdr->payload_len = htons(sizeof(struct olsrs_probe_pkt));

    prb->probe_id = htonl(pid);
    prb->total_pkts = PROBE_BURST_COUNT;

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(OLSRS_PORT);
    dst.sin_addr = nb->ip_addr;

    for (uint8_t i = 0; i < PROBE_BURST_COUNT; i++) {
        hdr->seq_num = htons(i);
        prb->pkt_index = i;
        sendto(sock_fd, buf, sizeof(buf), 0, (struct sockaddr *)&dst, sizeof(dst));
    }
    nb->last_probe_sent = time(NULL);
}

static void send_probe_reply(int sock_fd, struct in_addr dst_ip, uint32_t probe_id, float mbps) {
    uint8_t buf[sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_reply)];
    struct olsrs_pkt_header *hdr = (struct olsrs_pkt_header *)buf;
    struct olsrs_probe_reply *rep = (struct olsrs_probe_reply *)(buf + sizeof(struct olsrs_pkt_header));

    hdr->magic = htons(OLSRS_MAGIC);
    hdr->version = OLSRS_VERSION;
    hdr->msg_type = MSG_TYPE_PROBE_REPLY;
    hdr->sender_id = local_node_id;
    hdr->seq_num = 0;
    hdr->payload_len = htons(sizeof(struct olsrs_probe_reply));

    rep->probe_id = htonl(probe_id);
    rep->measured_mbps = mbps;

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(OLSRS_PORT);
    dst.sin_addr = dst_ip;

    sendto(sock_fd, buf, sizeof(buf), 0, (struct sockaddr *)&dst, sizeof(dst));
}
/* =========================================================================
 * PAKET-EMPFANG (HELLO, TC, 10-Min-PROBE, PROBE_REPLY & Legacy olsrd v1)
 * ========================================================================= */
static void process_incoming_packet(int sock_fd) {
    uint8_t buf[2048];
    struct sockaddr_in src_addr;
    socklen_t addr_len = sizeof(src_addr);

    ssize_t len = recvfrom(sock_fd, buf, sizeof(buf), 0,
                           (struct sockaddr *)&src_addr, &addr_len);
    if (len < 4) return;
    if (src_addr.sin_addr.s_addr == local_node_id) return;

    struct olsrs_pkt_header *hdr = (struct olsrs_pkt_header *)buf;

    /* Fall 1: Modernes olsrS-Paket */
    if (ntohs(hdr->magic) == OLSRS_MAGIC && len >= (ssize_t)sizeof(struct olsrs_pkt_header)) {
        if (hdr->sender_id == local_node_id) return;

        if (hdr->msg_type == MSG_TYPE_TC) {
            size_t offset = sizeof(struct olsrs_pkt_header);
            while (offset + sizeof(struct olsrs_tc_link) <= (size_t)len) {
                struct olsrs_tc_link *link = (struct olsrs_tc_link *)(buf + offset);
                routing_update_link(hdr->sender_id, link->neighbor_id, link->speed_score);
                offset += sizeof(struct olsrs_tc_link);
            }
            return;
        }

        struct neighbor_entry *nb = get_or_create_neighbor(hdr->sender_id, src_addr.sin_addr, false);
        if (!nb) return;
        nb->last_seen = time(NULL);

        if (hdr->msg_type == MSG_TYPE_HELLO) {
            uint16_t seq = ntohs(hdr->seq_num);
            if (nb->pkts_expected > 0) {
                uint16_t diff = (uint16_t)(seq - nb->last_seq);
                nb->pkts_expected += (diff > 0) ? diff : 1;
            } else {
                nb->pkts_expected = 1;
            }
            nb->pkts_received++;
            nb->last_seq = seq;

            nb->packet_reliability = (float)nb->pkts_received / (float)nb->pkts_expected;
            if (nb->packet_reliability > 1.0f) nb->packet_reliability = 1.0f;
            nb->local_speed_score = calculate_speed_score(nb);

            size_t offset = sizeof(struct olsrs_pkt_header);
            while (offset + sizeof(struct olsrs_hello_neighbor) <= (size_t)len) {
                struct olsrs_hello_neighbor *entry = (struct olsrs_hello_neighbor *)(buf + offset);
                if (entry->neighbor_id == local_node_id) {
                    nb->remote_speed_score = entry->speed_score;
                }
                offset += sizeof(struct olsrs_hello_neighbor);
            }
        }
        else if (hdr->msg_type == MSG_TYPE_PROBE &&
                 len >= (ssize_t)(sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_pkt))) {
            struct olsrs_probe_pkt *prb = (struct olsrs_probe_pkt *)(buf + sizeof(struct olsrs_pkt_header));
            uint32_t pid = ntohl(prb->probe_id);
            uint64_t now_ns = get_monotonic_ns();

            if (prb->pkt_index == 0 || nb->rx_probe_id != pid) {
                nb->rx_probe_id = pid;
                nb->rx_probe_start_ns = now_ns;
                nb->rx_probe_bytes = (uint32_t)len;
                nb->rx_probe_count = 1;
            } else {
                nb->rx_probe_bytes += (uint32_t)len;
                nb->rx_probe_count++;

                if (nb->rx_probe_count >= prb->total_pkts && now_ns > nb->rx_probe_start_ns) {
                    double delta_sec = (double)(now_ns - nb->rx_probe_start_ns) / 1e9;
                    double bits = (double)(nb->rx_probe_bytes - (uint32_t)len) * 8.0;
                    float mbps = (float)((bits / delta_sec) / 1e6);
                    if (mbps < 0.1f) mbps = 0.1f;

                    send_probe_reply(sock_fd, src_addr.sin_addr, pid, mbps);
                }
            }
        }
        else if (hdr->msg_type == MSG_TYPE_PROBE_REPLY &&
                 len >= (ssize_t)(sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_reply))) {
            struct olsrs_probe_reply *rep = (struct olsrs_probe_reply *)(buf + sizeof(struct olsrs_pkt_header));
            if (nb->measured_bw_mbps <= 100.0f) {
                nb->measured_bw_mbps = rep->measured_mbps;
            } else {
                nb->measured_bw_mbps = (rep->measured_mbps * 0.7f) + (nb->measured_bw_mbps * 0.3f);
            }
            nb->local_speed_score = calculate_speed_score(nb);
        }
        return;
    }

    /* Fall 2: Klassisches RFC-3626 olsrd v1 Paket (Legacy Reserve) */
    uint16_t legacy_pkt_len = ntohs(*(uint16_t *)buf);
    if (legacy_pkt_len == (uint16_t)len && len >= 8) {
        struct neighbor_entry *nb = get_or_create_neighbor(src_addr.sin_addr.s_addr,
                                                           src_addr.sin_addr, true);
        if (!nb) return;
        nb->last_seen = time(NULL);
        nb->packet_reliability = 1.0f;
        nb->local_speed_score = calculate_speed_score(nb);
    }
}

static void send_hello_broadcast(int sock_fd) {
    uint8_t buf[1500];
    struct olsrs_pkt_header *hdr = (struct olsrs_pkt_header *)buf;

    hdr->magic = htons(OLSRS_MAGIC);
    hdr->version = OLSRS_VERSION;
    hdr->msg_type = MSG_TYPE_HELLO;
    hdr->sender_id = local_node_id;
    hdr->seq_num = htons(++local_seq_num);

    size_t offset = sizeof(struct olsrs_pkt_header);
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!neighbors[i].active) continue;
        if (offset + sizeof(struct olsrs_hello_neighbor) > sizeof(buf)) break;

        struct olsrs_hello_neighbor *entry = (struct olsrs_hello_neighbor *)(buf + offset);
        entry->neighbor_id = neighbors[i].node_id;
        entry->speed_score = neighbors[i].local_speed_score;
        offset += sizeof(struct olsrs_hello_neighbor);
    }

    hdr->payload_len = htons((uint16_t)(offset - sizeof(struct olsrs_pkt_header)));

    struct sockaddr_in bcast_addr;
    memset(&bcast_addr, 0, sizeof(bcast_addr));
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_port = htons(OLSRS_PORT);
    bcast_addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    sendto(sock_fd, buf, offset, 0, (struct sockaddr *)&bcast_addr, sizeof(bcast_addr));
}

/* Topology Control (TC) Broadcast: Teilt eigene Speed-Links dem gesamten Mesh mit */
static void send_tc_broadcast(int sock_fd) {
    uint8_t buf[1500];
    struct olsrs_pkt_header *hdr = (struct olsrs_pkt_header *)buf;

    hdr->magic = htons(OLSRS_MAGIC);
    hdr->version = OLSRS_VERSION;
    hdr->msg_type = MSG_TYPE_TC;
    hdr->sender_id = local_node_id;
    hdr->seq_num = htons(++local_seq_num);

    size_t offset = sizeof(struct olsrs_pkt_header);
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!neighbors[i].active || neighbors[i].local_speed_score <= 0.0f) continue;
        if (offset + sizeof(struct olsrs_tc_link) > sizeof(buf)) break;

        struct olsrs_tc_link *link = (struct olsrs_tc_link *)(buf + offset);
        link->neighbor_id = neighbors[i].node_id;
        link->speed_score = neighbors[i].local_speed_score;
        offset += sizeof(struct olsrs_tc_link);
    }

    if (offset == sizeof(struct olsrs_pkt_header)) return; /* Keine Nachbarn zu melden */

    hdr->payload_len = htons((uint16_t)(offset - sizeof(struct olsrs_pkt_header)));

    struct sockaddr_in bcast_addr;
    memset(&bcast_addr, 0, sizeof(bcast_addr));
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_port = htons(OLSRS_PORT);
    bcast_addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    sendto(sock_fd, buf, offset, 0, (struct sockaddr *)&bcast_addr, sizeof(bcast_addr));
}

static void run_periodic_tasks(int sock_fd) {
    time_t now = time(NULL);

    printf("\n=== olsrS Status (Offene Speed-Skala: hoch = besser) ===\n");
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!neighbors[i].active) continue;

        if (now - neighbors[i].last_seen > NEIGHBOR_TIMEOUT_SEC) {
            neighbors[i].active = false;
            continue;
        }

        if (!neighbors[i].is_legacy_olsrd &&
            (now - neighbors[i].last_probe_sent >= PROBE_INTERVAL_SEC)) {
            send_speed_probe_burst(sock_fd, &neighbors[i]);
        }

        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &neighbors[i].ip_addr, ip_str, sizeof(ip_str));

        printf("Nachbar %-15s | Typ: %-7s | Gemessen: %9.1f Mbit/s | Score S: %10.2f\n",
               ip_str,
               neighbors[i].is_legacy_olsrd ? "LEGACY" : "olsrS",
               neighbors[i].measured_bw_mbps,
               neighbors[i].local_speed_score);
    }

    routing_cleanup_expired();
    routing_calculate_table(local_node_id, neighbors);
    routing_print_table();
}

int main(int argc, char *argv[]) {
    openlog("olsrsd", LOG_PID | LOG_CONS, LOG_DAEMON);
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    routing_init();

    if (argc > 1) {
        inet_pton(AF_INET, argv[1], &local_node_id);
    } else {
        inet_pton(AF_INET, "10.0.0.1", &local_node_id);
    }

    int sock_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (sock_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    setsockopt(sock_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(sock_fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(OLSRS_PORT);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock_fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        perror("bind (Port 698 benoetigt Root-Rechte)");
        close(sock_fd);
        return 1;
            time_t last_hello = 0;
    time_t last_tc = 0;
    syslog(LOG_INFO, "olsrsd gestartet (Port %d, Probe-Intervall %ds)", OLSRS_PORT, PROBE_INTERVAL_SEC);

    while (running) {
        int nfds = epoll_wait(epoll_fd, events, 8, 500);

        for (int i = 0; i < nfds; i++) {
            if (events[i].data.fd == sock_fd) {
                process_incoming_packet(sock_fd);
            }
        }

        time_t now = time(NULL);
        if (now - last_hello >= HELLO_INTERVAL_SEC) {
            send_hello_broadcast(sock_fd);
            run_periodic_tasks(sock_fd);
            last_hello = now;
        }
        if (now - last_tc >= TC_INTERVAL_SEC) {
            send_tc_broadcast(sock_fd);
            last_tc = now;
        }
    }

    syslog(LOG_INFO, "olsrsd sauber beendet.");
    free(events);
    close(epoll_fd);
    close(sock_fd);
    closelog();
    return 0;
}

    }

    int epoll_fd = epoll_create1(0);
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = sock_fd;
    epoll_ctl(epoll_fd, EPOLL_CTL_ADD, sock_fd, &ev);

    struct epoll_event *events = calloc(8, sizeof(struct epoll_event));
if (!events) {
close(epoll_fd);
close(sock_fd);
return 1;
}
