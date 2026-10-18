# How to build the firmware from source

Build the bootloader, the application and the OTA image from this repository.

## Prerequisites

- macOS (Apple Silicon or Intel) or Linux x86_64. On Linux you can use Docker
  instead (see [Build in Docker](#build-in-docker)).
- [mise](https://mise.jdx.dev/), git, Python 3, curl and unzip.
- On macOS with Apple Silicon: Rosetta. slc-cli needs an x86_64 Java runtime,
  and the fetch script installs one.

## Steps

1. Clone the repository and change into it:

   ```sh
   git clone https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware.git
   cd ikea-tradfri-symfonisk-dial-open-firmware
   ```

2. Install the ARM compiler that `mise.toml` pins:

   ```sh
   mise install
   ```

3. Fetch the Gecko SDK, slc-cli, ZAP and Simplicity Commander:

   ```sh
   tools/fetch-toolchain.sh
   ```

   The script reads each download from `deps.lock` and checks its SHA-256.
   A file with the wrong checksum stops the script. It writes into `tools/`
   and `sdk/`, which git ignores. You can run it again at any time.
4. Build the bootloader. You need it only for a first install over SWD:

   ```sh
   firmware/build-bootloader.sh
   ```

5. Build the application:

   ```sh
   firmware/build.sh
   ```

6. Package the OTA image and its index:

   ```sh
   firmware/package-ota.sh
   ```

## Confirm it worked

These files exist:

| File | Use |
|---|---|
| `build/bootloader/artifact/dial-bootloader-combined.s37` | bootloader, first install ([SWD](flash-first-install-swd.md)) |
| `build/dial/build/debug/dial.s37` | application, SWD flash |
| `build/ota/dial-v<version>.ota` | application, OTA update ([OTA](enable-ota-updates-z2m.md)) |
| `build/ota/index.json` | local z2m OTA index for that image |
| `build/ota/dial-swd-v<version>.s37` | bootloader and application in one file, first install ([SWD](flash-first-install-swd.md)); written only if the bootloader was built |

`firmware/package-ota.sh` prints the version, manufacturer code and image type.
The version comes from the `VERSION` file. If the script reports that the built
image has a different version, run `firmware/build.sh` again.

Then run the hardware-free tests:

```sh
uv run --project tools/hil/suite pytest tools/hil/suite -m t0
```

## Build in Docker

`ci/Dockerfile` supplies the operating-system packages and mise. The repository
scripts fetch everything else, as in the steps above.

1. Build the image:

   ```sh
   docker build --platform linux/amd64 -t dialfw-build -f ci/Dockerfile ci
   ```

2. Build the application and the OTA image:

   ```sh
   docker run --rm --platform linux/amd64 -v "$PWD":/work dialfw-build
   ```

3. To build the bootloader as well, give the container a command:

   ```sh
   docker run --rm --platform linux/amd64 -v "$PWD":/work dialfw-build \
     xvfb-run -a bash -c "tools/fetch-toolchain.sh && firmware/build-bootloader.sh"
   ```

The output goes to `build/` in your clone, as in a native build.

## If a download fails

Silicon Labs' download server refuses most non-browser clients. For some tools,
`deps.lock` lists a mirror after the official URL, and the script tries them in
order. If every URL for a tool fails:

1. Open the official URL from `deps.lock` in a browser and download the file.
2. Put the file in `tools/` under the file name at the end of that URL.
3. Run `tools/fetch-toolchain.sh` again. It checks the file's SHA-256 and uses it.
