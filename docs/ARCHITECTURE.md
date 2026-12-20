# NEMESIS Architecture

## Scope
NEMESIS targets a native implementation/recompilation of the original PlayStation version of Resident Evil 3: Nemesis. It is not an emulator frontend. Desktop platforms are the initial engineering target; mobile platforms remain future compatibility goals.

This document defines planned boundaries. A module is not implemented until source code, tests and compatibility evidence exist.

## Modules
- **recompiler** — executable analysis, MIPS decoding, control-flow analysis, translation and generated-code validation.
- **engine** — runtime orchestration, guest memory model, CPU state and game-facing services.
- **disc** — image/container access, track metadata, sector reads and filesystem extraction.
- **graphics** — PS1 GPU command processing, VRAM model, rasterization and host presentation.
- **audio** — SPU voice processing, XA decoding, CD audio and resampling.
- **input** — controller mapping, keyboard support and device abstraction.
- **assets** — resource identification, metadata and optional replacement-resource pipeline.
- **platform** — filesystem, timing, threading, windowing and OS integration.
- **launcher** — configuration and application startup.
- **tests** — unit, integration, regression and compatibility tests.
- **tools** — inspection, conversion and validation utilities.

## Recompilation boundary
Static recompilation translates supported guest instructions into host code. It does not remove the need to model guest-visible behavior. Delay slots, exceptions, interrupts, memory-mapped I/O, DMA, self-modifying code and hardware register effects require explicit handling. Unsupported regions need a documented fallback strategy.

## Disc boundary
Disc support must preserve track layout, sector format, pregaps, subchannel data where relevant, and CD-audio behavior. A filename extension alone is not evidence of compatibility. Each supported container and representative layout must have tests.

## Graphics boundary
The host renderer must consume a PS1 GPU command/VRAM model. A generic OpenGL or Vulkan presenter is not itself a PS1 GPU implementation.

## Audio boundary
A resampler or audio output queue is not an SPU implementation. Voice state, ADPCM decoding, envelopes, mixing, XA and CD audio require separate implementations and tests.

## Dependency policy
- Pin dependencies to immutable commits or release tags.
- Record upstream URL, revision, license and local modifications.
- Preserve upstream notices; do not assume one top-level license covers every vendored file.
- Keep optional features out of the minimal boot path until their value and platform compatibility are demonstrated.

## Evidence standard
Every milestone must identify what was built, toolchain, test results, supported inputs and known limitations. Never label the game playable based only on successful compilation.

## CPU state model

The initial `nemesis::mips::CpuState` models 32 general-purpose registers, the HI/LO pair, PC/next-PC, a 16-entry COP0 register window, branch-delay state and one pending load result. Register zero is hard-wired to zero through the accessor API. The current model does not yet implement the full R3000A pipeline, exception state, interrupts, cache behavior or coprocessor semantics.

## Initial MIPS-I decoder

`nemesis::mips::decode` is a constexpr, allocation-free first-pass decoder for common MIPS-I integer instructions, branches, jumps, loads/stores and the basic COP0 transfer/RFE encodings. It extracts register fields, signed or zero-extended immediates, and the 26-bit jump index.

This is not yet a complete R3000A decoder or executor. It does not validate every reserved-field constraint, implement branch-delay/load-delay behavior, model exceptions, or translate instructions into host code. Unknown primary/function encodings remain marked unsupported. Instruction coverage must be expanded against authoritative R3000A documentation and focused tests before recompilation is attempted.

## Control-flow analysis primitives

The first control-flow helper classifies conditional branches, direct jumps/calls and indirect jumps/calls, records the architectural delay-slot requirement, and computes static branch/jump destinations when they can be determined from the instruction encoding. Register-indirect destinations remain unresolved until runtime or data-flow analysis.

This helper is not a complete basic-block builder or CFG. It does not resolve indirect targets, infer function boundaries, model branch-likely instructions, or prove reachability. Those tasks require executable-aware analysis and additional validation.

## Initial basic-block graph

The header-only `build_control_flow_graph` partitions a supplied linear word span into basic-block candidates, identifies direct branch/jump targets within that span, and emits typed edges for conditional branches, direct jumps/calls, indirect transfers and call continuations. Delay-slot instructions are included in the terminating block for the ordinary supported case.

Known limitations are explicit: this is a bounded linear-sweep analysis, not a whole-program disassembler. Indirect destinations remain unresolved; external targets have no local block index; targets into delay slots are flagged as ambiguous; and truncated delay slots are reported. It does not infer function boundaries or prove code/data separation.

## Initial MIPS interpreter

The interpreter executes a growing R3000A integer subset from an already-decoded instruction: shifts, register/immediate arithmetic and logic, comparisons, signed/unsigned multiply and divide with HI/LO results, conditional branches, direct jumps and register-indirect jumps. It advances PC/next-PC so the instruction after a control transfer is executed as its delay slot.

It does not yet implement every MIPS-I instruction or every reserved-field constraint. Syscall/break and a limited COP0 exception path are implemented separately; memory-mapped hardware is not modeled. Exception entry/return, interrupt delivery and full pipeline behavior remain unimplemented. Arithmetic overflow and unsupported/reserved encodings are reported to the caller; this is not yet a complete R3000A CPU.

## Initial guest memory and load-delay behavior

The first guest-memory model provides 2 MiB of main RAM mirrored through the PlayStation's 8 MiB RAM window, plus the 1 KiB scratchpad. KUSEG-style physical addresses and KSEG0/KSEG1 direct aliases are translated. BIOS, MMIO, DMA, cache-control registers and TLB behavior are intentionally unmapped in `GuestMemory`; implemented MMIO devices are routed by `PsxBus`.

The memory-aware interpreter now executes byte, halfword and word loads/stores, plus the little-endian LWL/LWR/SWL/SWR merge operations. Ordinary loads use a one-instruction delayed writeback: the immediately following instruction reads the previous register value, after which the loaded value becomes visible. Alignment faults and unmapped accesses are reported to the caller.

This remains a partial memory subsystem, not a complete PS1 bus. BIOS loading, hardware registers, DMA, interrupts, cache isolation, memory-control registers and bus timing are not implemented.

## PS-X EXE loading and instruction stepping

`load_psx_exe` parses a PS-X EXE, copies its declared payload to the guest load address, clears the declared BSS range, resets CPU state, initializes GP and sets PC/next-PC from the entry point. When a stack base is supplied, both SP and FP are initialized to base plus offset; otherwise the caller's SP/FP are preserved. The loader validates destination ranges before writing.

`step_instruction` fetches one aligned 32-bit instruction from guest memory, decodes it and executes it through the memory-aware interpreter. Fetch alignment and unmapped fetches are reported without advancing CPU state.

This is sufficient to execute small synthetic PS-X EXE fixtures from RAM. The system model now includes partial interrupt handling, DMA2/3/4/6, a GPU command/VRAM subset and partial SPU devices. BIOS services, complete hardware initialization, full exception/interrupt behavior, MDEC/PIO DMA, disc boot and a complete game runtime remain incomplete.

## R3000A exceptions and COP0 foundation

