# How to get smooth dimming in Home Assistant

Make an ESPHome light follow the dial smoothly, with no visible steps or pulses.
The dial sends healed rotation deltas, Home Assistant forwards them, and the
light's on-device glide engine draws the motion.

Why the glide engine is needed: each ESPHome transition starts a new
smootherstep curve at zero slope, so a light that is retargeted ten times a
second pulses ten times a second. See
[ESPHome light internals](../explanation/research/esphome-light-internals.md).

## Prerequisites

- The dial runs this firmware in custom mode ([switch modes](switch-modes.md)).
- The z2m external converter is installed.
- Home Assistant receives z2m messages over MQTT.
- An ESPHome light that you can reflash, connected to Home Assistant through the
  native API (`api:` in its configuration).
- On an ESP8266 light, ESPHome outside the versions 2025.12.0 to 2026.1.2. Those
  versions can reboot an ESP8266 that runs a fast light loop.

These steps use the ESPHome node `my-lamp` and the entity `light.example_lamp`.
Use your own names.

## Steps: the ESPHome light

1. Copy `deploy/esphome/common-light-glide.yaml` into your ESPHome configuration
   directory as `common/light/glide.yaml`.
2. In the light's configuration, give the light an `id`, for example `led_panel`.
3. Add the glide package. If your light's `id` is not `led_panel`, set
   `glide_light_id`:

   ```yaml
   substitutions:
     glide_light_id: led_panel

   packages:
     glide: !include common/light/glide.yaml
   ```

4. Compile and flash the light.
5. In Home Assistant, open **Developer tools → Actions**. Make sure that
   `esphome.my_lamp_glide_step` and `esphome.my_lamp_glide_ct_step` exist.
   ESPHome replaces the dashes in the node name with underscores.

## Steps: the blueprint

1. In Home Assistant, go to **Settings → Automations & scenes → Blueprints**.
2. Select **Import blueprint**. Enter this URL:
   `https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/blob/main/deploy/ha/blueprints/symfonisk_custom_glide.yaml`.
   You can also copy the file to `blueprints/automation/symfonisk/` in your
   Home Assistant configuration directory.
3. Create an automation from **Symfonisk Dial (custom mode) → ESPHome Glide**.
4. Fill in the inputs:

   | Input | Value |
   |---|---|
   | Dial MQTT topic | `zigbee2mqtt/` and the dial's friendly name, for example `zigbee2mqtt/Example Dial` |
   | Target light | `light.example_lamp` |
   | ESPHome node name | `my_lamp` |

5. Save the automation.

## Confirm it worked

1. Turn the light on.
2. Turn the dial slowly clockwise. The light gets brighter, with no steps.
3. Stop turning. The light stops when your hand stops, and does not drift
   afterwards.
4. Turn the dial counter-clockwise until the light is dim. Then turn the light
   off. Turn the dial clockwise. The light comes on at a low level.

If nothing happens, listen to the dial's MQTT topic. Each rotation message must
have `"action": "rotation_level"` and an `action_delta`. If you see
`brightness_move_up` instead, the dial is in emulate mode or z2m is not using
the converter. Only the first message after a z2m restart has no `action_delta`.

## Behaviour to expect

- Turning counter-clockwise on a light that is off does nothing.
- The glide engine never dims below brightness 1. To turn the light off, click
  the dial.
- If something else changes the light while it is gliding, that change wins.
  The next delta starts from the new level.
- A click toggles the light through bindings or z2m (`toggle`). The blueprint
  handles rotation only. Add a separate automation on `action: toggle` if the
  light is not bound to the dial.

Colour temperature uses the same blueprint. See [colour temperature](colour-temperature.md).
