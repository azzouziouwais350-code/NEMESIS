# BIOS-to-disc boot integration audit — Phase E

## Status

This is a source-level integration audit and implementation plan. It does not claim that a BIOS image can currently be loaded, executed, or used to boot a disc.

## Verified components

- `DiscImage` opens CUE-backed images and exposes track metadata plus absolute-LBA sector reads.
- `DiscImageTrackSource` adapts a `DiscImage` to the `CdromSectorSource` interface. It can select tracks by absolute LBA, extract supported 2048-byte user-data sectors, expose selected sector headers, and provide basic TOC metadata.
- `PsxBus::set_cdrom_sector_source()` attaches a non-owning sector source to the CD-ROM controller. The source must outlive CD-ROM operations.
- `CdromController` implements a subset of command handling, including Getstat, Setloc, ReadN/ReadS, Init, GetlocL, GetTN and GetTD, sector delivery, response/data FIFOs and interrupt signaling.
- The controller retains up to two unrequested 2048-byte sectors in a bounded decoder queue. If more sectors arrive before BFRD service, it discards the oldest unrequested entry without raising a synthetic overrun interrupt; a sector already promoted into the BFRD data FIFO remains stable. This is an explicit software approximation, not a measured physical buffer size.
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
- The ISO helpers are not a mounted filesystem, but now provide bounded directory traversal, `SYSTEM.CNF` parsing, executable path resolution and extraction of a PS-X EXE into caller-owned storage.

## ISO 9660 discovery and extraction groundwork

The parser foundation has since been extended beyond PVD parsing:

- A bounded descriptor scan checks logical blocks LBA 16 through 271, validates `CD001` and descriptor version, skips non-PVD descriptors, and stops at the terminator.
- Directory-record search uses exact identifiers (including version suffixes such as `;1`), handles zero padding to the next 2048-byte logical block, and rejects malformed/cross-block records.
- A callback-backed extent reader reads contiguous 2048-byte user-data sectors, validates volume sequence and extent bounds, supports zero-length files, and rejects multi-extent files. Directory extents use the same bounded reader.
- `SYSTEM.CNF` parsing extracts `BOOT = cdrom:\\...` or `cdrom:/...`, trims whitespace, normalizes separators and returns a root-relative path while preserving the version suffix.
- A nested path resolver walks directory extents from the PVD root using caller-owned scratch storage and rejects a non-directory intermediate component.
- Synthetic coverage resolves a nested executable path and reads its file extent through a sector callback. The complete latest branch CI run (51619676603) passed GCC, Clang and MSVC, including tests-disabled production builds.

Scope constraints: this is a callback-driven ISO 9660 utility layer, not a mounted filesystem or a complete CD-ROM-controller boot sequence. The direct loader consumes the `CdromSectorSource` abstraction; the current end-to-end handoff test uses a synthetic source rather than a real CUE/BIN `DiscImageTrackSource` fixture. It assumes 2048-byte user-data sectors and contiguous single extents; Joliet, multi-extent files, mixed-mode/session layouts and physical drives are not claimed.

## Direct disc-to-PS-X EXE handoff (not BIOS boot)

- `read_iso9660_boot_executable()` now composes PVD scanning, root-directory lookup of `SYSTEM.CNF;1` (with unversioned fallback), bounded config extraction, BOOT-path resolution and executable-extent reading.
- `load_psx_exe_from_disc()` selects a caller-specified data track through `CdromSectorSource::get_track_start_lba()`, maps ISO-relative sector addresses to absolute disc LBAs, uses caller-owned bounded buffers, then invokes the existing PS-X EXE loader against `PsxBus`.
- A synthetic `CdromSectorSource` fixture exercises PVD → SYSTEM.CNF → BOOT file → PS-X EXE → RAM/CPU handoff and executes a small test program. Negative tests cover a missing track and an undersized executable buffer without changing CPU state. GCC, Clang and MSVC passed the full test and tests-disabled production-build matrix in workflow 51621755611.
- This is a direct development handoff. It bypasses BIOS firmware startup, BIOS file-system routines and the BIOS-visible CD-ROM/DMA boot sequence. It must not be described as BIOS boot or retail-game compatibility.

## Missing integration boundary

The current pieces are adapters and subsystems, not a complete boot pipeline. The following capabilities still need implementation or explicit validation:

1. **Firmware ownership and loading:** define a user-supplied BIOS file contract, accepted size/layout, mapping location and reset-vector handoff. Do not bundle copyrighted BIOS firmware.
2. **Firmware execution environment:** verify reset state, RAM/ROM mapping, scratchpad and hardware register behavior against known BIOS expectations.
3. **CD-ROM command fidelity:** complete parameter/response FIFO behavior, command status/error cases, interrupt timing, drive-ready transitions and command sequencing used by the target BIOS.
4. **Disc address semantics:** validate the controller's BCD MSF conversion and absolute-LBA convention against CUE track INDEX 00/01, pregaps, lead-out and multi-track images.
5. **DMA3 transfer path:** validate sector FIFO request gating, transfer counts, starvation/resume, completion IRQ and BIOS polling/interrupt behavior end-to-end.
6. **BIOS-mediated executable loading:** direct ISO discovery and PS-X EXE loading now exist as a development bypass. Implement the firmware-mediated file-loading path and validate the same operation through BIOS-visible CD-ROM/DMA behavior.
7. **Reset and lifecycle:** define the order for attaching the disc source, resetting devices, starting firmware execution and handling disc eject/replacement without dangling non-owning pointers.
8. **End-to-end fixtures:** extend the synthetic sector-source handoff test to a real CUE/BIN → DiscImageTrackSource → CD-ROM/DMA machine fixture. Then test a small homebrew disc through BIOS-visible register sequences and final guest handoff.

