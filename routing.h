#ifndef OLSRS_ROUTING_H
#define OLSRS_ROUTING_H

#include "olsrs.h"

#define MAX_TOPOLOGY_LINKS      512
#define MAX_ROUTING_NODES       256
#define TC_INTERVAL_SEC         5
#define TOPOLOGY_TIMEOUT_SEC    20
#define HOP_PENALTY_FACTOR      0.99f   /* 1% Abzug pro Hop, damit bei gleichem Speed der kürzere Weg gewinnt */

/* TC-Paket-Eintrag (Topology Control: Wer ist mit wem wie schnell verbunden?) */
struct __attribute__((packed)) olsrs_tc_link {
    uint32_t neighbor_id;
    float    speed_score;   /* Nach oben offener Speed-Score dieses Links */
};

/* Globaler Topologie-Link (bekannt im gesamten Mesh) */
struct topology_link {
    bool     active;
    uint32_t src_node_id;
    uint32_t dst_node_id;
    float    speed_score;
    time_t   last_seen;
};

/* Berechneter Eintrag für die Routing-Tabelle */
struct route_entry {
    bool     valid;
    uint32_t dest_node_id;
    uint32_t next_hop_id;
    float    path_speed_score;  /* Engpass-Speed des gesamten Pfades */
    uint8_t  hop_count;
};

/* Funktionen für main.c */
void routing_init(void);
void routing_update_link(uint32_t src_id, uint32_t dst_id, float score);
void routing_cleanup_expired(void);
void routing_calculate_table(uint32_t local_id, const struct neighbor_entry *neighbors);
void routing_print_table(void);

#endif /* OLSRS_ROUTING_H */
