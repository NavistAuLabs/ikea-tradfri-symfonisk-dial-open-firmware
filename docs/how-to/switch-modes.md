# How to switch modes

Change the dial between emulate mode (stock E1744 wire) and custom mode
(rotation-proportional wire with extra gestures). The
[README](../../README.md#two-modes) compares the two modes.

## Prerequisites

- The dial runs this firmware and is joined to Zigbee2MQTT.
- For custom mode: the external converter is installed in z2m
  (`deploy/z2m/external_converters/symfonisk-dial.mjs` in the z2m
  `external_converters/` folder, then a z2m restart).

## Steps: on the dial

1. Press and hold the back button and the dial button at the same time.
2. Keep holding. After 1 s the LED flashes slowly. After 2.5 s it flashes fast.
3. Keep holding until the LED goes solid, at 4 s. Then release both buttons.
4. Wait for the dial to reboot and rejoin. The LED goes solid for 2 s when it rejoins.
5. Continue with [Steps: in Zigbee2MQTT](#steps-in-zigbee2mqtt).

To cancel, release before the LED goes solid. The mode does not change.

Each 4 s hold toggles the mode. If you are not sure which mode the dial is in,
check its model in z2m after step 4.

The dial ignores the combination while it is pairing or leaving a network.
After a reboot, the combination works only after you release both buttons once.

## Steps: over the air

Use this when the dial is out of reach. Turn the dial first, so that it polls
and receives the write quickly.

- **From custom mode:** publish to `zigbee2mqtt/<dial>/set`:

  ```json
  {"set_mode": 0}
  ```

- **From emulate mode:** z2m's built-in E1744 definition has no `set_mode`
  converter and drops `{"set_mode": 1}` without an error. Publish a raw write to
  `zigbee2mqtt/<dial>/1/set` instead:

  ```json
  {"write":{"cluster":64512,"payload":{"8":{"value":1,"type":32}},"options":{"manufacturerCode":4098}}}
  ```

The LED goes solid and the dial reboots. Then continue below.

## Steps: in Zigbee2MQTT

1. Open the dial's page in the z2m frontend.
2. Select **Interview**. z2m keeps the old model until it interviews the dial again.
3. If the dial changed from emulate to custom mode, also select **Configure**
   once. This binds the scene and colour clusters to the coordinator. An
   interview alone does not change the bindings of a known device.

## Confirm it worked

| Mode | z2m model | Turn the dial and z2m publishes |
|---|---|---|
| Emulate | `SYMFONISK Sound Controller` (IKEA of Sweden) | `brightness_move_up` or `brightness_move_down`, then `brightness_stop` |
| Custom | `SYMFONISK Dial Custom` (NavistAuLabs) | `rotation_level` with `action_position`, `action_seq` and `action_delta` |

The first rotation frame after a z2m restart has no `action_delta`. The
converter uses it as the starting point.

If the LED flashes fast for about 0.5 s instead of going solid, the dial could
not save the new mode. The mode did not change, and the dial does not reboot.
Try again.
