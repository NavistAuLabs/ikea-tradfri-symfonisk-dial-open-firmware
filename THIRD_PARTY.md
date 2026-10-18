# Third-party components

The MIT license in [`LICENSE`](LICENSE) covers the sources in this repository
only. It does not cover any component listed here. Each component keeps its own
license.

## Silicon Labs Gecko SDK and EmberZNet

The firmware builds against the Silicon Labs Gecko SDK, which includes the
EmberZNet Zigbee stack. The SDK is licensed under the Silicon Labs Master
Software License Agreement.

- This repository does not contain the SDK. The build fetches it at build time.
- Released firmware images link Silicon Labs libraries. Those parts of an image
  stay under the Silicon Labs license.
- Read the Silicon Labs license before you redistribute a firmware image you
  built.

## Files derived from the Silicon Labs Z3Switch sample

`firmware/dial/main.c`, `firmware/dial/app.c`, `firmware/dial/dial.slcp` and
`firmware/dial/config/zcl/zcl_config.zap` are derived from the Silicon Labs
Z3Switch sample application. `main.c`, `app.c` and `dial.slcp` keep their
Silicon Labs MSLA banners. Those files stay under the Silicon Labs license, not
the MIT license. `zcl_config.zap` is JSON and carries no banner; treat it the
same way.

## Silicon Labs tools

- `slc-cli` (the Silicon Labs Configurator) and Simplicity Commander are Silicon
  Labs tools. The build fetches them. This repository does not contain them.
- The Linux builds of `slc-cli` and Simplicity Commander come from a
  third-party mirror, pinned by sha256 in `deps.lock`. This repository does not
  redistribute them.
- Silicon Labs licenses these tools. Read their terms before you redistribute
  them.

## ZAP

ZAP (the ZCL Advanced Platform) generates the Zigbee cluster configuration.
ZAP is licensed under Apache-2.0. The build fetches it.

## ARM GNU toolchain

The build uses the ARM GNU toolchain (`arm-none-eabi-gcc` and related tools).
The build fetches it. This repository does not contain it. The toolchain is
licensed under the GNU licenses that ship with it.

## IKEA firmware

This repository does not contain IKEA firmware, flash dumps, or keys.

- Do not contribute IKEA firmware images, flash dumps, or network keys.
- Do not commit them to a branch or attach them to an issue or pull request.
- If you find such material in the repository, report it as described in
  [`SECURITY.md`](SECURITY.md).
