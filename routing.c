#include "routing.h"
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include "netlink.h"

static struct topology_link topo_links[MAX_TOPOLOGY_LINKS];
static struct route_entry   routing_table[MAX_ROUTING_NODES];
static int                  route_count = 0;

void routing_init(void) {
    memset(topo_links, 0, sizeof(topo_links));
    memset(routing_table, 0, sizeof(routing_table));
    route_count = 0;
}

void routing_update_link(uint32_t src_id, uint32_t dst_id, float score) {
    if (src_id == dst_id || score <= 0.0f) return;

    int free_slot = -1;
    for (int i = 0; i < MAX_TOPOLOGY_LINKS; i++) {
        if (topo_links[i].active &&
            topo_links[i].src_node_id == src_id &&
            topo_links[i].dst_node_id == dst_id) {
            topo_links[i].speed_score = score;
            topo_links[i].last_seen = time(NULL);
            return;
        }
        if (!topo_links[i].active && free_slot == -1) {
            free_slot = i;
        }
    }

    if (free_slot != -1) {
        topo_links[free_slot].active = true;
        topo_links[free_slot].src_node_id = src_id;
        topo_links[free_slot].dst_node_id = dst_id;
        topo_links[free_slot].speed_score = score;
        topo_links[free_slot].last_seen = time(NULL);
    }
}

void routing_cleanup_expired(void) {
    time_t now = time(NULL);
    for (int i = 0; i < MAX_TOPOLOGY_LINKS; i++) {
        if (topo_links[i].active && (now - topo_links[i].last_seen > TOPOLOGY_TIMEOUT_SEC)) {
            topo_links[i].active = false;
        }
    }
}

/* Hilfsfunktion: Knoten zur lokalen Dijkstra-Knotenliste hinzufügen */
static int get_or_add_node(uint32_t *nodes, int *count, uint32_t id) {
    for (int i = 0; i < *count; i++) {
        if (nodes[i] == id) return i;
    }
    if (*count >= MAX_ROUTING_NODES) return -1;
    nodes[*count] = id;
    return (*count)++;
}

/* =========================================================================
 * WIDEST-PATH DIJKSTRA (Sucht Pfad mit höchstem Engpass-Speed S)
 * ========================================================================= */
void routing_calculate_table(uint32_t local_id, const struct neighbor_entry *neighbors) {
    uint32_t nodes[MAX_ROUTING_NODES];
    float    best_score[MAX_ROUTING_NODES];
    uint32_t first_hop[MAX_ROUTING_NODES];
    uint8_t  hops[MAX_ROUTING_NODES];
    bool     visited[MAX_ROUTING_NODES];
    int      n_count = 0;

    memset(best_score, 0, sizeof(best_score));
    memset(first_hop, 0, sizeof(first_hop));
    memset(hops, 0, sizeof(hops));
    memset(visited, 0, sizeof(visited));

    int start_idx = get_or_add_node(nodes, &n_count, local_id);
    if (start_idx < 0) return;

    best_score[start_idx] = 1e18f; /* Eigener Knoten hat unendlichen Speed */
    visited[start_idx] = true;

    /* 1. Direkte Nachbarn (inkl. Legacy-olsrd Reserve <= 1.0) initialisieren */
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (!neighbors[i].active || neighbors[i].local_speed_score <= 0.0f) continue;

        int idx = get_or_add_node(nodes, &n_count, neighbors[i].node_id);
        if (idx < 0) continue;

        if (neighbors[i].local_speed_score > best_score[idx]) {
            best_score[idx] = neighbors[i].local_speed_score;
            first_hop[idx] = neighbors[i].node_id;
            hops[idx] = 1;
        }
    }

    /* 2. Alle bekannten TC-Links einsammeln */
    for (int i = 0; i < MAX_TOPOLOGY_LINKS; i++) {
        if (!topo_links[i].active) continue;
        get_or_add_node(nodes, &n_count, topo_links[i].src_node_id);
        get_or_add_node(nodes, &n_count, topo_links[i].dst_node_id);
    }

    /* 3. Widest-Path-Iteration (höchster Engpass gewinnt) */
    for (int step = 0; step < n_count; step++) {
        int u = -1;
        float max_s = 0.0f;

        for (int i = 0; i < n_count; i++) {
            if (!visited[i] && best_score[i] > max_s) {
                max_s = best_score[i];
                u = i;
            }
        }

        if (u == -1) break;
        visited[u] = true;

        for (int i = 0; i < MAX_TOPOLOGY_LINKS; i++) {
            if (!topo_links[i].active || topo_links[i].src_node_id != nodes[u]) continue;

            int v = get_or_add_node(nodes, &n_count, topo_links[i].dst_node_id);
            if (v < 0 || visited[v]) continue;

            /* Engpass (Bottleneck) dieses Pfades berechnen */
            float link_s = topo_links[i].speed_score;
            float candidate = (best_score[u] < link_s) ? best_score[u] : link_s;
            candidate *= HOP_PENALTY_FACTOR;

            if (candidate > best_score[v]) {
                best_score[v] = candidate;
                first_hop[v] = first_hop[u];
                hops[v] = hops[u] + 1;
            }
        }
    }

    /* 4. Ergebnis in die Routing-Tabelle übernehmen */
    route_count = 0;
    for (int i = 0; i < n_count; i++) {
        if (i == start_idx || best_score[i] <= 0.0f) continue;

        routing_table[route_count].valid = true;
        routing_table[route_count].dest_node_id = nodes[i];
        routing_table[route_count].next_hop_id = first_hop[i];
        routing_table[route_count].path_speed_score = best_score[i];
        routing_table[route_count].hop_count = hops[i];
        netlink_set_host_route(nodes[i], first_hop[i], (uint32_t)hops[i]);
        route_count++;
    }
}

void routing_print_table(void) {
    printf("--- Multi-Hop Routing-Tabelle (%d Ziele erreichbar) ---\n", route_count);
    for (int i = 0; i < route_count; i++) {
        if (!routing_table[i].valid) continue;

        char dst_str[INET_ADDRSTRLEN], gw_str[INET_ADDRSTRLEN];
        struct in_addr dst_ip = { .s_addr = routing_table[i].dest_node_id };
        struct in_addr gw_ip  = { .s_addr = routing_table[i].next_hop_id };

        inet_ntop(AF_INET, &dst_ip, dst_str, sizeof(dst_str));
        inet_ntop(AF_INET, &gw_ip,  gw_str,  sizeof(gw_str));

        printf("Ziel %-15s -> via %-15s | Hops: %u | Engpass-Score S: %10.2f\n",
               dst_str, gw_str, routing_table[i].hop_count, routing_table[i].path_speed_score);
    }
}
