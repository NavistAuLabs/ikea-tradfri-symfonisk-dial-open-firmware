# How to change colour temperature with the dial

Press the dial button and turn to make the light warmer or cooler. This works in
custom mode only.

## Prerequisites

- Smooth dimming is set up: the dial in custom mode, the ESPHome glide package
  on the light, and the `symfonisk_custom_glide` blueprint
  ([smooth dimming](smooth-dimming-home-assistant.md)). The same blueprint
  forwards colour temperature.
- The light supports colour temperature. The glide engine limits the result to
  the light's own minimum and maximum mireds.

## Steps

1. Turn the light on. The blueprint ignores colour-temperature turns while the
   light is off.
2. Press the dial button and keep it pressed.
3. Start to turn within 500 ms of pressing:
   - Turn clockwise to make the light warmer.
   - Turn counter-clockwise to make the light cooler.
4. Release the button. The next turn without the button changes brightness again.

If you hold the button longer than 500 ms before you turn, the dial sends a
`hold` gesture instead. Turns during that press then do nothing. Release and
try again.

## Confirm it worked

- On the dial's MQTT topic, each turn publishes `"action": "rotation_ct"` with an
  `action_delta` in mireds. Positive values are warmer.
- The light's colour temperature changes smoothly, with no steps.
- No `hold` or `hold_release` message appears for that press.

## Change the sensitivity

The default is 4 mireds per encoder count (`ct_gain_x16` = 64), with
acceleration up to 2× on fast turns (`ct_accel_max_x10` = 20). To change them,
publish to `zigbee2mqtt/<dial>/set`, for example:

```json
{"ct_gain_x16": 96}
```

Turn the dial once so that it polls and receives the write. All knobs are in the
[configuration table](../reference/wire-protocol.md#configuration-attributes-cluster-0xfc00-server).
