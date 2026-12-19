# Disc module

## CUE metadata parser

Parses BINARY FILE declarations, supported AUDIO/MODE1/MODE2 track modes,
INDEX timestamps and explicit PREGAP metadata. This stage validates the CUE
description but does not inspect the binary payload.

## CUE/BIN sector reader

DiscImage::open resolves FILE paths relative to the CUE file, opens each
referenced binary image for validation, checks sector alignment and validates
track index positions. DiscImage::read_sector reads a raw sector for a track
and signed track-relative LBA. Negative LBAs are readable only when an
INDEX 00 exists in the image; a synthetic PREGAP is metadata and does not
contain bytes in the BIN file.

Current constraints:
- BINARY FILE declarations only.
- Each BIN file must use one consistent sector size across its tracks.
- Sector reads return the raw stored sector bytes (2048, 2336 or 2352 bytes).
- No CD-ROM sector sync/header/EDC/ECC decoding or correction.
- No subchannel, multi-session, CHD, ECM, PBP or compressed-image support.
- Reads currently open the BIN stream per sector; a persistent buffered reader
  is a later performance improvement.