The execution path now enters the general exception vector for syscall, breakpoint, reserved-instruction, coprocessor-unusable and arithmetic-overflow exceptions. It records EPC, Cause (including the branch-delay BD bit), stacks the low six Status mode/interrupt bits, selects the BEV or normal general vector, and clears a pending delayed load. Address-error instruction fetches update BadVAddr and raise AdEL. Unmapped instruction fetches and data accesses are distinguished as instruction/data bus errors.

The implemented COP0 subset includes MFC0 with delayed GPR writeback, MTC0, RFE, user-mode COP0 access rejection, and the BadVAddr/Status/Cause/EPC register indices. At instruction boundaries, the interpreter recognizes a pending interrupt when global IEc and at least one matching Status IM/Cause IP bit are set; masked or globally disabled interrupts do not preempt execution. Software-pending interrupt bits can be represented in Cause. External device lines, interrupt priority/arbitration, TLB refill, cache errors, bus timing, and all privileged-register side effects remain outside this milestone.


## R3000A multiply and divide

The interpreter implements MULT, MULTU, DIV and DIVU. Multiplication writes the 64-bit product to HI/LO; division writes the remainder to HI and quotient to LO. Signed division handles the INT32_MIN / -1 case without invoking host-language undefined behavior. Division-by-zero results follow the modeled R3000A convention and are covered by unit tests. This instruction coverage is not yet a complete CPU conformance claim.

## PlayStation interrupt controller register model

The initial `InterruptController` models the PS1 I_STAT (0x1F801070) and I_MASK (0x1F801074) registers. It tracks the 11 defined interrupt request bits, applies write-zero-to-clear behavior to I_STAT, replaces I_MASK on writes, and exposes whether any enabled request is pending. The bus routes the DMA controller's IRQ3 output into I_STAT; other device sources and interrupt timing remain unimplemented.

## Initial PS1 CPU bus

`PsxBus` routes CPU-visible accesses through the guest RAM/scratchpad model and the implemented I/O register windows. It recognizes KUSEG, KSEG0 and KSEG1 direct physical aliases; the scratchpad is intentionally unavailable through KSEG1. The current bus maps interrupt control, timers, SIO0/SIO1, CD-ROM, DMA, GPU, partial SPU registers/RAM transfer ports, cache control and several memory-control timing registers. Access width and alignment are device-specific; unsupported offsets return an explicit unmapped/bus-error result rather than fabricated data.

This remains a partial PS1 bus. BIOS ROM loading/services, expansion devices, complete memory-control behavior, complete SPU MMIO, all device timing, the CPU write queue, full bus contention and hardware-validated access latencies remain incomplete. The presence of a mapped register window does not imply full device compatibility.

## CPU-to-bus integration

The memory-aware interpreter accepts either the raw RAM/scratchpad store for focused unit tests or the PS1 bus for system execution. The bus-backed step path fetches instructions and routes load/store instructions through `PsxBus`. At each instruction boundary it mirrors the interrupt controller's enabled-pending output into COP0 Cause.IP2, preserving the software interrupt-pending bits, before normal COP0 interrupt arbitration. The bus-backed interpreter waits at external memory-access boundaries while DMA2/3/4/6 owns or continuously requests the shared bus. Instruction-cache hits and scratchpad accesses bypass this wait; uncached fetches, cache refills, main-RAM and I/O accesses wait for the current grant to finish. CPU accesses may proceed during the modeled DMA2 inter-node and DMA4 inter-block windows. This is a first bus-ownership interlock, not a complete R3000A pipeline or write-queue model.

## Initial DMA register model and OTC transfer

The CPU bus maps the seven DMA channel register triplets (MADR/BCR/CHCR), DPCR and DICR as aligned 32-bit registers. Reset DPCR is 07654321h. Channel 6 (OTC) writes a descending ordering-table chain into guest RAM, ending with 00FFFFFFh, when its start/force-start bits and DPCR enable are set.

Channel 2 implements the RAM-to-GPU linked-list path. It reads each packet header (word count in the high byte, next-node address in the low 24 bits), forwards payload words in order through the injected GpuDmaSink::write_gp0 interface, and stops at 00FFFFFFh. The bus does not fabricate a GPU: if no sink is installed, the transfer fails and sets the DICR bus-error flag. Invalid node addresses, unaligned links, unmapped reads, sink failures and defensive node/word limits also fail explicitly. The limits protect the host from malformed/cyclic guest lists; they are not modeled hardware timing limits.

GPU linked-list DMA2, CD-ROM manual-mode DMA3, SPU block DMA4 and OTC DMA6 share a central `DmaController::advance_dma_bus()` scheduler. DPCR priority selects the winner; a grant spans one DMA2 node, one DMA3/OTC word or one DMA4 block, then arbitration repeats. DMA2 yields a provisional CPU bus slot between nodes; DMA3 FIFO starvation releases the bus; SPU FIFO/request wait advances independently and DMA4 yields between blocks. GPU node timing uses a provisional 10-clock setup plus one clock per payload word; OTC uses one word per clock, with fixed startup/DRAM overhead not yet calibrated. DMA3 uses measured BIOS/game DEV5 profiles; DMA4's first-block and inter-block timing remains approximate. DMA0/1/5 remain register-only. The CPU waits for DMA2/3/4/6 ownership or continuously pending requests on external memory accesses; instruction-cache hits and scratchpad accesses bypass the wait. The R3000A write queue, chopping, MDEC/PIO bus grants, full seven-channel arbitration and hardware-validated timing remain incomplete; this is not a cycle-accurate DMA engine.


## Initial PS1 GPU VRAM and GP0 foundation

The GPU component provides a 1024x512 array of 16-bit VRAM pixels and a GP0 command sink. The implemented subset includes GP0(02h) FillVRAM, flat opaque untextured triangles (20h/21h), quads (28h/29h) and rectangles (60h..7Bh supported size modes), GP0(80h..9Fh) VRAM-to-VRAM copy, GP0(A0h) streamed CPU-to-VRAM upload, GP0(C0h) VRAM-to-CPU readback, drawing-environment registers E1h-E6h, and GP0(1Fh) GPU IRQ1. Triangle/quad drawing applies E3h/E4h draw-area clipping, E5h signed drawing offsets and E6h mask bits. Opaque flat lines (40h) and flat polylines (48h) use inclusive-endpoint integer line stepping, draw-area clipping, E5h offsets and E6h mask handling. FillVRAM applies coordinate/size masks, 16-pixel horizontal rounding, RGB888-to-RGB555 conversion and VRAM edge wrapping. DMA2 linked-list commands can target this sink through GpuDmaSink.

This is not a complete GPU: Opaque textured flat triangles and quads now consume the texture-page/CLUT sampler using affine UV interpolation. Semi-transparent and Gouraud-textured polygons, semi-transparent textured rectangles, semi-transparent lines, display timing, FIFO behavior, DMA pacing and host presentation remain unimplemented. Flat polygon coverage currently uses integer edge functions sampled at pixel centers with inclusive edges. Textured polygons use the same approximate coverage and affine integer UV interpolation. These deterministic raster rules are first software approximations, not claims of exact hardware top-left/fill convention. GP1 beyond commands 00h-08h is unsupported. Unsupported polygon modes and command groups return an explicit failure. The model is functional, not cycle-accurate.


