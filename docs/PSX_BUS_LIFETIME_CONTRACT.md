# PSxBus Non-Owning Device Lifetime Contract

## Scope

`PsxBus` composes the CPU-visible PS1 devices and connects several optional
objects through raw pointers. These pointers are non-owning: attaching an object
does not transfer ownership, extend its lifetime, or make concurrent destruction
safe.

The caller must keep each attached object alive for as long as the bus can call
it. Detach or replace an attachment before destroying its target.

## Attachment inventory

| Attachment | Entry point | Use while attached | Lifetime rule |
|---|---|---|---|
| GPU DMA sink | `PsxBus(GpuDmaSink*)`, `set_gpu_dma_sink()` | DMA channel 2 forwards GPU commands | Keep the sink alive until replaced or the bus is destroyed. |
| GPU device | `PsxBus(PsxGpu*)`, `set_gpu_device()` | DMA plus GPU interrupt callback into the bus | The GPU must outlive the bus. Replacing it detaches the old interrupt callback; bus destruction detaches the current callback. |
| MDEC DMA endpoint | `set_mdec_dma_endpoint()` | DMA channels 0/1 | Keep an externally supplied endpoint alive while attached. The default endpoint is the bus-owned MDEC controller. |
| PIO DMA endpoint | `set_pio_dma_endpoint()` | DMA channel 5 | Keep the endpoint alive while attached. |
| CD-ROM sector source | `set_cdrom_sector_source()` | CD-ROM sector reads | Keep the source alive while attached. |
| XA ADPCM sink | `set_xa_adpcm_sink()` | CD-ROM decoded-sector delivery | Keep the sink alive while attached. This call clears the bus audio-pipeline shortcut. |
| Audio pipeline | `set_audio_pipeline()` | XA sector decoding and SPU CD-input rendering | Keep the pipeline alive while attached; this also installs it as the CD-ROM XA sink. |

## Detachment and replacement behavior

- `set_gpu_device(new_gpu)` detaches the previous GPU callback when the
  pointer changes, updates the DMA sink, and attaches the new GPU to the
  bus-owned interrupt controller.
- `set_gpu_dma_sink(sink)` detaches any GPU interrupt callback and treats the
  replacement strictly as a DMA sink; it clears the typed GPU-device pointer.
- `set_xa_adpcm_sink(sink)` clears `audio_pipeline_` before replacing the
  CD-ROM XA sink. Use `set_audio_pipeline(pipeline)` when the same object must
  also supply decoded CD PCM to SPU rendering.
- MDEC and PIO endpoint setters replace the DMA controller's non-owning
  endpoint pointers directly. An in-progress transfer uses the endpoint
  currently installed when its next device access is attempted.
- CD-ROM sector-source replacement is delegated to
  `CdromController::set_sector_source()`; an active read stream obtains
  subsequent sectors from the replacement source.

## Object graph and copy/move restrictions

`PsxBus` owns its memory, interrupt controller, DMA controller, MDEC/CD-ROM
controllers, SPU state and related internal devices. Internal wiring points
between these members is self-referential. The attached GPU also receives a
pointer to the bus-owned interrupt controller.

For these reasons `PsxBus` is deliberately non-copyable and non-movable. Its
destructor detaches the GPU callback, but it cannot make an already-destroyed
external GPU safe: the documented GPU-outlives-bus rule remains mandatory.

## Verified safeguards and regression coverage

The implementation and tests currently cover:

- GPU callback detachment when replacing an attached GPU.
- GPU callback detachment when switching to a generic DMA sink.
- GPU callback detachment when the bus is destroyed while the GPU remains alive.
- Compile-time rejection of copying and moving `PsxBus`.
- Replacing a blocked PIO DMA endpoint during an active DMA5 transfer: the old
  endpoint receives no data after replacement, the new endpoint receives the
  pending word, and the channel completes.
- Replacing a blocked MDEC DMA endpoint during an active DMA0 transfer: the old
  endpoint receives no data after replacement, the new endpoint receives the
  pending word, and the channel completes.
- Replacing the CD-ROM sector source during an active `ReadN` stream: the
  original source supplies the first sector and the replacement supplies the
  following sector.
- Resetting the bus during an active OTC DMA transfer with a pending IRQ:
  reset releases bus denial, clears DMA busy/interrupt state, and clears the
  interrupt controller status and mask.
- Resetting an attached GPU through `PsxBus::reset_devices()`: the GPU's
  private IRQ latch and the corresponding bus interrupt status are cleared.

These checks validate specific replacement and reset paths; they do not prove
that arbitrary external attachments are kept alive by callers. Concurrent
destruction remains outside the contract. The XA sink/audio-pipeline pointer
replacement path has been reviewed, but no dedicated replacement regression is
claimed here.
