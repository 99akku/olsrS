# olsrS – Speed-First Mesh Routing Daemon (OpenWrt / Linux)

**olsrS** (*OLSR Speed*) ist ein leichtgewichtiger, absturzsicherer Routing-Daemon für moderne Hybrid-Netze aus **Glasfaser (1G / 10G / 100G/+++)**, **Richtfunk** und bestehenden **OLSRv1-Mesh-Knoten**.

## Warum olsrS?
Klassische Mesh-Protokolle wie `olsrd` (v1) basieren auf der `LinkQuality` (LQ `0.0` bis `1.0`) und ETX. In Zeiten von Multi-Gigabit-Glasfaser und schnellem Richtfunk stößt dieses Modell an Grenzen:
- Ein 100-Gbit/s-Link und ein 10-Mbit/s-Link ohne Paketverlust erreichen beide `LQ = 1.0`.
- Reine Hardware-Linkspeeds (z. B. `10 Gbit/s` am SFP+-Port) spiegeln oft nicht den echten Durchsatz einer Richtfunk- oder Tunnelstrecke wider.
- Aktive Scans oder blockierende Plugins im Single-Thread-Daemon können Knoten einfrieren.

## Kernkonzepte von olsrS
1. **Nach oben offener Speed-Score `S` (höher = besser):**
   Statt einer künstlichen `1.0`-Obergrenze nutzt `olsrS` eine offene Kapazitäts-Metrik:
   $$S = B_{\text{gemessen}} \times R_{\text{paket}}^2$$
   *(z. B. `100000` für 100 Gbit/s, `10000` für 10 Gbit/s, `1000` für 1 Gbit/s).*
2. **Echter, schonender 10-Minuten-Mini-Speedtest (Packet-Burst):**
   Alle **10 Minuten (`600 s`)** sowie direkt beim Verbindungsaufbau sendet `olsrS` einen winzigen UDP-Burst (~14 KB) an jeden Nachbarn. Der Empfänger misst auf die Nanosekunde genau die Ankunftszeitspanne und meldet die reale Netto-Bandbreite zurück – ganz ohne Dauerlast oder Störung des laufenden Traffics.
3. **Nahtlose Abwärtskompatibilität (`olsrd` v1 als Reserve):**
   `olsrS` erkennt klassische RFC-3626-Pakete auf Port `698` und stuft bestehende `olsrd`-Knoten automatisch als **unterste Reserve (`S <= 1.0`)** ein. So bleiben alte Knoten erreichbar, während neuer Traffic bevorzugt über High-Speed-Links läuft.
4. **Absturzsichere Architektur:**
   Non-blocking `epoll`-Event-Loop ohne blockierende Shell-Aufrufe oder treiberkritische aktive WLAN-Scans.

## Kompilieren (Linux / OpenWrt SDK)
```bash
make
./olsrsd 10.0.0.1
```

## Roadmap
- [x] Dual-Stack UDP-Listener (olsrS + Legacy-olsrd Erkennung)
- [x] Nach oben offene Speed-Score-Berechnung
- [x] Periodischer 10-Minuten-Mini-Speedtest (Nanosekunden-Burst-Messung)
- [x ] Multi-Hop Topology Control (`TC`) & Modified-Dijkstra
- [x ] Direkte Linux-Kernel-Routen via `rtnetlink`
- [x ] OpenWrt-Paket-Setup (`Makefile` & `procd` Init-Skript)
