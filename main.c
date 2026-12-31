#define _GNU_SOURCE
#include "olsrs.h"
#include "routing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <syslog.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <arpa/inet.h>
static volatile bool active = true;
static struct neighbor_entry peers[MAX_NEIGHBORS];
static uint32_t my_id = 0;
static uint16_t my_seq = 0;

static void on_stop(int sig) {
    (void)sig;
    active = false;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
static float calc_score(struct neighbor_entry *p) {
    if (p->is_legacy_olsrd) {
        float res = p->packet_reliability * LEGACY_MAX_SCORE;
        return (res > LEGACY_MAX_SCORE) ? LEGACY_MAX_SCORE : res;
    }
    float r = p->packet_reliability;
    return p->measured_bw_mbps * (r * r);
}

static struct neighbor_entry *find_peer(uint32_t id, struct in_addr ip, bool legacy) {
    int empty = -1;
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (peers[i].active && peers[i].node_id == id) return &peers[i];
        if (!peers[i].active && empty == -1) empty = i;
    }
    if (empty == -1) return NULL;

    struct neighbor_entry *p = &peers[empty];
    memset(p, 0, sizeof(*p));
    p->active = true;
    p->node_id = id;
    p->ip_addr = ip;
    p->is_legacy_olsrd = legacy;
    p->packet_reliability = 1.0f;
    p->measured_bw_mbps = legacy ? 1.0f : 100.0f;
    p->last_seen = time(NULL);
    return p;
}
static void run_probe(int fd, struct neighbor_entry *p) {
    uint8_t pkt[sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_pkt)];
    memset(pkt, 0x55, sizeof(pkt));
    struct olsrs_pkt_header *h = (struct olsrs_pkt_header *)pkt;
    struct olsrs_probe_pkt *b = (struct olsrs_probe_pkt *)(pkt + sizeof(*h));
    static uint32_t pid = 1;
    h->magic = htons(OLSRS_MAGIC);
    h->version = OLSRS_VERSION;
    h->msg_type = MSG_TYPE_PROBE;
    h->sender_id = my_id;
    h->payload_len = htons(sizeof(*b));
    b->probe_id = htonl(++pid);
    b->total_pkts = PROBE_BURST_COUNT;
    /* Zieladresse des Nachbarn vorbereiten und den 10-Paket-Burst abfeuern */
    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(OLSRS_PORT), .sin_addr = p->ip_addr };
    for (uint8_t i = 0; i < PROBE_BURST_COUNT; i++) {
        h->seq_num = htons(i);
        b->pkt_index = i;
        sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
    }
    p->last_probe_sent = time(NULL);
}