The current FillVRAM implementation uses the console 1 MiB layout (1024x512 RGB555 pixels). GP0(02h) converts the command's RGB888 color to RGB555 with bit 15 clear, masks X/Y to the documented VRAM ranges, rounds horizontal position down and width up to 16-pixel units, masks height to 9 bits, treats zero dimensions as no-op, and wraps writes at the VRAM edges.


GPU interrupt mapping: GP0(1Fh) requests the GPU interrupt on I_STAT bit 1 (IRQ1). Bit 0 remains VBlank (IRQ0). GP0(00h..01h), GP0(03h..1Eh), GP0(1Fh), GP0(02h) FillVRAM, supported flat polygons, GP0(80h..9Fh) VRAM copy, GP0(A0h/C0h) transfers and E0h-E6h drawing-environment commands are accepted; E7h+ and unsupported polygon modes fail explicitly.


GP0(80h..9Fh) VRAM-to-VRAM copy is implemented as a four-word packet. Source/destination coordinates wrap independently across the 1024x512 VRAM bounds; zero width/height encode the maximum dimensions. The source rectangle is snapshotted before writing, making overlapping copies deterministic. GP0(E6h) mask bits are honored: bit 0 sets the destination mask bit and bit 1 skips destination pixels whose mask bit is already set. GP1(09h+) and GP1(10h) internal-register access remain unsupported.


GP0(A0h) CPU-to-VRAM upload is implemented as a three-word header followed by streamed 32-bit data words. Each data word supplies the lower 16-bit pixel first, then the upper 16-bit pixel; an odd pixel count consumes the final upper halfword as padding. The transfer dimensions use the documented 10-bit width and 9-bit height fields, with zero encoding the maximum respective dimension. Destination coordinates wrap independently at the VRAM edges. GP0(E6h) mask bit 0 sets the destination mask bit and bit 1 skips writes to already-masked pixels. The upload writes directly into VRAM without buffering the full image. It is a functional GP0 path; continuous DMA2 transfer mode, GPUSTAT FIFO/busy timing, CPU-to-GPU FIFO timing and cycle accuracy are not implemented.


GP0(C0h) VRAM-to-CPU readback is implemented as a three-word header followed by GPUREAD words. Each read returns the lower 16-bit pixel first and the next pixel in the upper halfword; an odd pixel count consumes a final padded halfword. The CPU bus routes 32-bit accesses at 1F801810h to GP0 writes and GPUREAD reads when a PsxGpu device is attached. For an odd final pixel, the model supplies zero in the unused upper halfword; this padding value is deterministic but not hardware-verified. GPUSTAT bit 27 is modeled as active-readback state; hardware readiness transitions, FIFO/busy timing, DMA2 continuous transfer mode and cycle accuracy are not implemented.


The GP1 control/status foundation implements commands 00h-08h: GPU reset, command-buffer reset, IRQ1 acknowledgement, display enable, DMA direction, display start, horizontal/vertical display ranges and display mode. GP1(00h) preserves VRAM while resetting drawing/display control state. GPUSTAT exposes the modeled drawing-environment flags, display-disable state, GPU IRQ1, command/read readiness, DMA request and DMA direction. FIFO-related readiness is an approximation because no hardware FIFO, scanout timing or DMA2 continuous mode is implemented; GP1(09h+) and GP1(10h) internal-register reads remain unsupported.


Flat polygon subset: GP0(20h/21h) draws an opaque flat-shaded untextured triangle; GP0(28h/29h) draws a corresponding quad as two triangles. Opaque flat textured triangles use GP0(24h/26h) and quads use GP0(2Ch/2Eh), with the raw-texture flag selecting unmodulated texels. Vertex X/Y values are sign-extended from 11-bit fields. E3h/E4h define the inclusive drawing-area rectangle; E5h supplies signed 11-bit X/Y offsets; E6h mask-set/check behavior is applied to destination pixels. Degenerate triangles are ignored. The software rasterizer tests pixel centers with inclusive edge comparisons. This is intentionally a first functional approximation: edge ownership on shared edges, subpixel rules, exact hardware coverage, and timing still require reference-hardware validation. Gouraud-textured and semi-transparent polygon primitives remain unsupported. Flat rectangles support variable dimensions plus fixed 1x1, 8x8 and 16x16 sizes; zero variable dimensions are treated as no-op. Rectangle coordinates receive E5h offsets and are clipped by E3h/E4h; E6h mask behavior is applied.


Flat rectangle subset: GP0(60h..63h) variable-size rectangles and the 1x1, 8x8 and 16x16 fixed-size modes in the 68h, 70h and 78h command groups are implemented for opaque untextured rectangles. Width/height are clipped against the inclusive E3h/E4h draw area after applying E5h offsets; E6h mask-set/check behavior is honored. Zero variable dimensions are treated as no-op. Opaque textured rectangle modes GP0(64h/6Ch/74h/7Ch) are implemented separately; semi-transparent textured rectangles remain unsupported.


Flat line subset: GP0(40h) draws one opaque flat-shaded line from two coordinate words whose X/Y fields are signed 16-bit values, inclusive of both endpoints. GP0(48h) draws an opaque flat polyline with a variable vertex list terminated by a word matching (word AND F000F000h) = 50005000h; at least two vertices are required and the implementation caps a list at 4096 vertices as a defensive bound; exceeding the bound aborts the polyline and clears its parser state. Both paths apply E5h offsets, E3h/E4h clipping and E6h mask-set/check behavior. The line stepping is an integer Bresenham-style approximation; exact hardware tie-breaking, pixel coverage and timing still require hardware/reference validation. GP0(E1h) bit 9 applies the documented 4x4 ordered dither matrix to all lines. GP0(50h) draws one opaque Gouraud-shaded line with RGB888 endpoint interpolation; Gouraud polylines and semi-transparent line modes remain unsupported and are rejected.


Gouraud polygon subset: GP0(30h) draws an opaque untextured Gouraud triangle (six-word packet) and GP0(38h) draws an opaque untextured Gouraud quadrilateral (eight-word packet). Color words are RGB888 and are linearly interpolated across the triangle before conversion to RGB555. The quad is processed as triangles (A,B,C) and (B,C,D), matching the documented GPU split. Drawing offsets, clipping and E6h mask behavior are applied. This is a deterministic integer interpolation approximation; exact fixed-point precision, edge ownership and hardware timing remain unverified. GP0(E1h) bit 9 applies the documented 4x4 ordered dither matrix to Gouraud polygons; flat untextured polygons are not dithered. Textured flat polygons are implemented separately; Gouraud-textured and semi-transparent polygon modes remain unsupported. Opaque textured rectangles are implemented separately.


Dithering subset: GP0(E1h) bit 9 enables the 4x4 ordered dither matrix. The offset is selected by the destination pixel's low two X/Y bits, added independently to each interpolated 8-bit RGB channel, saturated to 0..255, then quantized to RGB555. The implementation applies dithering to opaque Gouraud polygons and all currently supported opaque lines, matching the documented primitive-specific behavior. Flat untextured polygons and rectangles are not dithered. Opaque textured rectangles use nearest-neighbor UV stepping, E1 texture-page selection, CLUT lookup, E2 texture-window masking, RGB modulation and E6 mask handling. Textured polygons, semi-transparent textured rectangles and hardware-exact interpolation remain unimplemented.


