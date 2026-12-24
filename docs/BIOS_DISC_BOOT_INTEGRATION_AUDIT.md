# BIOS-to-disc boot integration audit — Phase E

## Status

This is a source-level integration audit and implementation plan. It does not claim that a BIOS image can currently be loaded, executed, or used to boot a disc.

## Verified components

- `DiscImage` opens CUE-backed images and exposes track metadata plus absolute-LBA sector reads.
- `DiscImageTrackSource` adapts a `DiscImage` to the `CdromSectorSource` interface. It can select tracks by absolute LBA, extract supported 2048-byte user-data sectors, expose selected sector headers, and provide basic TOC metadata.
- `PsxBus::set_cdrom_sector_source()` attaches a non-owning sector source to the CD-ROM controller. The source must outlive CD-ROM operations.
- `CdromController` implements a subset of command handling, including Getstat, Setloc, ReadN/ReadS, Init, GetlocL, GetTN and GetTD, sector delivery, response/data FIFOs and interrupt signaling.
- CD-ROM DMA data is exposed through the controller's data FIFO and integrated with the DMA controller.

## Regression evidence on the current branch

- A synthetic single-track MODE1/2048 CUE fixture is opened through `DiscImage`, attached through `DiscImageTrackSource`, and read through the CD-ROM PIO data FIFO; the test compares the full 2048-byte payload.
- The corresponding DMA3 path transfers 512 words into guest RAM and checks completion plus IRQ3.
- A synthetic two-track CUE exercises guest-visible `GetTN`/`GetTD`, including track 2 start MSF and lead-out MSF. The latest regression also seeks to the reported track 2 start, issues `ReadS`, and compares the delivered sector with the second-track payload.
- The multi-track TOC/sector mapping test passed GitHub Actions on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC (run 51613787811). The roadmap records this exact scope.
- A same-BIN MODE1/2048 fixture combines an explicit virtual `PREGAP` with stored `INDEX 00` and `INDEX 01`. It checks absolute LBA boundaries, confirms that virtual-gap LBAs have no backing sector, and verifies that the stored INDEX 00 and INDEX 01 LBAs return the expected BIN-sector payloads through `DiscImageTrackSource`. GCC, Clang and MSVC passed (workflow 51615710111); the parser/metadata companion test passed all three jobs (workflow 51615542843).

These are deterministic software integration regressions for selected single-session MODE1/2048 paths. The pregap fixture covers one same-BIN layout with a virtual pregap and stored INDEX 00; it does not prove general mixed-sector-size mapping, mixed-mode/multi-session support, physical-drive behavior, BIOS startup, or a retail-game boot.
- `load_psx_exe()` parses a PS-X EXE, copies its payload into guest memory, clears BSS and initializes GP/SP/FP and PC. Its documented contract explicitly excludes BIOS loading, hardware initialization and disc mounting.

## ISO 9660 parser foundation

- A pure parser now validates a 2048-byte ISO 9660 Primary Volume Descriptor (`CD001`, version 1), verifies the duplicated little-/big-endian volume fields, checks the 2048-byte logical block size, and parses the root-directory record with extent, byte length, flags and identifier.
- Synthetic tests cover valid PVD/root metadata and rejection of invalid descriptor identity, inconsistent endian copies and malformed root-directory flags.
- This is not yet a mounted filesystem: directory traversal, file-record iteration, `SYSTEM.CNF` parsing, executable path resolution and extraction of a PS-X EXE from CD sectors remain unimplemented.

## ISO 9660 discovery and extraction groundwork

The parser foundation has since been extended beyond PVD parsing:

