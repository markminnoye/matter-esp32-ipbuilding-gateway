# Changelog

All notable changes to the embedded IPBuilding Gateway firmware are documented here.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

Firmware version is `PROJECT_VER` in the root `CMakeLists.txt` (Matter software version).

## [Unreleased]

### Added

- **IP0300PoE:** dimmer-statussweep bij boot via `I<ch>000000` → `I0154<ch><vv>`, één query per geconfigureerd dimmerkanaal (zelfde sweep als relay, RE-evidence 2026-08-05). Matter Dimmable Light-endpoints starten nu met het echte niveau in plaats van "uit". Pariteit met Python `sweep_dimmer_states`.
- **Runtime status-refresh (relay + dimmer):** elk geconfigureerd kanaal wordt elke 300 s opnieuw gelezen (`I<CH>00` / `I<ch>000000`, 90 ms tussen queries). Wandknoppen schakelen peer-to-peer zonder de hub, dus Matter/Apple Home bleef tot reboot op de oude stand staan. Antwoorden lopen via de rx-task en werken Matter alleen bij wijziging bij. Port van de periodieke sweep van Python `ActuatorStateRefresher` (IPBuilding-Gateway #54–#56). Nog niet geport: de gerichte read van func1/func2 van de ingedrukte knop (Python #56) — de firmware heeft de `getButtons`-mapping van de inputmodule niet.
- **IP0300PoE:** fade-veld in `S`/`C`-frames (`1<fade>`, 000–255) als optionele parameter van `encode_dim_command` / `encode_dim_off`; een fade buiten 0–255 wordt niet verstuurd (module wrapt).

### Changed

- **Unity-tests (`test/payload`):** component met `WHOLE_ARCHIVE`, zodat testcases in extra bestanden meegelinkt worden; draaien ook op host (`idf.py --preview set-target linux`).
- **Boot sweep (relay + dimmer):** een module die tijdens de query van haar eerste kanaal niets terugstuurt, wordt als offline beschouwd en haar overige kanalen worden overgeslagen (i.p.v. ~2,5 s per kanaal). Modules antwoorden op élk kanaalnummer (ook onbestaande, labotest 2026-12-03), dus "geen enkel datagram" betekent echt onbereikbaar.
- **Boot sweep:** een laat antwoord voor een ander geconfigureerd kanaal van dezelfde module wordt alsnog geseed i.p.v. weggegooid; dat kanaal wordt niet opnieuw bevraagd. Per module komt een waarschuwing met de kanalen zonder beginstatus.
- **IP0300PoE:** standaard-fade is nu direct (`000`) in plaats van `030`: `S<ch><code>1000` / `C<ch>001000`. Pariteit met Python-gateway #50.

## [0.1.2-e3] - 2026-08-27

### Changed

- **IP0200PoE:** relay status decode uses `00xx`/`01xx` prefix rule — may improve startup status on older field modules (lab `0000`/`0100` unchanged).
- **IP1100PoE / IP0200PoE / IP0300PoE:** poll cadence aligned with IPBox (~2 s inputs, ~20 s actuators); configurable via `VELDBUS_POLL_INTERVAL_MS` and `VELDBUS_ACTUATOR_POLL_INTERVAL_MS`.
- **IP0300PoE:** off via unified `C<ch>001030`; on via last-level toggle (`T<ch>991000`); level control unchanged (`S<ch><code>1030`).

## [0.1.1-e2] - 2026-07-12

### Added

- Matter bridge MVP: per actief kanaal een Matter-endpoint (licht, ventilator, schakelaar, dimmer); bediening via Apple Home.
- Relay boot-sweep bij opstart (`I<CH>00`) om fysieke aan/uit-stand te seeden vóór de poll-loop.

### Changed

- Ethernet provisioning: DHCP met fallback naar static `10.10.1.1`; operator override via `network.json` op LittleFS.

## [0.1.0-e1] - 2026-07-11

### Added

- Veldbus MVP: UDP/1001 poll-loop, relay/dimmer commando's, `devices.json` op LittleFS.
- Input poll (`I0000`) en decoder voor idle replies en `B-…E` button-events.