## Initial PS1 GPU command subset

The current header-only GPU model exposes a 1024x512 16-bit VRAM and a bounded GP0/GP1 command subset. Implemented operations include VRAM fill/copy, CPU-to-VRAM upload, VRAM-to-CPU readback, drawing-environment registers E1-E6, a partial GP1 register set, GPU IRQ1 signaling, and DMA2 linked-list delivery to GP0.

Opaque drawing currently covers flat untextured triangles/quadrilaterals, flat textured triangles/quadrilaterals, variable and selected fixed-size textured/untextured rectangles, flat lines/polylines, Gouraud untextured triangles/quadrilaterals, single Gouraud lines, and Gouraud polylines. Gouraud interpolation is performed in RGB888 before RGB555 conversion; the E1 dithering bit applies to the implemented Gouraud polygons and opaque lines. Polyline streams are bounded to 4096 vertices and require the GP0 end marker.

This is still a functional subset, not a complete PS1 GPU. Texture sampling supports 4-bit and 8-bit CLUT-indexed texels plus 15-bit direct-color texels, including GP0(E2h) texture-window U/V mask-and-offset processing. Opaque flat textured triangles/quads and textured rectangles are connected to the sampler. Gouraud-textured and semi-transparent primitives, exact hardware rasterization coverage, FIFO behavior, GPU timing, display scanout and a host presentation renderer remain outstanding. Existing tests validate deterministic software behavior, not full hardware conformance or game compatibility.


## Opaque textured polygon rasterization

GP0(24h/26h) opaque flat-textured triangles and GP0(2Ch/2Eh) opaque flat-textured quads are implemented. The quad is split into triangles (A,B,C) and (B,C,D). UV coordinates are interpolated affinely with integer edge weights at pixel centers; the first UV word supplies the CLUT and the second UV word supplies the texture page. The sampler handles 4-bit/8-bit CLUT-indexed and 15-bit direct-color texels, including GP0(E2h) texture-window processing. Non-raw commands modulate texel RGB by the flat command color; raw-texture commands bypass modulation. Transparent zero texels are skipped, the texel STP bit is retained in the destination mask bit, and E6h mask-set/check behavior is applied. Semi-transparent variants, Gouraud-textured polygons, perspective correction and hardware-exact edge/UV precision remain unsupported and unverified.

## Initial PS1 texture sampling and rectangle rendering

The GPU exposes a texture lookup helper for 4-bit and 8-bit CLUT-indexed texels plus 15-bit direct-color texels. Indexed modes unpack the appropriate nibble/byte from VRAM and resolve nonzero indices through the supplied CLUT coordinates; index zero returns transparent zero. Texture-page base X/Y and depth fields are decoded from the supplied page value, and unsupported depth encoding returns zero. GP0(E2h) texture-window mask/offset fields are applied to U/V before lookup.

Opaque textured rectangles are wired to GP0(64h), GP0(6Ch), GP0(74h) and GP0(7Ch), covering variable-size, 1x1, 8x8 and 16x16 forms. The implementation uses the texture page in E1h, CLUT in the UV packet, nearest-neighbor U/V stepping, RGB modulation, draw-area clipping, E5h offsets and E6h mask behavior. A zero texel is skipped. This is a first deterministic software path: textured polygon interpolation, semi-transparent textured primitives, exact modulation/dithering edge cases and hardware conformance remain outstanding.

The GPU exposes a standalone texture lookup helper for the three standard texture depths: 4-bit indexed, 8-bit indexed and 15-bit direct color. Indexed modes unpack the appropriate nibble/byte from VRAM and resolve nonzero indices through the supplied CLUT coordinates; index zero returns transparent zero. Texture-page base X/Y and depth fields are decoded from the supplied page value, and unsupported depth encoding returns zero. This helper is unit-tested against synthetic VRAM data. It is wired into opaque textured rectangle commands GP0(64h), GP0(6Ch), GP0(74h) and GP0(7Ch). These use E1 texture-page selection, GP0(E2h) texture-window masking, nearest-neighbor UV stepping, RGB modulation and E6 mask handling. Textured polygons, semi-transparent textured primitives and hardware edge cases remain unimplemented.


## Initial PS1 CD-ROM controller register model

The CPU bus maps byte accesses to 1F801800h..1F801803h. The controller implements index selection, parameter/response FIFOs, interrupt enable/flag registers, I_STAT CD-ROM IRQ2 signaling, and command handling for GetStat, Setloc (validated BCD MSF), SetMode, SetFilter, GetParam, Init, Pause, Stop, Mute and Demute. ReadN/ReadS use the configured sector source and the cycle-paced 2048-byte stream described below. DMA3 supports one manual-mode buffer transfer at a time. This remains a partial CD-ROM model: the two-entry unrequested-sector queue is an explicit approximation; seek/command latency, physical decoder fidelity, automatic DMA chaining, CD-DA playback, subchannel data, full TOC commands, and exact drive timing are not implemented. XA-ADPCM sector routing and decoding are described below.

## CD-ROM sector stream and DMA path

The CD-ROM controller accepts a `CdromSectorSource` for 2048-byte user-data
sectors addressed by absolute disc LBA. `SETLOC` validates BCD MSF and keeps
the absolute frame address (including the 150-frame lead-in). `ReadN` starts
a continuous stream, while `ReadS` stops after one sector; the first sector
is delivered after a CPU-cycle interval of 451,584 cycles (75 sectors/s), halved when mode bit 7
selects double speed. Each sector raises CD-ROM INT1. The sector clock advances independently of CPU servicing and pending INT1. Two unrequested sectors are retained in a bounded approximation queue; when full, the oldest unrequested sector is discarded. A BFRD-promoted sector is held in a separate immutable transfer buffer until consumed. This queue policy is deterministic but not hardware-verified; seek latency, spindle phase, command response timing and subchannel/audio timing are not modeled.

The data FIFO is available through the byte register at 1F801802h when BFRD
is enabled, or through the single-buffer DMA3 path. `PsxBus::advance_cpu_cycles`
advances both timers and the CD-ROM stream and services a pending DMA3 request.
DMA3 currently transfers one configured buffer at a time; the guest must arm
the next transfer for each sector. There is no automatic DMA block chaining.

`DiscImage` now builds an absolute-LBA TOC for ordered CUE tracks. It
exposes each track's INDEX 00/01 address, end LBA, and virtual PREGAP length;
`track_at_lba` resolves stored sectors and `read_disc_sector` reads them
without requiring a caller-selected track. Stored INDEX 00 pregaps map to
negative track-relative LBAs. Virtual CUE PREGAP sectors have no backing bytes
and are reported as out of range rather than fabricated as silence.

