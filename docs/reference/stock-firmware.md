# Stock firmware reference: IKEA 24.4.5 OTA install path

How the stock IKEA 24.4.5 application on the ICC-A-1 dial downloads and installs
an OTA image, and why it will not install ours. This is why the first install of
this firmware is over SWD.

RE target: a dump of the stock dial's 256 KiB internal flash (24.4.5 app, Gecko
main bootloader 1.4.2 and its tables). Tooling: Ghidra, arm-none-eabi-objdump,
python3. No hardware was touched for the static analysis.

## Summary

| Question | Answer |
|---|---|
| Does 24.4.5 install a plain Zigbee OTA image carrying only a GBL? | No. It requires IKEA sub-elements `0xffbe` (RAM installer stub) and `0xffbf` (signature) alongside the GBL. |
| What is `0xffbf`? | An ECDSA-P256 signature (`r‖s`) over SHA-256 of the staged sub-elements, including the whole GBL. |
| Who verifies it? | The `0xffbe` stub, running from RAM after reset, using the EFR32 CRYPTO engine and a public key embedded in the stub (IKEA's signing key, not device-specific). |
| Do the Gecko bootloader's capabilities enforce signing? | No. The gate is one layer up, in IKEA's app and stub. |
| Can a hybrid (IKEA stub + signature, our GBL) pass? | No: the digest differs, verification fails, the stub writes the FAIL token and the stock app boots. Bench-confirmed: download OK, verify fails, stock kept, no brick. |
| Can we forge a passing image? | No — that needs IKEA's private key. |
| Consequence | The OTA path is closed to foreign firmware. Takeover is by SWD flash; after that our own bootloader and OTA client handle updates. |

The bootloader capability bits looked permissive, and that one fact was once taken
as proof that OTA takeover would work. It cost four ~95-minute takeover runs before
this decompile ([M17](../explanation/lessons.md#m17)).

## Install path detail

The stock 24.4.5 app does **not** install a plain Zigbee-OTA image that carries only
the GBL (sub-element tag `0x0000`). Its install routine **requires two extra IKEA
manufacturer sub-elements — tag `0xffbe` (an ~11 KB RAM-resident installer stub) and
tag `0xffbf` (a 64-byte signature/metadata blob) — in addition to the GBL.** The real
app-flash is gated behind IKEA's own verification of those sub-elements, not left to
the Gecko bootloader's own policy. Our takeover image carried only tag `0x0000`, so the
install dispatcher records failure and reboots into the old app; the download slot is
left to be reclaimed by the storage driver. The "stuck in WFI, buttons dead" state seen
on the bench is the self-reset spin loop (below) hanging when SYSRESETREQ doesn't take.

### The images (OTA sub-element tables)

Parsed from the raw `.ota` files (magic `0x0BEEF11E`, header len 0x38):

| image | tag 0x0000 (GBL) | tag 0xffbf | tag 0xffbe | APPINFO ver | OTA hdr string |
|---|---|---|---|---|---|
| IKEA `tradfri-dimmer-24.4.5.ota` | 203384 B | 64 B | 11170 B | `0x24040005` | `GBL GBL_tradfri_dimmer` |
| ours `dial-takeover.ota` | 204780 B | — absent — | — absent — | `0x25000000` | `SYMFONISK Dial Custom takeover` |

- The tag `0xffbe` body begins with a Cortex-M vector table targeting RAM → a
  **RAM-resident flasher/installer stub**.
- The tag `0xffbf` body is a 64-byte blob → signature/metadata.
- `fileVersion` in the OTA header: ours > IKEA (passes the "newer image" test); manuf
  and imageType match (passes the query gate). Those are **not** the blocker.

The 2.1.024 `.ota` is a completely different, legacy IKEA format (magic `0x5349474e`
"SIGN", one tag, embedded IEEE) — not comparable to the modern `0x0BEEF11E`/GBL scheme,
so "2.1.024 installed the same kind of image" does not hold at the byte level; treat the
2.1.024 success as a different code path.

### Bootloader tables

The Gecko main bootloader is v1.4.2 with an app space of `0x4000..0x40000`. Its
capability word advertises has-storage but **no signature-enforce bits**, so the Gecko
layer itself does not require signed images. The bootloader exposes the usual storage
functions (slot read/write/erase, `setImagesToBootload`/`getImagesToBootload`, image
parse/verify helpers).

Note: the app **never** calls the bootloader's GBL verify/getImageInfo helpers — it does
not use the Gecko parser to validate the app image. It only arms the bootload list
(`setImagesToBootload`) and reads slot info. Verification is IKEA-custom.

### Download-finish → install → reboot flow

1. **Download-finish policy.** On a finished download the app checks that the GBL tag
   `0x0000` is present, then consults a policy stub that always returns "install" and
   calls the install trigger. (Ours has the GBL, so this stage passes.)
2. **Install trigger.** The IKEA-patched `bootloader_rebootAndInstall` arms the Gecko
   bootload list (`setImagesToBootload`) and then calls IKEA's custom staging path with
   an install code — that custom path is the real gate.
3. **IKEA install dispatcher (the decision).** On the install code the dispatcher:
   - stages tag `0xffbe` (copies the installer stub to a fixed external-flash region,
     read-back verified) — this **requires tag `0xffbe` to be present**;
   - verifies that all three tags `{0x0000, 0xffbe, 0xffbf}` are present and, only then,
     writes a small metadata/locator record to external flash;
   - if both succeed it sets the INSTALL-READY boot token; otherwise it sets the FAIL
     token.
4. **Reset.** The dispatcher writes the retained boot token (with its magic companion
   word), issues a memory barrier and `SYSRESETREQ`, then spins in an infinite loop.
   **This spin is the observed "WFI, buttons dead": a failed or blocked reset on the SWD
   bench never leaves the loop.**
5. **Post-reset launcher.** Early in boot the app reads the retained token; only if it is
   the INSTALL-READY value and the staged region looks like the stub does it jump into the
   staged RAM stub. Otherwise it falls through and boots the stock 24.4.5 app.

So the stub, once launched, is what drives the install; but the actual GBL program-to-flash
is performed by the Gecko bootloader (armed earlier), gated behind the stub's success
token — see ["Does the stub flash?"](#does-the-stub-parse-the-gbl--flash) below. Our image
sets the FAIL token, so the launcher is skipped and the stock app boots.

### Decision logic (summary)

- On download-finish: require the GBL tag; the policy stub always says install.
- On install: arm the Gecko bootload list, then require that tag `0xffbe` stages
  successfully **and** that all three tags `{0x0000, 0xffbe, 0xffbf}` are present. If so,
  set the install-ready token; otherwise set the fail token. Write the token, reset, spin.
- On boot: if the token is install-ready and the staged region looks like the stub, jump
  into the stub (which drives the verified install); otherwise boot the stock app. **Ours
  lands here.**

### Which input our image fails, and what it must carry

- **Failing check:** staging tag `0xffbe` — that OTA sub-element is **absent** in our
  takeover image. Reinforced by the three-tag presence check `{0x0000, 0xffbe, 0xffbf}`,
  which must pass before any install metadata is written.
- **To pass, the offered `.ota` must contain**, alongside the GBL (tag `0x0000`):
  1. tag `0xffbe` — the IKEA installer/flasher stub (a RAM image), and
  2. tag `0xffbf` — the 64-byte signature/metadata blob.
  These are IKEA-proprietary and the `0xffbf` blob is a signature over the payload; they
  cannot be copied or relabelled without IKEA's signing key.
- **Consequence for strategy:** a bare GBL under IKEA identity is structurally
  un-installable by 24.4.5 OTA, because the install is gated on IKEA's signature-verifying
  stub. The stock firmware refuses unsigned images; the first install of this firmware is
  therefore over SWD, after which our own bootloader and OTA client take over updates.

### Confidence

- HIGH: install requires tags `0xffbe`+`0xffbf`; our image lacks them; this sets the FAIL
  token not the install-ready token; the launcher then boots the stock app. (Direct decomp
  of the dispatcher, stager, three-tag check and launcher; tag presence confirmed in both
  `.ota` files.)
- HIGH: the self-reset spin loop explains the WFI/dead-button hang.

### Unresolved

- Exact semantics of how the tag-`0xffbe` stub programs the GBL and whether it validates
  the GBL APPINFO/version.
- Which component erases the download slot after the failed install (likely the
  ota-storage init "delete partial/failed download" on the next boot).
- The app also holds its own `ApplicationProperties.version`; not shown to participate in
  the install decision (no version compare against the GBL APPINFO was found on the install
  path), but not exhaustively ruled out.

## The 0xffbe installer stub and 0xffbf

RE of the *extracted* tag-`0xffbe` body (~11 KB) and the 64-byte tag-`0xffbf` blob from
`tradfri-dimmer-24.4.5.ota`. The stub was loaded into Ghidra as raw ARM Cortex code at its
RAM base; its vector targets were force-disassembled and its functions decompiled.

### What 0xffbf is, and who verifies it

**0xffbf is an ECDSA P-256 signature (`r‖s`, 32+32 B).** The *app* never verifies it — the
app side only checks that the three tags `{0x0000, 0xffbe, 0xffbf}` are *present* and writes
a small locator record (offset/length per tag) to external flash; it does no hashing.
**All cryptographic verification is done by the RAM stub**, post-reset.

The stub's embedded build strings show it was compiled from an ECDSA implementation over
EFR32 em_crypto/em_cmu/em_emu. Primitives identified in the stub body:

- NIST **P-256** curve constants embedded (the only on-curve generator window is present).
- The EFR32 Series-1 **hardware CRYPTO engine** (its MMIO base is referenced; the flash
  controller base is not referenced anywhere in the stub).
- **SHA-256** (context init / update / finalize producing a 32-byte digest).
- An **ECDSA-P256 verify** call that returns success or one of the standard bad-arg /
  pubkey-not-on-curve / bad-signature codes.

### Over which bytes (the hash input)

The verifier reads the locator record from external flash, inits SHA-256, then loops the
staged sub-elements reading each **in full, in fixed-size chunks**, feeding SHA update; the
~203 KB GBL (tag `0x0000`) is hashed in its entirety. It then finalizes the 32-byte digest,
loads the 64-byte signature split into `r‖s`, and calls the ECDSA verify. **The signature
therefore authenticates the GBL (and stub) payload, not merely the stub.**

### Algorithm and the key

ECDSA-P256 / SHA-256 via the hardware CRYPTO engine. **A public key is embedded as a
constant in the stub**. It is **not** in the device userdata/lock-bits page (a
dump of the stock userdata page was scanned — no key material) and is not device-specific —
it is IKEA's firmware-signing key.

### Does the stub parse the GBL / flash?

**No.** No GBL/APPINFO/version/productId parse, no decompressor (only em_crypto/cmu/emu
code), and — decisively — **no flash-controller code: the stub cannot program internal
flash.** It treats every sub-element as an opaque byte stream to hash. Its main flow is:
clock init, then SHA-256 + ECDSA-P256 verify over the staged elements, then write the
install-ready token on success or the fail token on failure, then barrier and reset.

The stub runs from RAM with the stock app intact in internal flash; verify strictly
precedes the token write; on failure it leaves the same fail token the app treats as a
failed install → stock app boots. Because the stub contains no flash-write code, **the
actual GBL program-to-flash is performed by the Gecko bootloader** (armed earlier via
`setImagesToBootload`), gated behind the stub's success token. This is the evidence that
resolves the apparent "stub performs the flash" reading earlier in the doc: the stub drives
and authorises the install, the Gecko bootloader does the programming.

### Verdict for a hybrid (IKEA 0xffbe+0xffbf unchanged, our GBL in tag 0x0000)

**Fails verification safely — stock app kept. HIGH confidence, no brick.** Our GBL differs
from the bytes IKEA signed, so the SHA-256 digest differs and the ECDSA verify of the
unchanged `0xffbf` against IKEA's embedded key fails → fail token → stock boots. The stub
has no flash-erase/-write capability, so it cannot brick by erasing-before-verify, and it
runs from RAM leaving internal flash untouched. We cannot forge a passing `0xffbf` (no IKEA
private key), so the OTA path is structurally closed to a hybrid; SWD remains the viable
takeover. A hybrid run on the bench later confirmed this outcome.
