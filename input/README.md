# Input module

## Current implementation

- SIO0 byte-serial register model at `1F801040h..1F80104Eh`.
- Port 1/2 selection and DSR/ACK interrupt routing to IRQ7.
- Standard digital-pad poll command with active-low button state.
- DualShock-compatible configuration mode, analog enable/disable, four stick axes, controller mode query and rumble-byte mapping configuration.
- 128 KiB memory-card image model with 128-byte sectors, blank-card initialization, image import/export, Get-ID, Read and Write commands.
- Synthetic tests cover register access, button polling, IRQ acknowledgement, sector reads, writes and readback.

## Known limitations

- Transfer/ACK timing and FIFO behavior are deterministic approximations.
- Analog-button watchdog, physical rumble output, pressure-sensitive DualShock 2 reports, multitap, SIO1 and controller hot-plug behavior are not implemented.
- `PsxMemoryCardStorage` loads/saves exact 128 KiB `.mcd` images; `PsxMemoryCardSaveSession` tracks image generations and flushes only when modified. The frontend must call `flush_if_dirty` at a safe emulation boundary; no background worker or automatic frame-loop hook is installed.\n- Memory-card directory allocation, file-chain semantics, checksums beyond the current protocol model, and BIOS memory-card services are not implemented.