The TOC begins at absolute LBA 150 and lays tracks out in CUE order. For a
track sharing a BIN with the next track, its stored extent ends at the next
track's INDEX 00 (or INDEX 01 when INDEX 00 is absent). A track in a separate
file extends to that file's end. The new TOC-aware `DiscImageTrackSource`
resolves the track for each absolute LBA and extracts 2048-byte payloads from
MODE1/2048, MODE1/2352, MODE2/2336 and MODE2/2352 Form 1 sectors. The explicit
single-track constructor remains available for existing callers.
The sector-source interface also exposes optional TOC metadata, allowing the
CD-ROM controller to answer GetTN (first/last track) and GetTD (track start or
track 00 lead-out) in BCD time. GetTN returns status plus first/last track;
GetTD returns status plus minute/second. Sources without TOC metadata report
these commands as unsupported through the normal command-error path.
The optional sector-header hook also supports GetlocL (command 10h): after a
sector has arrived, the controller retains its eight bytes following the
12-byte sync/header prefix (or synthesizes the omitted address/mode bytes for
2048-byte and 2336-byte layouts). The response contains the four-byte header
and four following bytes; this is metadata only and does not implement XA
audio routing or subchannel/Q decoding. If no sector header is available yet,
GetlocL returns the no-data error code (80h). A new ReadN/ReadS invalidates
previous header data until the first sector of the new read arrives; software
must acknowledge a pending INT1 before consuming the subsequent INT3 response.

Raw MODE1/2352 and MODE2 Form 1 MODE2/2352 sectors now receive integrity
validation before their 2048-byte payload is exposed. The validator checks
the sync pattern and mode byte, duplicated Mode 2 subheader, Form 1 selection,
EDC, Mode 1 reserved bytes, and the P/Q Reed-Solomon parity bytes. It reports
which integrity check failed; it does not repair damaged sectors. The
implementation follows the CD-ROM EDC polynomial and P/Q interleave layout.

Integrity checking is not applicable to MODE1/2048 because its raw header,
EDC and ECC bytes are absent. MODE2/2336 is validated by reconstructing the
omitted sync/header region (with the Mode 2 ECC address/mode bytes zeroed) and
checking its stored EDC and P/Q parity over the 2336-byte body.
This is a functional CUE/BIN TOC mapping subset, not full CD mastering support.
Virtual pregap synthesis, non-BINARY FILE types, mixed sector sizes inside one
BIN, Form 2 payloads, XA filtering, audio decoding, subchannel data, and
seek/drive timing remain unimplemented. EDC/ECC detection is not error
correction, and real-disc conformance still needs independently sourced
known-good sector fixtures and hardware/reference validation.


## CD-ROM host-register read map correction

The CD-ROM read interface follows the banked host-register layout:
- offset +0: host status;
- offset +1: response FIFO in every bank;
- offset +2: data FIFO in every bank;
- offset +3: interrupt mask in banks 0/2, interrupt flags in banks 1/3.

The write map remains bank-dependent: bank 0 provides command/parameter/request
registers and bank 1 provides interrupt mask/acknowledgement. This is separate
from the CD-ROM interrupt causes (INT1..INT5), all of which feed system IRQ2.


## CD-ROM data-request handshake

After a successful ReadN/ReadS command, INT1 indicates sector arrival. Software
sets BFRD (bit 7 of bank-0 HCHPCTL at 1F801803h) before reading RDDATA at
1F801802h. A BFRD request promotes the oldest queued sector into a separate
transfer buffer; that buffer is not modified by later sector arrivals. Clearing
BFRD releases the current transfer buffer. Byte and DMA reads remain gated by
BFRD and consume the 2048-byte user-data buffer. The two-entry unrequested queue
and its oldest-entry eviction rule are approximations, not verified decoder SRAM
behavior; larger raw-sector transfer modes remain unsupported.


## CD-ROM DMA channel 3

The PS1 DMA controller implements a synchronous, single-buffer channel 3 path
for manual sync mode (CHCR=11000000h), device-to-RAM direction, force-start,
and DPCR channel enable. CD-ROM does not assert DREQ for DMA3; the BFRD data
request must be active and the requested word count (BCR low 16 bits, with
zero meaning 65536) must fit in the currently buffered 2048-byte sector.
Data is transferred as little-endian 32-bit words to guest RAM. In this
sync mode MADR retains its programmed start address after completion.
Completion sets DICR channel flag 3 when its channel mask is enabled and
raises the shared DMA IRQ when enabled. This is a deterministic functional
transfer model, not a cycle-accurate DMA arbiter: no bus contention, chopping
timing, multi-sector streaming, or partial-block continuation is modeled.


### CD-ROM sector buffering — implementation constraints

The CD-ROM controller now advances sector arrivals independently of CPU servicing delays. It retains a separate BFRD-locked 2048-byte transfer buffer and a bounded queue of two unrequested sectors. This two-entry policy is an explicit deterministic approximation, not a claim that the physical decoder exposes exactly two sectors.

When the unrequested queue is full, the model discards its oldest entry and retains the newest two. A sector promoted into the BFRD transfer buffer is copied out of that queue and remains immutable while later sectors arrive. Repeated INT1 arrivals coalesce into the controller's single interrupt-cause flag; no synthetic overrun bit or interrupt code is introduced. ReadN continues to advance at the selected nominal sector period even when INT1 is pending or data is unread. ReadS stops after one sector.

The implementation does not model the full physical 32 KiB decoder SRAM, undocumented internal buffer slots, spindle jitter, or exact hardware overrun timing. The two-sector queue is a controllable approximation chosen to make delayed-service behavior deterministic and testable.

Regression coverage now exercises delayed INT1 acknowledgement, three arrivals before BFRD, two more arrivals while a sector is locked, immutability of the locked sector, and stale-sector eviction from the unrequested queue. Existing stream tests continue to cover normal/double-speed cadence, ReadS, sequential ReadN delivery, and end-of-source behavior. These tests establish software-model behavior only; hardware trace validation remains outstanding.

References used for the constraints: PSX-SPX CD-ROM data queueing and incoming-data/overrun timing notes; PSX-Wiki CD-ROM system description. These sources disagree on exact accessible buffer capacity, so the chosen queue depth and oldest-entry eviction policy remain documented approximations.


## CD-ROM XA sector routing boundary

The sector-source interface exposes validated Mode 2 Form 2 XA sectors as
subheader metadata (file, channel, submode, coding) plus the first 0x900
(2304) bytes of the 0x914-byte Form 2 user-data area. Both Mode 2/2352 and
Mode 2/2336 layouts are supported by this extraction hook. The raw-sector
validator checks duplicated subheaders, Form 2 selection and EDC; the final
20 payload bytes are not sent to the XA sink.

With SetMode bit 6 enabled, sectors whose submode has both Audio (bit 2) and
Real-time (bit 6) set are sent to the optional XaAdpcmSectorSink when the
XA filter is disabled or SetFilter's file/channel pair matches. SetMode bit 3
enables that file/channel filter. Accepted XA sectors do not generate the
normal data INT1. Audio/realtime sectors rejected by an enabled XA filter are
not exposed through the CPU data path. Non-XA sectors continue through the
existing 2048-byte CPU path and raise INT1.

