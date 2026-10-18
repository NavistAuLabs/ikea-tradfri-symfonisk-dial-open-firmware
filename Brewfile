# ikea-tradfri-symfonisk-dial-open-firmware — system deps not covered by mise.toml.
#
# The arm-none-eabi toolchain (objdump/as/ld for recon + build) comes from
# mise: `gcc-arm-none-eabi` in mise.toml — do NOT duplicate it here.
# esptool is not needed (the ESP-Prog is only the SWD probe hardware, driven
# by OpenOCD; the EFR32MG1P target has no ESP part).
#
# Install:  brew bundle --file=Brewfile

brew "open-ocd"   # SWD debug/flash of the EFR32MG1P (ESP-Prog); recon Tcl-RPC on :6666, cfg in tools/efr32-swd.cfg
