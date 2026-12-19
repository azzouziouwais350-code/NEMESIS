# Disc module

## CUE metadata parser

Parses BINARY FILE declarations, supported AUDIO/MODE1/MODE2 track modes,
INDEX timestamps and explicit PREGAP metadata. This stage validates the CUE
description but does not inspect the binary payload.

## CUE/BIN sector reader

DiscImage::open resolves FILE paths relative to the CUE file, normalizes path
aliases, and keeps one file-table entry for each resolved BIN path. It opens
each referenced binary image for validation, checks sector alignment and
validates track index positions. DiscImage::read_sector reads a raw sector for a track
and signed track-relative LBA. Negative LBAs are readable only when an
INDEX 00 exists in the image; a synthetic PREGAP is metadata and does not
contain bytes in the BIN file.

Current constraints:
- BINARY FILE declarations only.
- Each resolved BIN file must use one consistent sector size across all tracks that reference it. Repeated FILE declarations and lexical path aliases (for example `tiny.bin` and `./tiny.bin`) map to one file entry; track boundaries are resolved against the next track using that file.
- An explicit PREGAP directive is accepted once per track, including a zero-length pregap; duplicate declarations are rejected.
- Sector reads return the raw stored sector bytes (2048, 2336 or 2352 bytes).
- Raw 2352-byte Mode 1 and Mode 2 sectors validate sync, mode, EDC and (Form 1) P/Q ECC before exposing user data. Mode 2 Form 2 validates its duplicated subheader and EDC; 2336-byte Mode 2 sectors validate their subheader, EDC and (Form 1) P/Q ECC after reconstructing the omitted header.
- Integrity validation is detection-only: damaged sectors are rejected, not repaired. Subchannel decoding, CIRC correction and physical-disc error recovery are not implemented.
- No subchannel, multi-session, CHD, ECM, PBP or compressed-image support.
- Reads currently open the BIN stream per sector; a persistent buffered reader
  is a later performance improvement.

## CD-ROM user-data source adapter

`DiscImageTrackSource` adapts one explicitly selected track to the CD-ROM
controller's 2048-byte user-data sector interface. The caller supplies the
absolute disc LBA corresponding to that track's INDEX 01; the default of 150
is suitable only for a conventional single-track image whose INDEX 01 begins
at file frame zero. Supported layouts are MODE1/2048, MODE1/2352,
MODE2/2336 and MODE2/2352 Form 1. Audio and MODE2 Form 2 sectors are rejected.
The adapter does not infer a multi-track TOC, validate EDC/ECC, or perform
error correction.