A stateful 4-bit/8-bit XA ADPCM decoder now consumes the 2304-byte sound payload.
It decodes all 18 groups, supports mono/stereo and 37.8/18.9 kHz coding, and
retains independent predictor history for each channel across groups and
successive sectors. The decoder exposes signed 16-bit PCM samples through a
fixed-capacity result and can forward completed sectors to an XaPcmSink. Attach
SpuCdAudioInput as that sink to stage and resample the decoded stream. The
header-only PsxAudioPipeline owns both objects, implements XaAdpcmSectorSink,
and can be attached directly to PsxBus::set_xa_adpcm_sink().
Four-bit and eight-bit coding are decoded with four XA predictor filters and the documented reserved-shift handling. Emphasis filtering remains unimplemented. Decoded PCM can
be forwarded to a bounded 8192-frame SPU CD-input staging FIFO. The FIFO accepts
mono/stereo sectors, duplicates mono into both channels, applies independent
Q15 channel volumes and uses linear interpolation to produce a 44.1 kHz output
stream from 37.8/18.9 kHz XA samples. CD-ROM Mute/Demute commands propagate to
the XA decoder and silence the staged output without stopping sector decoding.
Its oldest-frame eviction policy and resampler are deterministic software
approximations, not hardware-validated SPU timing or filtering. This is the CD input path. Separately, NEMESIS now has a partial SPU voice path with sound RAM, ADPCM playback, ADSR, partial voice-register mapping and fixed-volume stereo voice mixing. Reverb, complete global-register mapping, sweep-volume control and final hardware-accurate audio mixing remain unimplemented. Predictor reset is explicit;
seek/file-boundary reset policy still needs CD-ROM behavior validation. If no
sink is attached, accepted XA sectors are consumed and dropped rather than
falsely reported as CPU data. Mode 2 Form 2 non-XA CPU delivery and SetMode bit-5
full-sector reads remain unsupported. Synthetic controller tests cover
matching and mismatching filters plus CPU/XA separation; real-disc fixtures
and hardware trace validation remain outstanding.

## SPU ADPCM block decoder foundation

A standalone SpuAdpcmDecoder now decodes one 16-byte SPU ADPCM block into
28 signed 16-bit samples. It handles low-nibble-first sample packing, all five
documented predictor filters, the reserved shift mapping (13..15 to 9), and
the three loop-control bits in the block flags. Predictor history is retained
between consecutive blocks and can be explicitly reset.

This is only the sample-block decoding primitive. It does not yet implement
SPU RAM addressing, the 24 voice state machines, key-on/key-off, loop-address
updates, pitch counters, Gaussian interpolation, ADSR, IRQ address matching,
reverb, register access, DMA4, or final stereo mixing. Invalid filter indices
outside the five defined filters are rejected rather than guessed. Tests use
synthetic blocks and establish the software decoder's deterministic behavior;
hardware/reference-vector validation is still required.


## SPU sound RAM foundation

`SpuRam` models the PlayStation SPU's private 512 KiB sound RAM as byte-addressed storage. It provides little-endian 8-bit and 16-bit access, wrapped span transfers, and deterministic zero initialization/reset. Its byte-address interface deliberately does not emulate the TSA register's address-in-eight-byte-units convention, DATA FIFO behavior, RAM_CTRL gating, DMA4, IRQ matching, or transfer timing; those belong to the future SPU device/register layer. The RAM is not mapped into the CPU's ordinary guest address space.

Synthetic tests cover capacity, initialization, little-endian halfword access, end-of-memory wrap, span transfers across the boundary, and clearing. This establishes storage semantics only, not full SPU hardware compatibility.


## SPU voice-register foundation

`SpuVoiceRegisterBank` stores eight 16-bit register slots for each of the 24 SPU voices: left/right volume, pitch, start address, ADSR1/ADSR2, current envelope and repeat address. It validates voice indices and aligned offsets, and exposes the 24-bit key-on/key-off masks as raw register state. This storage layer does not trigger playback, decode addresses, advance envelopes, or implement key-on/key-off timing. It is not yet a complete SPU register map or voice synthesizer.

Synthetic tests cover voice-slot access, register read/write bounds, key-mask assembly across low/high halves, mask clearing and reset. Hardware reset values and write side effects still require independent reference verification before claiming register-level fidelity.


## Initial SPU voice playback cursor

`SpuVoicePlayback` connects one voice's register snapshot to `SpuRam` and `SpuAdpcmDecoder`. It loads 16-byte ADPCM blocks from the 8-byte-unit SSA address, advances a fixed-point pitch counter at a 44.1 kHz output tick, tracks loop-start addresses, and handles loop-end/repeat flags and ENDX state. The pitch step is capped at 0x4000. This is a deterministic playback cursor only: it uses nearest-sample output and does not implement Gaussian interpolation, ADSR/release envelopes, voice mixing, volume ramps, PMON, noise, IRQ address matching, or hardware clock contention. A non-repeating loop-end stops the cursor; exact envelope release behavior remains deferred.

Synthetic tests cover key-on address conversion, ADPCM sample stepping, pitch increments, key-off, ENDX on non-repeat termination, repeat jumps, loop-start address capture, and zero-pitch behavior. These tests establish internal consistency, not cycle-accurate SPU compatibility.


The 24-voice playback coordinator dispatches key commands, sums envelope-scaled ADPCM cursors with int16 saturation, and aggregates ENDX. Each voice starts ADSR from ADSR1/ADSR2 on KON; KOFF and a non-repeating block end enter Release. ENVX is refreshed after each bus-rendered output sample. The envelope clock remains one tick per requested output sample, not a cycle-accurate SPU clock. Stereo rendering applies independent left/right per-voice volume generators, including direct signed phase and linear/exponential sweep modes, then applies independent main-volume generators (MVOLL/MVOLR) to the mixed channels. The current main-volume readback registers MVOLXL/MVOLXR expose the generator levels. Sweep and main-volume generators advance on each requested 44.1 kHz output sample using a deterministic shift/step accumulator; delayed register application, unusual high-shift behavior and exact hardware timing still require independent validation. The legacy mono sample pull remains available for tests. Gaussian interpolation uses the 512-entry PS1 coefficient ROM and four most recent ADPCM samples; its pitch fraction comes from bits 4..11 of the 12-bit fractional pitch counter. The SPU IRQA register now compares the programmed 8-byte-unit address against internal voice ADPCM fetches and manual/DMA sound-RAM transfers; a match sets SPUSTAT.IRQ and system IRQ9 when SPUCNT.IRQ enable is set, while clearing that enable bit clears the SPU-side flag. The four rotating 0x400-byte capture buffers are now written on each bus-rendered SPU sample: CD input left/right at 0000h/0400h and post-ADSR voice 1/3 mono at 0800h/0C00h. `PsxBus::render_spu_stereo_sample` accepts optional pre-volume CD input samples (defaults to silence), captures voice 1/3 from the same render tick, and advances a shared 512-sample ring index. Capture writes are gated by RAM_CTRL bits 3-2 and pass through the IRQA observer, enabling capture IRQs. The CD input pipeline is not yet automatically wired into this optional bus argument, and the sample-level capture schedule is not cycle-accurate. Reverb IRQ sources, PMON, noise, CD emphasis and cycle-accurate mixing remain unimplemented.


## Initial SPU ADSR envelope generator