## Recommended implementation order

1. Add an explicit BIOS image parser/loader contract with strict bounds and mapping tests, while keeping firmware bytes user-supplied.
2. Add a machine boot coordinator that owns the lifetime of the opened `DiscImage` and its `DiscImageTrackSource`, attaches the source to `PsxBus`, resets devices in a documented order and initializes the CPU reset vector.
3. Close the CD-ROM command/response and MSF/LBA edge cases required by BIOS boot, with controller-level tests.
4. Validate DMA3 sector delivery and interrupt behavior using a deterministic synthetic disc.
5. Validate the direct ISO-to-PS-X EXE handoff through a real CUE/BIN DiscImageTrackSource fixture; keep it separate from BIOS startup.
6. Only then claim BIOS-to-disc boot support; separately test Resident Evil 3 with a user-provided compatible disc image and BIOS.

## Boot-session lifecycle audit

A follow-up source inspection of `PsxBootMachine` confirms the current
ownership and sequencing contract:

- `load_bios_rom()` only publishes the ROM mapping and sets the session flag;
  it does not reset the CPU or start execution. Callers must explicitly invoke
  `reset_for_bios_boot()` before expecting the CPU to begin at the BIOS vector.
- `reset_for_bios_boot()` rejects a missing BIOS, resets the device set,
  reattaches the mounted disc source when present, and then calls
  `CpuState::reset_to_bios_entry()`. This is a deterministic software reset
  sequence, not yet a hardware-validated reset sequence.
- `insert_disc()` opens the candidate CUE before detaching the current source.
  An open failure therefore leaves the currently mounted image and adapter
  intact. On success, it detaches the old non-owning source, resets devices,
  replaces the image, reconstructs the adapter against the stable image
  member, and reattaches it.
- `eject_disc()` detaches the source before resetting devices and replacing
  the image with an empty object. The destructor also detaches the source
  before member teardown.
- `unload_bios_rom()` resets the CPU before unmapping the BIOS. It does not
  eject the disc; media ownership and firmware ownership are separate.
- `step()` delegates directly to `step_instruction()`. It does not enforce
  that a BIOS is loaded or that `reset_for_bios_boot()` has been called.
  This keeps the machine usable for direct EXE/test execution, but places
  startup sequencing on the caller. A future frontend must model an explicit
  boot-session state rather than treating `bios_loaded()` as proof that the
  machine is running firmware.

These are source-level lifecycle findings. Existing synthetic tests cover
transactional insertion, failed replacement, eject, unload and BIOS-vector
fetch. They do not validate concurrent media changes during execution,
real firmware startup, or hardware reset ordering.

## Acceptance criteria

- No copyrighted BIOS or game data is committed or distributed.
- BIOS and disc inputs are supplied by the user and validated before machine startup.
- A synthetic homebrew disc boots through the same BIOS/CD-ROM/DMA path as a retail disc.
- Tests cover malformed BIOS images, missing tracks/sectors, unsupported sector modes, CD-ROM errors, DMA starvation/resume, interrupt ordering and reset/restart.
- The direct PS-X EXE loader remains a separate development/test path and is not described as BIOS boot.


## User-supplied BIOS ROM mapping foundation

The PS1 bus now accepts a caller-provided BIOS image of exactly 512 KiB through `PsxBus::load_bios_rom()`. The bus copies the image into lazily allocated storage, so the caller may release its input buffer after a successful load. This avoids adding 512 KiB to every bus instance when no BIOS is loaded. The ROM is exposed as read-only data at physical `0x1FC00000–0x1FC7FFFF`, including the KSEG1 reset-vector alias `0xBFC00000–0xBFC7FFFF`. Byte, halfword and word reads use little-endian assembly; writes to the ROM window are rejected. `unload_bios_rom()` disables the mapping without bundling or distributing firmware.

Synthetic bus tests cover wrong-size rejection without publishing a partial image, successful 512 KiB loading, byte/halfword/word reads, the first and final ROM bytes, KSEG1 aliasing, write protection and unload behavior. The first CI attempt using an inline 512 KiB array caused a test-process stack overflow; the implementation was changed to lazily allocated vector storage, with failure-safe replacement and release on unload. The corrected implementation passed GitHub Actions workflow `51624712879` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. The follow-up KSEG0 alias regression passed all three jobs in workflow `51625343035`; the subsequent roadmap documentation commit also passed all three jobs in workflow `51625908208`.

**Scope boundary:** this is ROM storage and address decoding only. It does not initialize the R3000A reset state, execute BIOS instructions, validate firmware checksums/revisions, or boot a disc through BIOS-visible CD-ROM/DMA services. The direct ISO-to-PS-X EXE development handoff remains separate.


## BIOS ROM boundary and replacement regressions

The bus decoder now treats any halfword or word read that begins inside the BIOS ROM window but extends beyond its end as unmapped. This prevents a malformed access from falling through into another memory region. Regression coverage includes the final ROM byte, a word ending exactly at the final byte, and halfword/word accesses that cross the boundary. A failed wrong-size replacement is also verified not to disturb an already-loaded BIOS image.


The subsequent alias regression adds explicit reads through KSEG0 `0x9FC00000` in addition to the physical and KSEG1 windows. The test verifies both byte and word values against the same synthetic ROM image. Commit `27fd1c093cae4f403c9d92aa180bbcd4ea3ca038` passed all three GitHub Actions jobs in workflow `51625343035`. This confirms the tested address aliases only; it does not extend the boot-execution scope described above.


