#ifndef OLSRS_H
#define OLSRS_H

#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <netinet/in.h>

#define OLSRS_PORT              698     /* Standard OLSR Port für Hybrid-Erkennung */
#define OLSRS_MAGIC             0x4F53  /* "OS" -> unterscheidet olsrS von altem olsrd */
#define OLSRS_VERSION           1

#define MSG_TYPE_HELLO          1
#define MSG_TYPE_TC             2
#define MSG_TYPE_PROBE          3       /* Mini-Burst Paket für 10-Minuten-Speedtest */
#define MSG_TYPE_PROBE_REPLY    4       /* Rückmeldung der gemessenen Bandbreite */

#define MAX_NEIGHBORS           128
#define HELLO_INTERVAL_SEC      2
#define PROBE_INTERVAL_SEC      600     /* Alle 10 Minuten echter Mini-Speedtest */
#define PROBE_BURST_COUNT       10      /* 10 Pakete à ~1400 Byte = ~14 KB Burst */
#define PROBE_PAYLOAD_SIZE      1350
#define NEIGHBOR_TIMEOUT_SEC    10
#define LEGACY_MAX_SCORE        1.0f    /* Alte olsrd-Knoten bleiben immer Reserve <= 1.0 */

/* Gepackter Netzwerk-Header für olsrS-Pakete */
struct __attribute__((packed)) olsrs_pkt_header {
    uint16_t magic;         /* Muss OLSRS_MAGIC (0x4F53) sein */
    uint8_t  version;       /* Protokollversion */
    uint8_t  msg_type;      /* HELLO, TC, PROBE oder PROBE_REPLY */
    uint32_t sender_id;     /* Eindeutige Node-ID */
    uint16_t seq_num;       /* Sequenznummer */
    uint16_t payload_len;   /* Länge der Nutzdaten */
};

/* HELLO-Eintrag pro bekanntem Nachbarn */
struct __attribute__((packed)) olsrs_hello_neighbor {
    uint32_t neighbor_id;
    float    speed_score;   /* Nach oben offener Wert: höher = besser */
};

/* Probe-Header für den 10-Minuten-Mini-Burst */
struct __attribute__((packed)) olsrs_probe_pkt {
    uint32_t probe_id;      /* Eindeutige ID dieses Test-Bursts */
    uint8_t  pkt_index;     /* 0 bis PROBE_BURST_COUNT - 1 */
    uint8_t  total_pkts;    /* Gesamtanzahl im Burst */
    uint8_t  padding[PROBE_PAYLOAD_SIZE];
};

/* Antwortpaket mit der gemessenen echten Bandbreite */
struct __attribute__((packed)) olsrs_probe_reply {
    uint32_t probe_id;
    float    measured_mbps; /* Gemessener Durchsatz (nach oben offen) */
};

/* Interne Nachbarschaftstabelle */
struct neighbor_entry {
    bool     active;
    uint32_t node_id;
    struct in_addr ip_addr;
    bool     is_legacy_olsrd;

    /* Messwerte */
    float    measured_bw_mbps;  /* Echter gemessener Durchsatz (alle 10 Min) */
    float    packet_reliability;/* 0.0 bis 1.0 */
    float    local_speed_score; /* Unser Score Richtung Nachbar */
    float    remote_speed_score;/* Score, den der Nachbar zu uns meldet */

    /* Empfangs-Tracking für eingehende Probe-Bursts */
    uint32_t rx_probe_id;
    uint64_t rx_probe_start_ns;
    uint32_t rx_probe_bytes;
    uint8_t  rx_probe_count;

    /* Paketverlust-Tracking */
    uint16_t last_seq;
    uint32_t pkts_received;
    uint32_t pkts_expected;
    time_t   last_seen;
    time_t   last_probe_sent;
};

#endif /* OLSRS_H */