`SpuAdsrEnvelope` models Attack, Decay, Sustain, Release and Off phases, with register-field decoding for ADSR1/ADSR2, a 15-bit envelope level and the documented shift/step accumulator. Key-on initializes the envelope to zero and begins Attack; key-off switches an active envelope to Release. The envelope is now integrated into each voice playback cursor. KON initializes the envelope from that voice's ADSR1/ADSR2 registers; KOFF and non-repeating sample termination enter Release. ENVX is read-only to the CPU and is updated in the voice register bank whenever the bus renders an SPU output sample. Sweep-volume mode, exact hardware clock cadence, cycle-level quirks and hardware edge cases remain unverified.

Synthetic tests cover initialization, attack progression, decay-to-sustain transition, release progression, key-off during attack, manual envelope assignment and reset. The algorithm follows the public PSX-SPX description and still requires independent hardware/reference-vector validation.


## SPU voice-register address decoder

`SpuRegisterFile` maps the 24 voice-register windows at 0x1F801C00..0x1F801D7F, key-on/key-off halfwords, and the read-only ENDX status into the voice-register bank and playback coordinator. It provides explicit access statuses for unaligned, unmapped, read-only and write-only operations, plus split 32-bit access for adjacent 16-bit ports. This is a partial SPU register window only. The voice/KON/KOFF/ENDX path is attached to `PsxBus`; the manual sound-RAM transfer ports are described below. Global volume, IRQ, reverb and the remaining control/status registers are not mapped.

Synthetic tests cover voice 23 addressing, 32-bit KON split into low/high masks, key-on dispatch, ENDX aggregation, main-volume MVOLL/MVOLR writes, current MVOLXL/MVOLXR readback and access permissions. The global SPU register map remains partial; PMON, noise, reverb controls, capture IRQ sources, CD/external input volume and other device registers are not all implemented.


## SPU bus integration milestone

The partial SPU register file is now owned by `PsxBus`. Aligned 16-bit accesses in the implemented voice/KON/KOFF/ENDX window are dispatched to the SPU register decoder; 32-bit accesses are split into adjacent halfwords. KON/KOFF writes are dispatched to the 24 voice playback cursors. The bus exposes the 512 KiB SPU RAM, voice-register bank, playback bank and a deterministic mono sample pull for tests/host integration. Device reset clears the voice registers, playback cursors and ENDX state.

This remains a deliberately partial SPU: byte accesses, most global registers, IRQ, PMON, noise, reverb and cycle-accurate timing are not implemented. ADSR, per-voice left/right direct and sweep volume, main-volume controls and MVOLX readback are connected to the bus sample-pull path. Synthetic bus tests cover voice setup, KON dispatch, ADPCM playback completion, ENDX readback, main-volume writes/readback, write protection, byte-access rejection and reset. The sample pull is not connected to a host audio device.


## SPU manual sound-RAM transfer FIFO

`SpuMemoryTransfer` implements the conservative CPU manual-write path described in the PSX-SPX SPU Memory Access notes. TSA (1F801DA6h) is stored in units of eight bytes and initializes a separate byte-addressed transfer cursor; TSA itself does not increment. DATA (1F801DA8h) accepts up to 32 queued halfwords. With RAM transfer control set to 0004h (normal transfer type) and SPUCNT bits 5-4 set to Manual Write (01b), queued halfwords are copied little-endian into SPU RAM and the internal cursor advances by two bytes per halfword. SPUSTAT currently mirrors the low six SPUCNT bits; busy, delayed mode application, DMA request timing, readback FIFO behavior, and transfer modes other than normal are not modeled.

The bus maps TSA, DATA, SPUCNT, RAM transfer control and read-only SPUSTAT at their documented halfword addresses. Synthetic tests verify queuing before Manual Write, TSA scaling by eight, halfword cursor advancement, SPUSTAT mode reflection and bus reset. This is a functional manual-write foundation, not a timing-accurate SPU memory controller. Reference: PSX-SPX, sections 7.7–7.8, Sound RAM Data Transfer Address/FIFO/Control.


## SPU DMA4 block transfers

DMA channel 4 is connected to the SPU memory-transfer endpoint for the documented SyncMode=1 block path. The channel requires DPCR channel-4 enable, a block-mode CHCR, a matching SPUCNT transfer direction (DMA Write for RAM-to-SPU or DMA Read for SPU-to-RAM), and the normal SPU RAM transfer control value 0004h. BCR block size is limited to the documented 16-word SPU FIFO capacity; block count and block size use the PS1 zero-means-65536 encoding, with a defensive total-word cap. Transfers update MADR by the completed word count, clear BA on completion, clear CHCR busy, and set DICR channel-4 completion status.

The implementation currently performs the complete transfer synchronously when the channel is armed or when SPUCNT is updated; it does not model per-word DREQ, FIFO backpressure, DMA arbitration, chopping windows, CPU stalls or cycle-accurate timing. Both directions are covered by synthetic tests, including SPU RAM contents, guest RAM readback, register completion state and DICR completion. This does not yet validate the DMA4 implementation against a physical console.

Reference: PSX-SPX DMA Channels and SPU Registers (DMA Write/Read sequence).

Bus-level regression coverage also verifies that both DMA4 RAM-to-SPU writes and SPU-to-RAM reads trigger the same IRQA comparator, set SPUSTAT.IRQ, and request system IRQ9 when enabled. This confirms the current software path only; DMA4 pacing and physical-console timing remain unverified.


## XA-to-SPU capture integration

`PsxBus::set_audio_pipeline()` attaches the XA decoder/CD-input pipeline as one unit. At each stereo SPU render request, the bus consumes one resampled CD PCM frame and supplies its left/right values to the SPU CD capture rings. If no decoded frame is queued, capture receives silence. The CD PCM is mixed into the audible SPU output path through CD_VOL_L/R before the main MVOL stage. It can also be routed to the reverb send bus when ATTR bit 2 is set; the interpolation/clock relationship remains an approximation.


## CD audio mixing

The SPU global CD input volume registers (CD_VOL_L/R at 1F801DB0h/1F801DB2h) are mapped as signed 15-bit direct volumes. The stereo renderer applies them to the resampled XA/CD input and adds the result to the voice mix before the main MVOL stage. CD capture buffers retain the incoming PCM samples before this volume stage. Reset initializes both CD input volume registers to zero. This is a functional sample-level mix path; hardware reset values, exact analog gain, emphasis and timing still require independent validation.


## SPU reverb DSP and routing

The SPU register file maps EVOLL/EVOLR (1F801D84h/86h), EON0/EON1 (1F801D98h/9Ah), ESA (1F801DA2h), and the 32 reverb configuration halfwords at 1F801DC0h..1F801DFEh. Reverb address registers are unsigned eight-byte offsets relative to the current halfword cursor; the cursor advances by one halfword per 22.05 kHz tick and wraps to ESA when it reaches the end of SPU RAM. Address resolution applies the hardware's conditional ESA addition on boundary crossing, rather than clamping every address below ESA. The DSP follows the documented register equations: IIR source mixing and same/cross reflection use Q14 products and the VIIR accumulator special case; four ACC comb taps use independent Q14 coefficients; two all-pass feedback stages use Q14 intermediates and signed negation saturation; EVOL applies signed Q15 gain. Intermediate 16-bit stages saturate where specified. Independent golden vectors now cover IIR destinations, ACC/APF output, FIR impulse delay and signed EVOL behavior.

