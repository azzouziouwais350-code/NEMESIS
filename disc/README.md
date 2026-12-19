# Disc module

The first implemented disc component is a metadata-only CUE sheet parser.

Supported declarations:
- FILE entries using BINARY (quoted or unquoted names).
- Track modes AUDIO, MODE1/2048, MODE1/2352, MODE2/2336 and MODE2/2352.
- INDEX timestamps in minutes, seconds and 75 Hz CD frames.
- Explicit PREGAP values and common descriptive metadata directives.

The parser validates track numbering, index ordering, timestamps and the presence
of INDEX 01. It preserves file-to-track relationships and sector-size metadata.

It does not open referenced files, read sectors, interpret subchannel data, infer
implicit pregaps, decode CD filesystems, or validate the actual binary image length.
CUE/BIN playback and multi-session support are not implemented by this parser alone.