## R3000A BIOS-entry reset profile

A first, deliberately narrow reset profile is now implemented as
`CpuState::reset_to_bios_entry()`:

- PC starts at `0xBFC00000`, the documented reset/BIOS entry vector.
- The next sequential PC is initialized to `0xBFC00004` for this interpreter's
  explicit PC/next-PC model.
- COP0 Status is initialized with BEV (bit 22) set and the other bits clear.
  Sony's hardware reference states that BEV is set and TS is clear at reset,
  while the remaining Status fields are undefined. Clearing those undefined
  fields is a deterministic emulator policy, not a claim about their physical
  power-on values.
- COP0 PRId is initialized to `0x00000002`, matching the PS1 R3000A profile
  used by PCSX-Reloaded. This is a compatibility reference, not a substitute
  for revision-specific hardware measurement.
- All general registers, HI/LO, pending operations, write-buffer entries,
  continuation state, pipeline observer state and scheduler ledger are reset
  through the existing `reset()` path before the bootstrap values are applied.

**Source discrepancy:** PCSX-Reloaded uses Status `0x10900000` and comments it
as a bootstrap profile, but that value does not set the BEV bit position shown
in Sony's hardware reference. This implementation follows the documented BEV
bit position instead of copying that emulator constant. The exact undefined
reset bits and console-specific PRId revision remain subject to hardware-level
validation.

References:
- Sony PlayStation Hardware reference, Status Register/reset description:
  https://psx.arthus.net/docs/psone_hardware.pdf#page=22
- Sony PlayStation Hardware reference, exception/reset vector:
  https://psx.arthus.net/docs/psone_hardware.pdf#page=23
- PCSX-Reloaded reset profile (comparison only):
  https://sources.debian.org/src/pcsxr/1.9.94-4/libpcsxcore/r3000a.c

The regression in `tests/test_cpu_state.cpp` verifies the BIOS entry PC,
sequential PC, BEV-only Status policy, PRId profile and clearing of prior CPU
execution state. This is CPU reset-state preparation; it does not yet execute
the BIOS or initialize/reset the complete PS1 device set.

## Cross-platform validation of the CPU BIOS-entry profile

The reset-profile implementation and its regression test were committed in
`d1493c29a76f560b7a13c36763bd03fe6e7960a6`. GitHub Actions workflow
`51627119744` completed successfully on all three configured environments:

- Ubuntu / Clang: configure, build, test, tests-disabled production configure
  and production build succeeded.
- Ubuntu / GCC: configure, build, test, tests-disabled production configure
  and production build succeeded.
- Windows / MSVC: configure, build, test, tests-disabled production configure
  and production build succeeded.

This evidence validates compilation and the automated regression suite for
the current reset-profile change. It does not validate reset electrical state
on physical PS1 revisions, BIOS firmware compatibility, device-wide reset
ordering, or BIOS-mediated disc boot.


## BIOS reset-vector instruction-fetch smoke test

The latest Phase E regression extends reset-profile validation through the real
CPU instruction-fetch/execution path. tests/test_mips_bus_execution.cpp
constructs a synthetic 512 KiB BIOS image, places a single ADDIU r1, r0, 42
instruction at ROM offset zero, loads it with PsxBus::load_bios_rom(), calls
CpuState::reset_to_bios_entry(), and executes one interpreter instruction.
The assertions verify that r1 receives 42 and that PC/next-PC advance to
0xBFC00004 / 0xBFC00008.

Commit: acace151d03ce3af853592fde3276172186d298e.

GitHub Actions workflow 51628138258 completed successfully on all three
configured environments:

- Ubuntu / Clang: configure, build, tests and tests-disabled production build.
- Ubuntu / GCC: configure, build, tests and tests-disabled production build.
- Windows / MSVC: configure, build, tests and tests-disabled production build.

This proves the synthetic BIOS mapping, reset-vector fetch and one-instruction
execution path work together in the tested software configuration. It does
not validate a real BIOS firmware image, BIOS startup routines, device-wide
reset sequencing, CD-ROM/DMA firmware services, or BIOS-mediated disc boot.
The existing direct ISO-to-PS-X EXE loader remains a separate development
bypass and must not be conflated with this smoke test.

## Next executable boot milestone: synthetic firmware-driven disc handoff

The next Phase E implementation should be a bounded synthetic-firmware integration test, not a claim that the retail Sony BIOS has already been validated. It should use the existing `PsxBootMachine` entry path and a synthetic 512 KiB BIOS image whose guest MIPS program performs the boot-facing work through guest-visible registers:

1. Start only after a user-supplied BIOS image has been accepted and `reset_for_bios_boot()` has placed the CPU at `0xBFC00000`.
2. Issue CD-ROM initialization and status/interrupt polling through the MMIO interface; do not let the test harness directly invoke CD-ROM controller commands after guest execution begins.
3. Read the ISO descriptor and the directory sectors needed to resolve `SYSTEM.CNF`, then read the configured boot executable sectors using the guest-visible CD-ROM data path and DMA3.
4. Verify the transferred bytes in guest RAM, including the executable header, load address, entry point and payload; then transfer control to the loaded test executable using guest instructions.
5. Have the test executable publish a deterministic completion marker in RAM. The harness may advance the shared clock and inspect that marker, but must not perform the guest's disc discovery, data transfer, executable loading or jump itself.
6. Add negative cases for absent media, missing sectors, malformed `SYSTEM.CNF`, invalid executable ranges, CD-ROM error IRQ and DMA starvation/recovery.