The stereo voice mixer accumulates EON-enabled voice samples into a separate reverb send bus. CD input joins that bus when ATTR bit 2 is set. Reverb output is resampled back to 44.1 kHz, scaled by EVOLL/EVOLR, summed with the dry mix, then passed through the shared left/right main-volume stage. ATTR bit 7 gates writes to the reverb work area but does not suppress reads or wet output. `SpuReverbResampler` now applies the documented 39-tap coefficient set to the 44.1 kHz input history, advances the reverb callback at 22.05 kHz, and filters the wet return back to the output cadence using the alternating phase schedule. The converter is covered by a deterministic stereo/cadence test. Exact per-channel 44.1 kHz hardware scheduling, cycle timing and physical-console validation remain outstanding.

Reference: PSX-SPX / PSX Wiki SPU reverb formula and register map. These names are community reverse-engineered labels, not Sony-published register names.


## SIO1 asynchronous serial port foundation

`Sio1Controller` is mapped at 1F801050h..1F80105Eh. The CPU bus exposes the byte data register, 32-bit status register, and 16-bit mode, control, internal and baud registers. The model includes an eight-byte receive FIFO, sticky parity/framing/overrun flags, RX threshold selection, TX/RX/DSR interrupt enables, IRQ8 latching, CTS-gated host transmit delivery, and externally injected receive bytes. Disabling RX clears the receive FIFO; control reset clears the SIO1 registers and local line/error state.

This is a register/FIFO and host-transport boundary, not a cycle-accurate UART. Bit-level start/data/parity/stop timing, baud-clock countdown, exact receive sampling, electrical DTR/DSR and RTS/CTS wiring, and a concrete host serial/link-cable adapter are not implemented. The host integration must drive CTS/DSR and feed received bytes explicitly. Synthetic tests cover register widths, CTS-gated TX, FIFO order/capacity, sticky errors, RX threshold IRQ8 and reset behavior.

## SIO0 controller and memory-card foundation

`Sio0Controller` maps the SIO0 data, status, mode, control and baud registers at 1F801040h..1F80104Eh. The CPU bus exposes byte data transfers, the 32-bit status register, 16-bit mode/control/baud registers, port selection through CTRL bit 13, and the DSR/ACK interrupt path to system IRQ7. Synchronous SIO0 transfers advance eight serial bit periods per byte; asynchronous UART start/parity/stop framing is not applied to the controller's synchronous protocol. DSR pulse expiry is processed chronologically alongside transfer completions, including when one CPU-cycle advance spans both events; the nominal DSR pulse remains 100 CPU cycles. IRQ timing remains a deterministic approximation, not cycle-accurate hardware timing.

Each port contains a standard digital pad and a memory card. Digital pad command 42h returns the 41h/5Ah identifier and active-low 16-bit button state. The memory card implements a 128 KiB image (1024 sectors × 128 bytes), blank-card header/directory initialization, exact-size image import/export, and serial Get-ID (53h), Read (52h) and Write (57h) command paths with address and data checksums. The `PsxMemoryCardStorage` helper now loads and saves exact-size 128 KiB card images using binary files. Missing files are reported separately so the caller can retain a freshly formatted blank card; truncated and oversized images are rejected without modifying the current card. Save writes a uniquely named temporary sibling file, verifies write/flush/close, then replaces the destination (POSIX rename or Windows replace-existing move); failed writes leave the previous destination intact and remove the temporary file where possible. This protects readers from partially written images, but does not claim power-loss durability because directory/file synchronization is not implemented. Parent directories are not created automatically. `PsxMemoryCard` increments a generation counter when its image is formatted, imported or modified. `PsxMemoryCardSaveSession` uses that counter to skip redundant writes and exposes `flush_if_dirty` for the frontend to call at a safe emulation boundary.

Synthetic tests exercise SIO0 register access, port selection, IRQ7 acknowledgement, digital button polling, sector-zero reads, sector writes and readback, plus the invalid-sector read confirmation sequence (both invalid address bytes are returned before the transaction terminates). Four-slot multitap controller polling and independent memory-card addressing (81h–84h) are implemented and covered by synthetic tests; SIO1, exact FIFO overrun behavior, complete SIO IRQ timing, frontend frame-loop integration, durable fsync-level save guarantees, memory-card directory/filesystem semantics and physical-console validation remain open. `PsxMultitapMemoryCardSaveSessions` now coordinates four independent save sessions against frontend-supplied card pointers and paths; it reports each slot result separately, skips unchanged images through per-card generation tracking, and rejects null slot pointers. The frontend still owns path policy, slot-presence policy, safe flush scheduling and lifecycle wiring.


### DualShock-compatible analog controller protocol

The first controller implementation now supports the standard digital poll (ID 41h) and analog poll (ID 73h), active-low button bits, four centered 8-bit stick axes (right X/Y then left X/Y), and the PS1 configuration-mode command set used for analog enable/disable and controller information (43h, 44h, 45h, 46h, 47h, 4Ch and 4Dh). The 4Dh command records the configured small/large motor byte offsets; poll traffic is exposed as small/large motor values, but no host rumble backend is connected.

Synthetic SIO0 tests cover entering/leaving configuration mode, enabling analog mode, querying the mode state, polling all four axes, and the four-slot multitap 5A80 long reply with empty-slot padding. The implementation supports TAP=01 to request the next long poll, direct addressing of controller slots 1–4, and memory-card selection at addresses 81h–84h with independent card images and explicit presence controls. This is a protocol foundation: analog-button watchdog behavior, actual motor output, exact per-byte ACK/IRQ timing, pressure-sensitive DualShock 2 reports are not implemented.


## SIO1 transmit-cycle model

SIO1 transmission now advances from the machine's CPU-cycle scheduler. The baud period is derived from the reload register and mode factor, and the frame duration accounts for the configured data length, optional parity bit and stop-bit selection. Status distinguishes the transmitter-ready point after the start bit from the idle point after the complete frame. A second byte can wait in the transmit data register while the active frame completes, and the host-facing transmit queue receives bytes only at frame completion.

This is a deterministic register/timing model, not an electrical UART implementation. RX bytes are still injected by the host adapter rather than sampled from a serial line; parity/framing errors are supplied by that adapter. Bit-level waveform generation, asynchronous receive sampling, exact internal baud-counter readback, and a real link-cable/serial frontend remain unimplemented. Timing behavior must continue to be checked against hardware tests and known SIO1 timing measurements.

## R3000A write queue foundation

`nemesis::mips::CpuWriteQueue` models the PS1 four-entry W-buffer as a fixed-capacity FIFO of physical, word-aligned stores with byte-lane enables. It exposes FIFO retirement and the number of older entries that must retire before a read of a pending word. Unit tests cover capacity, overflow rejection, wraparound, byte lanes, ordering and read-after-write dependency lookup. This is a structural primitive only: CPU store enqueueing, queue retirement timing, same-address read stalls, KSEG1 drain behavior and DMA arbitration are not yet integrated, and no cycle-accuracy claim is made.