- A bounded descriptor scan checks logical blocks LBA 16 through 271, validates `CD001` and descriptor version, skips non-PVD descriptors, and stops at the terminator.
- Directory-record search uses exact identifiers (including version suffixes such as `;1`), handles zero padding to the next 2048-byte logical block, and rejects malformed/cross-block records.
- A callback-backed extent reader reads contiguous 2048-byte user-data sectors, validates volume sequence and extent bounds, supports zero-length files, and rejects multi-extent files. Directory extents use the same bounded reader.
- `SYSTEM.CNF` parsing extracts `BOOT = cdrom:\\...` or `cdrom:/...`, trims whitespace, normalizes separators and returns a root-relative path while preserving the version suffix.
- A nested path resolver walks directory extents from the PVD root using caller-owned scratch storage and rejects a non-directory intermediate component.
- Synthetic coverage resolves a nested executable path and reads its file extent through a sector callback. The complete latest branch CI run (51619676603) passed GCC, Clang and MSVC, including tests-disabled production builds.

Scope constraints: this is a callback-driven ISO 9660 utility layer, not a mounted filesystem or a live CD-ROM integration. It currently assumes 2048-byte user-data sectors and contiguous single extents; Joliet, multi-extent files, mixed-mode/session layouts and physical drives are not claimed. `SYSTEM.CNF` parsing does not itself execute or load the referenced executable.

## Missing integration boundary

The current pieces are adapters and subsystems, not a complete boot pipeline. The following capabilities still need implementation or explicit validation:

1. **Firmware ownership and loading:** define a user-supplied BIOS file contract, accepted size/layout, mapping location and reset-vector handoff. Do not bundle copyrighted BIOS firmware.
2. **Firmware execution environment:** verify reset state, RAM/ROM mapping, scratchpad and hardware register behavior against known BIOS expectations.
3. **CD-ROM command fidelity:** complete parameter/response FIFO behavior, command status/error cases, interrupt timing, drive-ready transitions and command sequencing used by the target BIOS.
4. **Disc address semantics:** validate the controller's BCD MSF conversion and absolute-LBA convention against CUE track INDEX 00/01, pregaps, lead-out and multi-track images.
5. **DMA3 transfer path:** validate sector FIFO request gating, transfer counts, starvation/resume, completion IRQ and BIOS polling/interrupt behavior end-to-end.
6. **Executable discovery and loading:** implement the relevant filesystem/volume and executable-loading path used by the PlayStation boot process. The current PS-X EXE loader only accepts an already extracted EXE byte span.
7. **Reset and lifecycle:** define the order for attaching the disc source, resetting devices, starting firmware execution and handling disc eject/replacement without dangling non-owning pointers.
8. **End-to-end fixtures:** create legally distributable synthetic CUE/BIN fixtures and test a small homebrew disc image. Tests must verify BIOS-visible register sequences and the final guest handoff, not only isolated parser/controller behavior.

## Recommended implementation order

1. Add an explicit BIOS image parser/loader contract with strict bounds and mapping tests, while keeping firmware bytes user-supplied.
2. Add a machine boot coordinator that owns the lifetime of the opened `DiscImage` and its `DiscImageTrackSource`, attaches the source to `PsxBus`, resets devices in a documented order and initializes the CPU reset vector.
3. Close the CD-ROM command/response and MSF/LBA edge cases required by BIOS boot, with controller-level tests.
4. Validate DMA3 sector delivery and interrupt behavior using a deterministic synthetic disc.
5. Add a minimal homebrew disc fixture and implement the required filesystem/executable handoff.
6. Only then claim BIOS-to-disc boot support; separately test Resident Evil 3 with a user-provided compatible disc image and BIOS.

## Acceptance criteria

- No copyrighted BIOS or game data is committed or distributed.
- BIOS and disc inputs are supplied by the user and validated before machine startup.
- A synthetic homebrew disc boots through the same BIOS/CD-ROM/DMA path as a retail disc.
- Tests cover malformed BIOS images, missing tracks/sectors, unsupported sector modes, CD-ROM errors, DMA starvation/resume, interrupt ordering and reset/restart.
- The direct PS-X EXE loader remains a separate development/test path and is not described as BIOS boot.