This test would prove the BIOS-entry → guest MMIO → CD-ROM → DMA3 → guest RAM → executable handoff software path with synthetic firmware. It would still not prove compatibility with retail BIOS revisions, physical console timing, mixed-mode discs or a complete Resident Evil 3 boot. The existing direct ISO loader remains a separate host-side development path and must not be used by this test.


## Synthetic BIOS guest DMA3 interrupt delivery and acknowledgement

The synthetic BIOS guest regression in tests/test_psx_exe_loader.cpp now extends the earlier PVD DMA3 transfer check with an interrupt round-trip:

- Guest MIPS code enables the DMA3 source in I_MASK and configures the DMA3 interrupt in DICR before starting the transfer.
- The host advances the shared device clock so the CD-ROM sector is delivered and DMA3 completes. This clock advancement is test scheduling; the host does not program the guest's DMA registers or copy the sector into RAM.
- After the DMA3 interrupt is pending, the test enables COP0 IEc/IM2 and verifies exception entry at the synthetic BIOS general vector with EPC pointing at the guest's next instruction.
- The synthetic handler captures COP0 Cause, acknowledges only DMA3 through I_STAT, executes RFE and returns to the guest instruction stream.
- The guest then reads back DMA3 CHCR/DICR/I_STAT. The test checks the PVD payload in guest RAM, the captured Cause.IP2 bit, DMA completion, and cleared controller interrupt state.

The code state containing this regression passed GitHub Actions workflow 51664167573 on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests and tests-disabled production builds.

**Boundary:** this proves the selected synthetic IRQ/DMA path, not retail BIOS behavior. The guest still reads only the PVD sector in this test. It does not yet traverse the ISO root directory, read or parse SYSTEM.CNF, transfer the configured PS-X EXE through guest-issued DMA3, or jump to the loaded executable. The direct host-side load_psx_exe_from_disc() path remains separate and is not evidence of BIOS-mediated boot.


## Guest-driven SYSTEM.CNF sector delivery

The synthetic BIOS guest sequence now continues after its PVD and root-directory reads and issues a third CD-ROM ReadS + DMA3 transaction for ISO LBA 21, the fixture's SYSTEM.CNF sector. The guest programs Setloc, ReadS, the data-request register and DMA3 destination/count/start registers itself; the host only drains command responses and advances the shared device clock. The regression compares the complete 2048-byte DMA destination against the fixture's SYSTEM.CNF sector.

**Boundary:** this proves guest-driven retrieval of the SYSTEM.CNF sector, not directory-record traversal or configuration parsing by guest firmware. The synthetic BIOS still does not resolve the BOOT path, fetch the referenced PS-X EXE through DMA3, or jump to its entry point. The direct host-side ISO loader remains a separate development path. The new test commit is `2f7a19f`; its CI result must be checked before treating this increment as validated.


## Guest-driven first PS-X EXE sector transfer

The synthetic BIOS guest sequence now performs a fourth ReadS + DMA3 transaction for ISO LBA 22, the fixture's `GAME.EXE;1` extent. The guest sets the CD-ROM location and read command, enables data delivery, and programs DMA3 to copy the sector to RAM at `0x7000`. The test compares all 2048 bytes against the corresponding disc sector, including the executable header/payload and zero-filled remainder.

**Boundary:** this proves guest-issued transfer of the first executable sector, not guest parsing of the root directory or SYSTEM.CNF, multi-sector EXE loading, PS-X EXE header interpretation, RAM placement, register initialization, or jump to the entry point. Those remain the next firmware milestones. Code commit: `2f650c8`; the complete current-branch regression suite, including this guest sequence, passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflow `51818782361`.

## Current guest-firmware boundary (verified on the current branch)

The synthetic guest now exercises a four-stage sector-delivery path: PVD sector → root-directory sector → SYSTEM.CNF sector → first executable sector. Each transfer is requested by guest MIPS instructions through CD-ROM Setloc/ReadS and DMA3 register programming; the host-side test advances the shared clock and checks the guest RAM payload. The current cross-platform workflow `51818782361` passed GCC, Clang and MSVC, including the production build.

This remains a deterministic fixture path, not general BIOS boot. The guest code still assumes PVD at ISO LBA 16, SYSTEM.CNF in the first root-directory record, a fixed BOOT text offset and a ten-byte executable identifier. It now iterates the already DMA-loaded one-sector root directory to match that identifier, but it does not yet scan volume descriptors, locate SYSTEM.CNF by name, parse arbitrary SYSTEM.CNF text, traverse nested BOOT paths, load an arbitrary multi-sector executable, parse its PS-X EXE header in guest firmware, initialize the full execution environment or transfer control to its entry point. The host-side ISO loader is more general but remains a separate development path.

## Guest boot fixture with a relocated root-directory extent

The synthetic CUE boot fixture now places its ISO root directory at LBA 4200 rather than the earlier fixed fixture location 4580. The guest still reads the PVD and extracts the root-directory extent from its directory record; the test checks the value reported by guest code and verifies the full DMA3 sector against LBA 4200. The same relocation propagates to the SYSTEM.CNF and executable sectors, so the existing guest sequence must consume the updated root extent rather than rely on the previous LBA constants. Commit `18e9fd20528fcd487fe07f7d6f89f1d92b9e43bc`; workflow `51819543525` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Boundary:** this proves the guest uses the PVD's root extent for this fixture. It does not yet prove descriptor scanning or directory-record iteration; the PVD remains at LBA 16 and the fixture's directory layout and BOOT parsing assumptions remain fixed.

