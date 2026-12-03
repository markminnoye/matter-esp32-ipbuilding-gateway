# Embedded firmware phases (E0–E4)

**E = Embedded** — implementatie- en acceptatiefasen voor de ESP32-firmware in deze repo (niet de Python-gateway).

Volledige taken en “done when”-criteria staan in het [design spec §11](../superpowers/specs/2026-07-09-embedded-ipbuilding-gateway-design.md#implementatiefasen).

| Fase | Naam | Doel | Veldtest |
|------|------|------|----------|
| **E0** | Project bootstrap | ESP-IDF + esp-matter skeleton, W5500, dual-netif | [e0-bootstrap-checklist.md](e0-bootstrap-checklist.md) — **closed** |
| **E1** | Veldbus MVP | Payloads, UDP poll, commando's, `devices.json` | [e1-veldbus-checklist.md](e1-veldbus-checklist.md) |
| **E2** | Matter MVP | esp-matter bridge, state sync, Apple Home | [e2-matter-checklist.md](e2-matter-checklist.md) — **closed** |
| **E3** | Hardening | Watchdog, OTA, PoE (post-MVP) | design spec §11 |
| **E4** | Gen 2 | Generic Switch, discovery, touch UI | design spec §11 (deferred) |

## E0 — Project bootstrap

| # | Taak | Done when |
|---|------|-----------|
| E0.1 | Skeleton-firmware in deze repo | Skeleton buildt in CI |
| E0.2 | ESP-IDF + esp-matter hello op ESP32-S3-ETH | Serial log + chip-id |
| E0.3 | W5500 link-up op IPBuilding VLAN | LINK LED + ping vanaf LAN |
| E0.4 | Dual-netif: eth `10.10.1.1`, WiFi STA thuis-LAN | Beide interfaces up |

## E1 — Veldbus MVP

| # | Taak | Done when |
|---|------|-----------|
| E1.1 | Port `payloads/relay` + `payloads/dimmer` | Unit tests + loopback |
| E1.2 | UDP poll naar `10.10.1.30` / `.40` | PCAP of mirror bevestigt `P0000` |
| E1.3 | Relay `S`/`C` + dimmer level command | Fysiek licht schakelt |
| E1.4 | `devices.json` laden van LittleFS | Alleen `active:true` kanalen in registry |
| E1.5 | Input listener `B-…E` (log only) | Serial log bij druk knop — ☑ [`2026-07-11-e1-input-listener.md`](evidence/2026-07-11-e1-input-listener.md) |

## E2 — Matter MVP

| # | Taak | Done when |
|---|------|-----------|
| E2.1 | esp-matter bridge: 1 relay endpoint | Apple Home schakelt 1 kanaal |
| E2.2 | Alle actieve relay + dimmer endpoints | Commissioning + on/off + dim |
| E2.3 | State sync: veldbus → Matter attribute | Status match na poll |
| E2.4 | Command path: Matter → veldbus | Toggle vanuit Apple Home |

**MVP-gate:** commissioning + bediening in **Apple Home** (Apple Home is het enige controllerpad; HA Matter herzien uit scope op 2026-07-12).

## E3 — Hardening (post-MVP)

- **Ethernet provisioning:** factory default **DHCP → fallback static `10.10.1.1`**, `network.json` — firmware-deel geïmplementeerd (2026-07-12), **veldtest open**; web UI blijft apart — [#3](https://github.com/markminnoye/matter-esp32-ipbuilding-gateway/issues/3)
- **Matter factory reset** via Identify-knop — [#2](https://github.com/markminnoye/matter-esp32-ipbuilding-gateway/issues/2)
- Bind-recovery voor `10.10.1.1`
- Watchdog + crash logging
- OTA (esp-matter OTA)
- PoE-module test
- **Initiële status na boot — relay: opgelost (2026-07-12), UDP-only.** Nieuwe
  RE-evidence ([`2026-06-12_ipbox_boot_relay_sweep.md`](https://github.com/markminnoye/IPBuilding-Gateway/blob/main/resources_and_docs/evidence/2026-06-12_ipbox_boot_relay_sweep.md))
  toont dat de IPBox zelf bij cold boot een relay-statussweep doet: `I<CH>00` →
  `I000<CH><state>`, één query per geconfigureerd kanaal. `udp_bus_manager::start()`
  doet dezelfde sweep synchroon vóór de poll/rx-tasks starten, seedt de registry
  (`seed_relay_state`, geen listener-trigger) en de Matter-endpoints lezen die
  seed bij `create_endpoints()` — geen HTTP nodig, geen fysieke toggle na herstart.
- **Initiële status na boot — dimmer: geïmplementeerd (2026-12-01), UDP-only, veldtest open.**
  De eerdere conclusie "geen UDP-equivalent" is **achterhaald**: RE-evidence
  ([`2026-08-05_dimmer_I_ch_000000_status_poll.md`](https://github.com/markminnoye/IPBuilding-Gateway/blob/main/resources_and_docs/evidence/2026-08-05_dimmer_I_ch_000000_status_poll.md))
  bevestigt een per-kanaal statusread `I<ch>000000` (8 bytes) → `I0154<ch><vv>`
  (IPBuilding 03.07 controle). Het 5-byte `I<CH>00` selecteert op de IP0300 géén
  kanaal. `run_boot_sweep()` in `udp_bus_manager` doet nu relay én dimmer, seedt
  de registry (`seed_dimmer_state`) en `create_dimmer_endpoint()` start met OnOff +
  CurrentLevel uit die seed. Nog steeds geen HTTP-hydration — blijft UDP/1001.
  Veldtest: serial `Boot sweep dimmer … ch<n> -> <x>%` en Apple Home toont het
  juiste niveau na herstart.
- **Boot sweep robuustheid (2026-12-03):** modules antwoorden op elk kanaalnummer,
  ook onbestaande (`I3000` → `I000300000`, `I5000000` → `I0154500`). Een module die
  bij haar eerste kanaal niets terugstuurt, wordt overgeslagen (max. ~2,5 s per
  offline module i.p.v. per kanaal). Late antwoorden (koud pad: tot ~3 s gemeten via
  de router) worden voor het juiste kanaal alsnog geseed. Veldtest op de ESP32 open.
- **Runtime status-refresh relay + dimmer (2026-12-03): geïmplementeerd, veldtest open.**
  Wandknoppen schakelen relays/dimmers peer-to-peer (input → actor, hub niet
  betrokken; dimmerpad bevestigd met capture 2026-06-22). De actor antwoordt aan de
  inputmodule, niet aan de hub, en `P0000`/`I9900` dragen geen kanaalstatus — Matter
  bleef dus op de bootstatus staan tot reboot. `poll_task` herleest nu elk
  geconfigureerd kanaal (`I<CH>00` relay, `I<ch>000000` dimmer, 90 ms tussen
  queries) elke 300 s. Fire-and-forget:
  antwoorden lopen via `rx_task` → `DeviceRegistry::handle_packet()`, dat Matter
  alleen bij wijziging bijwerkt. Gequeuede commando's gaan voor; een sweep loopt
  over meerdere ticks verder. Port van de periodieke sweep van Python
  `ActuatorStateRefresher` (IPBuilding-Gateway #54–#56). **Open:** directe read van
  alleen de func1/func2-uitgangen van een ingedrukte knop (Python #56) vraagt de
  `getButtons`-mapping van de inputmodule, die de firmware nog niet heeft; tot dan
  volgt Apple Home een wandknop binnen ≤ 5 min. Veldtest: periodieke correctie.
- **Dimmer-fade:** `S`/`C` eindigen op `1<fade>` (000–255, ~0,1 s/eenheid);
  standaard nu `000` (direct), Python-pariteit #50.

## E4 — Gen 2 (deferred)

Generic Switch (IP1100), runtime ARP discovery, EEPROM-sync, touch UI, cover entities.

---

**Projectstatus:** [`AGENTS.md`](../../AGENTS.md)  
**Design spec (volledig):** [`2026-07-09-embedded-ipbuilding-gateway-design.md`](../superpowers/specs/2026-07-09-embedded-ipbuilding-gateway-design.md)