/* Sendet die gemessene Bandbreite (in Mbit/s) an den Nachbarn zurück */
static void send_reply(int fd, struct in_addr ip, uint32_t pid, float mbps) {
    uint8_t pkt[sizeof(struct olsrs_pkt_header) + sizeof(struct olsrs_probe_reply)];
    struct olsrs_pkt_header *h = (struct olsrs_pkt_header *)pkt;
    struct olsrs_probe_reply *r = (struct olsrs_probe_reply *)(pkt + sizeof(*h));

    h->magic = htons(OLSRS_MAGIC);
    h->version = OLSRS_VERSION;
    h->msg_type = MSG_TYPE_PROBE_REPLY;
    h->sender_id = my_id;
    h->seq_num = 0;
    h->payload_len = htons(sizeof(*r));

    r->probe_id = htonl(pid);
    r->measured_mbps = mbps;

    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(OLSRS_PORT), .sin_addr = ip };
    sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
}
/* Verarbeitet eingehende olsrS- und alte olsrd-Pakete */
static void handle_rx(int fd) {
    uint8_t buf[2048];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);
    ssize_t len = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&src, &slen);
    if (len < 4 || src.sin_addr.s_addr == my_id) return;

    struct olsrs_pkt_header *h = (struct olsrs_pkt_header *)buf;
    if (ntohs(h->magic) == OLSRS_MAGIC && len >= (ssize_t)sizeof(*h)) {
        if (h->sender_id == my_id) return;

        /* Multi-Hop Topology Control (TC) Link-Updates einlesen */
        if (h->msg_type == MSG_TYPE_TC) {
            size_t off = sizeof(*h);
            while (off + sizeof(struct olsrs_tc_link) <= (size_t)len) {
                struct olsrs_tc_link *l = (struct olsrs_tc_link *)(buf + off);
                routing_update_link(h->sender_id, l->neighbor_id, l->speed_score);
                off += sizeof(*l);
            }
            return;
        }
        struct neighbor_entry *p = find_peer(h->sender_id, src.sin_addr, false);
        if (!p) return;
        p->last_seen = time(NULL);

        /* HELLO-Paket: Empfangsrate und gemeldeten Speed-Score aktualisieren */
        if (h->msg_type == MSG_TYPE_HELLO) {
            uint16_t seq = ntohs(h->seq_num);
            if (p->pkts_expected > 0) {
                uint16_t diff = (uint16_t)(seq - p->last_seq);
                p->pkts_expected += (diff > 0) ? diff : 1;
            } else {
                p->pkts_expected = 1;
            }
            p->pkts_received++;
            p->last_seq = seq;
            p->packet_reliability = (float)p->pkts_received / (float)p->pkts_expected;
            if (p->packet_reliability > 1.0f) p->packet_reliability = 1.0f;
            p->local_speed_score = calc_score(p);
            /* Gemeldeten Gegen-Score aus dem HELLO-Paket auslesen */
            size_t off = sizeof(*h);
            while (off + sizeof(struct olsrs_hello_neighbor) <= (size_t)len) {
                struct olsrs_hello_neighbor *e = (struct olsrs_hello_neighbor *)(buf + off);
                if (e->neighbor_id == my_id) p->remote_speed_score = e->speed_score;
                off += sizeof(*e);
            }
        }
        /* Eingehenden 10-Minuten-Speedtest-Burst auf die Nanosekunde messen */
        else if (h->msg_type == MSG_TYPE_PROBE &&
                 len >= (ssize_t)(sizeof(*h) + sizeof(struct olsrs_probe_pkt))) {
            struct olsrs_probe_pkt *b = (struct olsrs_probe_pkt *)(buf + sizeof(*h));
            uint32_t pid = ntohl(b->probe_id);
            uint64_t t = now_ns();
            if (b->pkt_index == 0 || p->rx_probe_id != pid) {
                p->rx_probe_id = pid;
                p->rx_probe_start_ns = t;
                p->rx_probe_bytes = (uint32_t)len;
                p->rx_probe_count = 1;
            } else {
                p->rx_probe_bytes += (uint32_t)len;
                p->rx_probe_count++;
                if (p->rx_probe_count >= b->total_pkts && t > p->rx_probe_start_ns) {
                    float mbps = (float)(((double)(p->rx_probe_bytes - (uint32_t)len) * 8.0) /
                                 ((double)(t - p->rx_probe_start_ns) / 1e9) / 1e6);
                    send_reply(fd, src.sin_addr, pid, (mbps < 0.1f) ? 0.1f : mbps);
                }
            }
        }

        /* Gemessene Bandbreite aus Antwortpaket uebernehmen */
        else if (h->msg_type == MSG_TYPE_PROBE_REPLY &&
                 len >= (ssize_t)(sizeof(*h) + sizeof(struct olsrs_probe_reply))) {
            struct olsrs_probe_reply *r = (struct olsrs_probe_reply *)(buf + sizeof(*h));
            p->measured_bw_mbps = (p->measured_bw_mbps <= 100.0f)
                ? r->measured_mbps
                : (r->measured_mbps * 0.7f) + (p->measured_bw_mbps * 0.3f);
            p->local_speed_score = calc_score(p);
        }
        return;
    }

    /* Fall 2: Altes olsrd v1 Paket (wird als unterste Reserve <= 1.0 eingestuft) */
    if (ntohs(*(uint16_t *)buf) == (uint16_t)len && len >= 8) {
        struct neighbor_entry *p = find_peer(src.sin_addr.s_addr, src.sin_addr, true);
        if (p) { p->last_seen = time(NULL); p->local_speed_score = calc_score(p); }
    }
}
/* Sendet regelmaessige HELLO- oder TC-Broadcasts ins Netz */
static void send_bcast(int fd, uint8_t type) {
    uint8_t buf[1500];
    struct olsrs_pkt_header *h = (struct olsrs_pkt_header *)buf;
    h->magic = htons(OLSRS_MAGIC);
    h->version = OLSRS_VERSION;
    h->msg_type = type;
    h->sender_id = my_id;
    h->seq_num = htons(++my_seq);

    size_t off = sizeof(*h);
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!peers[i].active || peers[i].local_speed_score <= 0.0f) continue;
        if (off + 8 > sizeof(buf)) break;
        *(uint32_t *)(buf + off) = peers[i].node_id;
        *(float *)(buf + off + 4) = peers[i].local_speed_score;
        off += 8;
    }
    if (type == MSG_TYPE_TC && off == sizeof(*h)) return;
    h->payload_len = htons((uint16_t)(off - sizeof(*h)));

    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(OLSRS_PORT) };
    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(fd, buf, off, 0, (struct sockaddr *)&dst, sizeof(dst));
}
/* Prueft Timeouts, startet alle 10 Min den Mini-Speedtest und berechnet Routen */
static void tick_tasks(int fd) {
    time_t now = time(NULL);
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!peers[i].active) continue;
        if (now - peers[i].last_seen > NEIGHBOR_TIMEOUT_SEC) { peers[i].active = false; continue; }
        if (!peers[i].is_legacy_olsrd && (now - peers[i].last_probe_sent >= PROBE_INTERVAL_SEC)) {
            run_probe(fd, &peers[i]);
        }
    }
    routing_cleanup_expired();
    routing_calculate_table(my_id, peers);
    routing_print_table();
}
/* Hauptprogramm: Oeffnet UDP-Socket auf Port 698 und startet den Event-Loop */
int main(int argc, char *argv[]) {
    openlog("olsrsd", LOG_PID | LOG_CONS, LOG_DAEMON);
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);
    routing_init();

    inet_pton(AF_INET, (argc > 1) ? argv[1] : "10.0.0.1", &my_id);

    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (fd < 0) { perror("socket"); return 1; }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));

    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(OLSRS_PORT) };
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(fd); return 1;
    }

    int ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = fd };
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);

    struct epoll_event *evs = calloc(8, sizeof(*evs));
    if (!evs) { close(ep); close(fd); return 1; }

    time_t t_hello = 0, t_tc = 0;
    while (active) {
        int n = epoll_wait(ep, evs, 8, 500);
        for (int i = 0; i < n; i++) {
            if (evs[i].data.fd == fd) handle_rx(fd);
        }
        time_t now = time(NULL);
        if (now - t_hello >= HELLO_INTERVAL_SEC) { send_bcast(fd, MSG_TYPE_HELLO); tick_tasks(fd); t_hello = now; }
        if (now - t_tc >= TC_INTERVAL_SEC) { send_bcast(fd, MSG_TYPE_TC); t_tc = now; }
    }

    free(evs); close(ep); close(fd); closelog();
    return 0;
}