## Versioned identifiers in nested ISO boot paths

The host-side ISO path resolver now applies the conventional `;1` version fallback to every path component that omits an explicit version, not only to the final executable filename. This allows a path such as `DIR/GAME.EXE;1` to traverse a directory record stored as `DIR;1`. An explicit version remains authoritative: requesting `DIR;2` does not fall back to `DIR;1`, and the caller's output record remains unchanged on failure.

The regression fixture was updated for the longer `DIR;1` identifier; its following record now begins at the correct ISO directory-record boundary. Commit `298ff264d4bcb60d447494e3731c3b7d6d6d8950` passed workflow `51821977884` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Scope boundary:** this validates the reusable host-side `resolve_iso9660_path()` implementation. The synthetic BIOS guest program still uses a bounded fixture-specific directory parser and does not yet perform general directory iteration or nested BOOT-path traversal.

## Guest BIOS root-directory search for the BOOT executable

The synthetic BIOS guest program no longer assumes the executable is the second root-directory record. After the fixture's SYSTEM.CNF sector has been transferred by guest-issued CD-ROM ReadS + DMA3, the guest compares the ten bytes at the fixture's BOOT filename offset against root-directory identifiers. It advances by each record's declared length, skips nonmatching entries (including a decoy `NOPE.EXE;1` with the same identifier length), and extracts the matching `GAME.EXE;1` extent before issuing the executable-sector request. The regression checks the successful-match marker, discovered executable LBA and resulting DMA payload.

Workflow `51825073052` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests and tests-disabled production builds.

**Scope boundary:** this validates root-entry iteration and filename matching in the synthetic guest firmware for a one-sector root-directory buffer. SYSTEM.CNF is still assumed to be the first root entry, its BOOT text offset is fixed, the compared filename length is fixed at ten bytes, and nested paths, general SYSTEM.CNF parsing, arbitrary multi-sector EXE loading and the complete guest PS-X EXE handoff remain unfinished.


## Guest BIOS lookup of SYSTEM.CNF by root identifier

The synthetic BIOS guest no longer assumes that SYSTEM.CNF is the first root-directory record. It walks the already DMA-loaded root-directory sector, compares each record identifier with `SYSTEM.CNF;1`, and uses the discovered extent for the subsequent guest-issued ReadS + DMA3 transaction. The fixture order is deliberately `NOPE.EXE;1`, `GAME.EXE;1`, then `SYSTEM.CNF;1`; the guest separately scans the root records for the BOOT executable identifier. Workflow `51825652502` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Scope boundary:** the root directory is still limited to the single sector currently loaded by the guest. The BOOT text parser still relies on the fixture's fixed text offset and ten-byte executable identifier; nested path traversal, general SYSTEM.CNF parsing, arbitrary multi-sector executable loading, guest-side PS-X EXE header handling and complete entry-point handoff remain open. This is synthetic firmware integration, not proof of retail BIOS or Resident Evil 3 boot compatibility.

## Guest BIOS executable identifier length regression

The synthetic guest fixture now uses the 13-byte ISO identifier `SLUS_009.23;1` consistently in the root directory record and the SYSTEM.CNF BOOT assignment. The guest-side identifier comparison was extended to all 13 bytes, replacing the earlier ten-byte placeholder. Workflow `51830219863` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests and tests-disabled production builds.

**Scope boundary:** this is a representative PS-X-style identifier-length fixture, not evidence that the chosen identifier is the retail Resident Evil 3 executable name. The guest still reads a single root-directory sector, parses BOOT text at a fixed fixture offset, compares a fixed 13-byte identifier, and does not yet support general path parsing, nested guest traversal, arbitrary multi-sector executable loading or PS-X EXE header handoff.

## Current synthetic guest boot scope correction — 2026-12-25

The earlier checkpoints above describe intermediate states; several limitations recorded there have since been superseded. On the current branch, the synthetic BIOS guest does more than transfer the first EXE sector:

- It reads the PVD, derives the root-directory LBA, and searches the already-loaded root sector by identifier for `SYSTEM.CNF;1`.
- It searches that same root-sector buffer for the configured 13-byte executable identifier. The fixture's BOOT text is still read from a fixed offset; the guest does not yet parse arbitrary SYSTEM.CNF formatting or nested path components.
- It requests the EXE header sector and the following payload sector through guest-issued CD-ROM ReadS and DMA3 programming.
- Guest code reads GP, stack, BSS and entry-point fields from the header, clears the tested BSS range, copies the fixture payload, and jumps to the guest entry point. The regression executes the payload and checks its RAM completion marker.

The executable fixture uses `SLUS_009.23;1` as a representative 13-byte PS-X-style identifier; it is not asserted to be the retail Resident Evil 3 executable name. The guest path remains deliberately bounded: PVD is fixed at ISO LBA 16, the root scan covers one 2048-byte sector, BOOT parsing uses a fixed offset and identifier length, and only one payload sector is transferred/copied. General volume-descriptor scanning, multi-sector guest root traversal, nested guest path resolution, arbitrary-length EXE loading, retail BIOS compatibility and Resident Evil 3 boot compatibility remain open. The host-side ISO loader supports broader discovery and remains separate from this synthetic firmware test.

The identifier-length increment passed workflow `51830219863` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. This scope correction is documentation-only; its validation is tracked by the documentation commit and its CI workflow.


## Guest BIOS second executable payload-sector transfer

