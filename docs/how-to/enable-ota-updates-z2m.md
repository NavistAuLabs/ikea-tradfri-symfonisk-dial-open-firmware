# How to enable OTA updates in Zigbee2MQTT

Update a dial that already runs this firmware, over Zigbee, from the project's
GitHub releases.

## Prerequisites

- The dial runs this firmware. The first install is over SWD
  ([flash the first install](flash-first-install-swd.md)). A dial on stock IKEA
  firmware cannot take these images.
- Zigbee2MQTT 2.x with access to its `configuration.yaml`.
- For custom mode: the external converter installed (steps 1 to 3 below).

## Steps

1. Copy `deploy/z2m/external_converters/symfonisk-dial.mjs` to the
   `external_converters/` folder in the z2m data directory. z2m loads every
   `.mjs` file in that folder.
2. In `configuration.yaml`, add the release index at the top level:

   ```yaml
   ota:
     zigbee_ota_override_index_location: https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/releases/latest/download/index.json
   ```

3. Restart Zigbee2MQTT.
4. In the z2m frontend, open the **OTA** page.
5. Turn the dial to wake it. Then select **Check for new updates** for the dial.
6. If an update is available, select **Update**.
7. Leave the dial within radio range until the update completes. A sleepy device
   downloads slowly: allow about 75 minutes.

You can also use MQTT. Publish `{"id": "<dial friendly name>"}` to
`zigbee2mqtt/bridge/request/device/ota_update/check`, then to
`zigbee2mqtt/bridge/request/device/ota_update/update`.

## Confirm it worked

- z2m reports the update as finished, and the dial rejoins. The LED goes solid
  for 2 s when it rejoins.
- The dial's installed version in z2m matches the release. The file version is
  `major << 24 | minor << 16 | patch << 8`. For example, 0.15.0 is `983040`.

## How the match works

The images use manufacturer code `0x1002` and the private image type `0xD1A1`.
The index entries carry no model ID. The dial reports a different model ID in
each mode, so the image type is the match key, and updates work in both modes.
A stock IKEA dial asks for a different image type, so it is never offered these
images.

Do not offer the dial an IKEA image. This project's bootloader does not check
signatures, so it would install the IKEA image and the dial would return to the
stock firmware.

## Use a local index

To serve images that you built yourself, run `firmware/package-ota.sh`. It
writes `build/ota/dial-v<version>.ota` and `build/ota/index.json`. The index
refers to the image as `ota/<file>`, relative to the z2m data directory. Copy
both files into `ota/` in the z2m data directory. Then set
`zigbee_ota_override_index_location: ota/index.json` and restart z2m.
