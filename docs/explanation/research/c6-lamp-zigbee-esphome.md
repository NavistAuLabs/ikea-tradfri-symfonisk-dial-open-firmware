# C6 lamp rebrain: render-path latency, Zigbee-direct, ESPHome support

Context: ESP32-C6 modules + carrier PCBs are a candidate replacement for the
lamps' ESP-based controllers. Goal: cut dial -> lamp latency and improve dim
scaling. Original plan for the lamps was Thread. Research only; nothing built.

## Where the latency is (measured)

Hand-measured first-count -> first-frame ~110 ms on the dial (deadband +
30 ms start gate + tick granularity); ~150-250 ms after the radio (z2m ->
MQTT -> HA automation -> ESPHome API -> lamp glide start). The dial-side trims
(8cbb2fe: deadband 3->2, start gate 30->0) target ~40-50 ms of the dial
share. The post-radio share is architecture.

## Residue after the dial-side trims (flip 6 / v10)

Hand-test verdict: close to, but short of, a hard-wired 240V dimmer. Remaining gaps: start lag, reversal lag,
very tiny overshoot, perceptual brightness. Mapping: start/reversal lag =
mostly the post-radio path (dial share now 9-34 ms clean starts, <=7 counts
per reversal); overshoot = render keeps moving on frames already in flight
when the hand stops (shrinks with path latency); perceptual brightness = the
lamp's dim curve / glide law, lamp-side. All four point at the lamp work.

## Options for the post-radio share

1. **Zigbee-direct (best end state).** C6 lamp = Zigbee router; the dial binds
   to it; one radio hop (~10-20 ms), z2m/MQTT/HA/Wi-Fi off the render path.
   Lamp handles the 0xFC00 rotation frames + runs glide natively; HA keeps
   control/state through z2m (external converter needed).
   - Thread does NOT give this: the dial is Zigbee (EmberZNet, EFR32MG1); a
     Thread lamp shares no network with it, so frames would still route via
     HA. Moving the dial to Thread = whole-stack rewrite.
   - Dial-side prerequisite: bound sends were DISABLED (dial_custom.c
     "DIFFERENTIAL FIX": bound sends from a sleepy end device stalled on stale
     address/route state after idle and head-of-line-blocked the TX queue).
     Proposed fix: make the lamp the dial's PARENT (sleepy devices always
     talk to their parent first — no routing). Unresearched for EmberZNet
     parent pinning.
2. **Wi-Fi ESPHome + direct MQTT (recommended near-term).** Lamp subscribes
   to the dial's z2m topic and drives glide itself (measured: `api:` and `mqtt:`
   coexist with discovery false). Removes the HA automation trigger + service
   call (~20-30 ms each, measured) + API hop. Cost: dial->lamp mapping moves from
   HA into each lamp's config. Measure each hop on the bench before deciding.

## ESPHome Zigbee on the C6 (verified against sources)

Verdict: an ESPHome Zigbee ROUTER light on the C6 is not reliable today.
- Native `zigbee:` (https://esphome.io/components/zigbee/): ESP32-C5/C6/H2 +
  nRF52; end device or router. Documented entities: binary_sensor, sensor
  (switch/number nRF52 only). **No light entities, no custom clusters, no
  binding documented.** Wi-Fi STA + end device "working fine"; Wi-Fi STA +
  ROUTER "leads to an unstable Zigbee network" — usable only with Wi-Fi up
  briefly (e.g. OTA). H2 more reliable than C6. Release that added it:
  unverified (a search snippet said 2026.5.0).
- External `luar123/zigbee_esphome` (https://github.com/luar123/zigbee_esphome):
  C6/H2/C5, `router: true`, manufacturer-specific cluster definitions,
  attribute `on_value` lambdas (attribute WRITES handled). UNVERIFIED: whether
  incoming cluster COMMANDS reach a lambda — design the dial->lamp frame as an
  attribute write if going this way, or verify first. Thin maintenance. Open:
  #102 router fails to compile on SDK v2; #116
  Color Control "move to color temperature" no-op on v2 (breaks CT lamps);
  #96 Zigbee uses default NVS -> rejoin after a Wi-Fi OTA; trust_center_key
  unimplemented.
- No field report found of an ESPHome-built Zigbee router LIGHT with z2m.

## OTA for a Zigbee-only ESPHome lamp

- Accepted pattern: **Wi-Fi off normally, enabled on a trigger for OTA**
  (`wifi: enable_on_boot: false` + `wifi.enable` from a Zigbee-exposed switch
  or button hold — believed current ESPHome, UNVERIFIED). Matches the native
  docs' "Wi-Fi briefly for OTA" carve-out.
- **Zigbee OTA is not in ESPHome and not on any roadmap** ("There is no OTA
  support for Zigbee today (and it is not even on the roadmap yet)" —
  https://github.com/espressif/esp-zigbee-sdk/discussions/809).
  Espressif's SDK implements the ZCL OTA Upgrade cluster
  (https://docs.espressif.com/projects/esp-zigbee-sdk/en/latest/esp32/user-guide/zcl_ota_upgrade.html).

### Contribution gap list (ESPHome .bin -> z2m -> lamp over Zigbee)

z2m side already works — this repo does it for the dial (firmware/package-ota.sh,
build/ota/index.json, converter `ota: true`). Missing, largest first:
1. Device OTA client: register the OTA Upgrade client cluster; handle
   query-image / block-response / upgrade-end; pipe blocks into ESPHome's
   existing OTA backend (ESP-IDF esp_ota_begin/write/end — same flash path as
   Wi-Fi OTA); reboot on end; bootloader rollback guards a bad image.
2. Numeric firmware version: z2m compares a 32-bit fileVersion; ESPHome has
   none. Config value or build-time derived; report as currentFileVersion.
3. Packaging: wrap the .bin in a Zigbee OTA header (manuf code, image type,
   version) — Espressif image-builder script; a build step.
4. Zigbee NVS in its own partition (issue #96), else every update forces a
   rejoin.
5. Transfer time: C6 ESPHome images ~1-1.5 MB vs the dial's 205 KB (74 min,
   sleepy). A mains router answers immediately — far faster, still likely
   tens of minutes (ESTIMATE, unmeasured). Wi-Fi-on-trigger stays the
   iteration path.
Items 1-2 = one self-contained component change (est. a few hundred lines
C++), natural home luar123's component or native `zigbee:`. Prerequisite:
a working C6 router build (blocked by #102).

## Suggested sequence

1. Bench-measure each post-radio hop (MQTT arrival, HA trigger, lamp command).
2. C6 lamps on Wi-Fi ESPHome; try the direct-MQTT render path.
3. Track ESPHome native Zigbee for router + light + Wi-Fi coexistence; when
   viable: C6 Zigbee router lamp, Wi-Fi-on-trigger OTA, lamp as dial parent,
   dial bound sends re-enabled.
4. Optional upstream contribution: Zigbee OTA client (gap list above).