The synthetic guest firmware regression now issues a second payload-sector request independently of the first: it reads the executable extent LBA published by the preceding guest scan, advances to the second payload sector, converts the LBA to the CD-ROM address format, issues Setloc and ReadS, and transfers the sector through DMA3. The test checks all 512 words in guest RAM, including the final payload marker. Workflow `51841301192` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Scope boundary:** this proves a second payload-sector transaction, not a generic payload-loading loop. The guest still does not iterate over the EXE header's arbitrary payload size; its PVD/root-directory/SYSTEM.CNF limitations and lack of retail BIOS or RE3 boot validation remain as described above.

## Guest BIOS three-sector EXE payload checkpoint — 2026-12-25

The synthetic firmware fixture now exercises a 0x1800-byte PS-X EXE payload. It stages three consecutive 2048-byte payload sectors through distinct guest-issued CD-ROM ReadS + DMA3 sequences, then runs the guest handoff copy into the executable's load address and checks the final payload marker. The third-sector request uses the executable LBA plus three because the EXE header occupies the preceding sector.

GitHub Actions workflow `51845007705` completed successfully on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Limitations:** the three sector transactions are still explicitly emitted in the synthetic guest program; the code does not yet calculate a sector count from arbitrary PS-X EXE header lengths or iterate a generic CD-ROM/DMA3 loop. This is a deterministic integration regression, not evidence of retail BIOS compatibility or Resident Evil 3 boot compatibility. The host-side ISO loader and the synthetic guest BIOS path remain separate.
## Guest EXE partial-word payload validation — 2026-12-25

The synthetic guest handoff now handles PS-X EXE payload lengths that are not divisible by four. It copies complete words first, then copies the remaining one to three bytes with byte loads/stores. The regression fixture advertises a 0x17FF-byte payload and independently verifies the three trailing destination bytes. The complete validation passed on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC in workflows `51845586782`, `51845590660`, `51845710335` and `51845724995`, including tests-disabled production builds.

**Scope boundary:** this validates exact-length copying after the payload has been staged in guest RAM. The preceding CD-ROM ReadS + DMA3 transactions are still explicitly emitted for three sectors; sector count is not yet derived and iterated from the EXE header. No claim is made for retail BIOS or Resident Evil 3 boot compatibility.


## Multi-sector host EXE payload validation — 2026-12-25

The host-side disc boot path now has a regression that loads a PS-X EXE whose payload is 0x17FF bytes long. The ISO file therefore spans the 0x800-byte PS-X EXE header plus three 2048-byte payload sectors. The test checks the final three payload bytes (a partial 32-bit word), the selected entry point, and zero-filled BSS through the normal `load_psx_exe_from_disc()` path. The corrected branch revision passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds, in workflow `51846401947`.

This is stronger evidence for host-side extraction and RAM handoff across multiple sectors, but it does not close the guest BIOS loader gap: the synthetic BIOS program still uses a small fixed sequence of CD-ROM/DMA transactions rather than a guest-side sector loop driven by the PS-X EXE payload size. It also does not establish retail BIOS or Resident Evil 3 compatibility.


## Nine-sector host EXE payload regression — 2026-12-25

The host disc boot regression now loads a PS-X EXE with a 0x4003-byte payload. The ISO file spans the 0x800-byte header plus nine payload sectors, and the test checks the final three payload bytes, entry point and BSS zero-fill through `load_psx_exe_from_disc()`. Workflow `51847193638` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Scope boundary:** this validates the host-side disc extraction and EXE handoff for a larger multi-sector payload. The synthetic BIOS guest still issues a fixed set of separate ReadS + DMA3 transactions; it does not yet derive a sector count from the EXE header or iterate a generic CD-ROM loading loop.


## Command-line boot diagnostic — 2026-12-25

The project now builds a `nemesis_boot` executable. It mounts a user-provided CUE image and supports two explicit paths:

- `--bios bios.bin`: requires a readable 512 KiB BIOS image, maps it through the boot machine, resets to the BIOS entry point and executes up to the requested instruction budget.
- `--direct-exe`: invokes the development host-side ISO 9660 / SYSTEM.CNF / PS-X EXE loader and then steps the CPU. This path deliberately bypasses BIOS firmware and must not be described as a retail BIOS boot.

The CLI validates mutually exclusive modes, positive numeric instruction budgets and required arguments. CTest covers help, missing mode, conflicting modes, and both accepted argument shapes. Workflows `51849678402` and `51849720790` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including production builds with tests disabled.

**Current limitation:** the executable is a diagnostic harness. It does not yet expose a rendered game window, GPU command processor, audio pipeline or player input. A successful CLI build or bounded CPU run is not evidence that Resident Evil 3 reaches gameplay. The synthetic BIOS integration fixture's current root-directory and EXE-sector limitations remain unchanged by this launcher.


## Guest root-directory second-block transfer — 2026-12-25

The synthetic guest BIOS test now declares a 4096-byte root directory in the PVD. It first reads the root extent's initial sector, then executes a separate guest MIPS routine that calculates root LBA + 1, converts it to MSF, issues CD-ROM Setloc/ReadS and programs DMA3 to load the second logical block. The fixture places the directory entries for `SYSTEM.CNF;1` and the BOOT executable in that second block; guest-side identifier scans then continue through the existing SYSTEM.CNF and EXE test sequence.

This validates a guest-issued second-block read and subsequent lookup for the tested layout. It does **not** yet implement a loop over all sectors in an arbitrary directory extent: the second block is explicitly requested and replaces the first block in the scratch buffer. The parser still uses a fixture-specific SYSTEM.CNF BOOT offset and fixed-length path component; nested guest path resolution and arbitrary-length guest EXE streaming remain open.

