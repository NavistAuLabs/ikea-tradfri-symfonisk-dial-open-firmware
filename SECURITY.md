# Security policy

## Supported versions

The most recent minor release gets security fixes. This project has no
long-term support branches.

## Report a vulnerability

Report vulnerabilities privately with GitHub private vulnerability reporting.
Open the Security tab of this repository and select Report a vulnerability.
Do not open a public issue for a vulnerability.

Include the firmware version, the mode (emulate or custom), the Zigbee2MQTT
version, and the effect you can demonstrate. Expect an acknowledgement within
seven days.

## What is in scope

- The firmware OTA path. This includes the OTA image format, the image
  verification, and the OTA index that Zigbee2MQTT reads. An example is an image
  that the dial accepts but that was not built by this project's tooling.
- The Zigbee2MQTT converter. This includes any input from the dial or from the
  network that makes the converter publish wrong state, crash, or run
  unintended code.
- Any committed secret, network key, flash dump, or IKEA firmware image.

## What is out of scope

- Physical access to the dial. A person with SWD access can read and rewrite the
  flash. This is a property of the hardware.
- Vulnerabilities in the Silicon Labs SDK or in IKEA's stock firmware. Report
  those to the vendor.
- Vulnerabilities in Zigbee2MQTT or Home Assistant. Report those to their
  projects.