Workflow `51850707726`: Ubuntu/GCC and Ubuntu/Clang tests plus tests-disabled production builds passed; Windows/MSVC was still running when this audit entry was written.


## ReadN/ReadS command acknowledgement before sector data — 2026-12-25

The controller now raises INT3 when ReadN or ReadS is accepted and schedules the first sector at the existing cycle-paced sector boundary. If the sector becomes ready while the command INT3 is still pending, the model retains one deferred data-ready event; acknowledging INT3 promotes that event to INT1 and refreshes the CD-ROM IRQ line. Init and command-error paths clear the deferred event. Tests exercise delayed command acknowledgement across a sector boundary and explicitly acknowledge ReadN/ReadS command responses before DMA/PIO sector service.

This is a focused event-ordering improvement, not a complete hardware-accurate CD-ROM IRQ queue: the model still has a bounded single deferred data event and approximates spindle/seek latency. Workflow `51851913236` completed successfully on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production configurations.


## CD-ROM IRQ ordering cross-compiler completion — 2026-12-25

The follow-up documentation checkpoint records that the ReadN/ReadS command-ACK-before-sector-data change completed the full three-platform CI matrix. Workflow `51852042405` also passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC for the roadmap entry. The controller still models only one deferred data-ready event; this is not a general CD-ROM interrupt FIFO or complete drive timing model.


## Guest BIOS three-block root-directory regression — 2026-12-25

The synthetic BIOS fixture now advertises a 6144-byte root-directory extent. The root extent begins at LBA 4200; the guest reads the first block using the initial guest CD-ROM/DMA3 program, then executes separate guest MIPS routines for root LBA + 1 and root LBA + 2. The fixture leaves the first two blocks without the target records and places `SYSTEM.CNF;1` plus the executable record in the third block. After the third DMA3 transfer, the existing guest identifier scanner finds `SYSTEM.CNF`, reads its fixture-configured sector, resolves the configured executable identifier, and continues the synthetic EXE handoff sequence.

Commit `7b90dfed077a03636b43e00c91bd40c7a1801eb2` passed workflow `51852677941` on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Limitations:** the three root blocks are fetched by three explicitly emitted guest programs; the guest does not yet read the root extent's byte length and loop over arbitrary blocks. Each DMA overwrites the same one-sector buffer. PVD discovery is still fixed to LBA 16, `SYSTEM.CNF` parsing is fixture-specific, nested guest path traversal is not implemented, and the guest CD-ROM EXE payload reads are not yet driven by the EXE header's arbitrary payload size. This is a deterministic guest integration test, not retail BIOS or Resident Evil 3 boot validation.


## Host-side partial final root-directory block — 2026-12-25

The host ISO boot-discovery regression now also covers a 5000-byte root-directory extent. Its third logical block contains only 904 valid bytes; `SYSTEM.CNF;1` and the executable directory record are located there. The host loader is given only a 2048-byte directory scratch buffer and must still discover and load the expected PS-X EXE, preserving its declared size, entry point and GP setup.

Workflow `51853634400` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

This closes a host-side ISO directory boundary case. It does not change the guest BIOS limitations above: its three-block traversal remains explicitly emitted rather than extent-size-driven, and its guest-side SYSTEM.CNF parser, nested path traversal and arbitrary-length CD-ROM/DMA3 payload loop remain incomplete.


## Host-side transactional failure during multi-sector EXE reads — 2026-12-26

The disc-loader regression now injects a sector-read failure on the final sector of a multi-sector PS-X EXE, after earlier sectors have been read. It checks the ISO error result and verifies that the CPU PC, a sentinel GPR, a guest-RAM marker and the caller-owned executable buffer all retain their pre-call values. This demonstrates that a failed host-side disc boot does not publish a partial executable handoff or partially overwrite its caller-visible destinations.

Workflow `51915927636` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Boundary:** this test covers the host direct-loader path. It does not validate the synthetic guest BIOS's currently fixture-oriented CD-ROM/DMA3 programs, and it is not evidence of retail BIOS or Resident Evil 3 compatibility.


## Guest SYSTEM.CNF BOOT-token search — 2026-12-26

The synthetic guest MIPS sequence no longer assumes the BOOT assignment starts at a fixture-specific byte offset. It scans the guest-loaded SYSTEM.CNF buffer for the exact `BOOT = cdrom:\\` token and passes the following path to the existing guest directory-identifier matcher. The fixture now places a `TITLE` line before `BOOT`, exercising discovery after preceding configuration text. The test allows up to 100000 guest instructions for the bounded scan.

Workflow `51917486817` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC, including tests-disabled production builds.

**Limitations:** the guest scan recognizes only the exact prefix; it does not yet accept arbitrary whitespace/case variants or implement the full SYSTEM.CNF grammar. Root-directory access still consists of three explicitly emitted guest Setloc/ReadS/DMA3 transactions that overwrite one 2048-byte buffer. Nested guest path traversal and size-driven arbitrary-length EXE CD-ROM/DMA3 streaming remain incomplete. This validates only the generated synthetic guest sequence, not a retail BIOS or Resident Evil 3 boot.


## Guest PVD-bounded root-directory scan validation — 2026-12-26

The generated guest MIPS test sequence now reads the root-directory data length from the PVD root record at byte offsets 166–169 (0xA6–0xA9). A dedicated routine is placed after the exception-vector region and stores the parsed length at guest physical address 0x9004. The SYSTEM.CNF and executable record scanners derive their end pointer from this PVD-provided size.

Both scanners validate that the current pointer is inside the advertised extent and that the complete directory record remains within the extent before accepting it. They read the identifier length and skip records whose identifier length does not match the target before applying the target record's minimum-size check. This avoids rejecting unrelated valid records such as the shorter decoy executable entry.

The regression advertises a 5000-byte root extent: three sectors, with 904 bytes valid in the last sector. The target records are located in that partial final block. Workflow `51921953921` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Limitations:** the guest still performs three explicitly emitted Setloc/ReadS/DMA3 root-sector transactions rather than a loop driven by the PVD extent length. The SYSTEM.CNF parser still searches for the exact `BOOT = cdrom:\\` prefix; nested guest directory traversal and size-driven arbitrary-length EXE CD-ROM/DMA3 streaming are not complete. This is a generated synthetic guest integration test, not retail BIOS or Resident Evil 3 boot validation.


## Five-sector ISO root scan and multi-level path resolution — 2026-12-26

The host ISO directory scanner is now tested against an 8704-byte directory extent spanning five logical sectors. The matching record is placed in the final 512-byte partial sector, after decoys in the preceding blocks. A separate failure case makes the fifth read fail and verifies both the exact failed-read count and preservation of the caller's pre-existing output record.

The path resolver also has a regression for two nested directory components: `DIR;1/SUB;1/GAME.EXE;1`. Each directory is read from its own extent using the same one-sector scratch buffer.

Workflows for commits `16f787d4` and `dd68a4d1` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Boundary:** this validates host-side ISO directory scanning and path traversal only. The generated guest BIOS still issues three explicit root-directory Setloc/ReadS/DMA3 transactions; arbitrary extent-size-driven guest reads, nested guest traversal, and general EXE streaming remain unfinished. This is not retail BIOS or Resident Evil 3 boot validation.


## Nested ISO host boot-discovery integration — 2026-12-26

The host boot-discovery regression now resolves a `BOOT` target through two nested directory extents: `DIR;1/SUB;1/GAME.EXE;1`. The `SYSTEM.CNF;1` fixture includes a title assignment before its CRLF-delimited `BOOT` line, exercising the real text parser and path resolver together rather than testing them only in isolation.

Workflow `51924566383` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

**Boundary:** this is host-side boot discovery. The synthetic guest BIOS still uses three explicitly emitted root-sector DMA transactions and does not yet resolve nested guest paths or stream an arbitrary EXE payload size.


## CD-ROM DMA continuation and TOC-driven sector decoding — 2026-12-26

The DMA3 streaming regression now covers one manually armed 1024-word request across two sequential ReadN sectors. After the first 2048-byte sector is transferred, the channel remains active; the second sector is accepted without rewriting CHCR and is written at the next RAM destination. The test checks the complete second-sector payload and final CHCR/DICR state. Workflow `51928630870` passed GCC, Clang and MSVC.

A separate CUE/BIN regression validates track-aware sector decoding through the default TOC-selected `DiscImageTrackSource`: consecutive absolute LBAs belong to MODE1/2352 and MODE2/2352 tracks, and each user-data read is decoded using the corresponding track format. The second track's header and subheader metadata are also checked. Workflow `51929217368` passed GCC, Clang and MSVC.

**Boundary:** this improves evidence for multi-sector DMA and mixed-mode disc images; it does not prove complete CD-ROM hardware behavior. Guest firmware still emits fixed root-directory sector transactions and staged payload reads rather than using a general PVD-length-driven CD-ROM/DMA3 loop. Nested guest path traversal and arbitrary-length guest EXE streaming remain unfinished.


## Latest TOC boundary regressions — 2026-12-26

The current branch adds two focused `GetTD` checks to `tests/test_cdrom_controller.cpp`:

- Querying the first track returns its start position in BCD MSF form; the synthetic track begins at 00:02:00.
- Querying a valid BCD track number that is not present in the two-track TOC returns the controller's INT5 error response, rather than fabricating a track position.

The follow-up GitHub Actions workflow `51930201215` completed successfully on Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC. This validates the tested command cases only; it is not evidence of full CD-ROM fidelity or BIOS/game boot compatibility.


## Follow-up: automatic data-track selection and GTE OP — 2026-12-26

The host disc-loader API now has an overload that inspects the CD-ROM TOC, probes candidate track starts for readable 2048-byte user data, and delegates to the existing explicit-track loader for the first usable data track. `PsxBootMachine` exposes the same automatic-selection path while retaining the explicit track-number overload. The regression fixture places its readable data track at track 2 and verifies the no-track-number API loads the PS-X EXE and publishes its entry PC. Workflow `51934270184` passed Ubuntu/GCC, Ubuntu/Clang and Windows/MSVC.

The R3000A interpreter now also decodes GTE `RTPS/RTPT` (function 0x01), in addition to the previously implemented `MVMVA`, `OP`, `NCLIP`, `AVSZ3/4`, `SQR`, `GPF` and `GPL` commands. RTPS currently covers single-vertex rotation/translation, 44-bit accumulator handling, SF/LM IR saturation, SZ and SXY FIFO updates, perspective division, screen-coordinate saturation and depth cueing. Its reciprocal now follows the documented 257-entry UNR table generation and Newton-Raphson refinement, with a regression vector that distinguishes the approximation from exact integer division. RTPS also applies the special IR3 saturation-flag rule (FLAG.22 evaluated with LM=0 while the stored IR3 value obeys LM). `RTPT` and other GTE commands remain unimplemented; these unit tests do not establish retail-game compatibility.

The guest BIOS integration remains deliberately separate from the host loader: it still has fixture-oriented PVD/root-sector transactions and does not yet derive a generic sector loop from arbitrary ISO directory extents and PS-X EXE payload lengths.
