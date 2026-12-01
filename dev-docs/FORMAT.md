# COWAR 1.0 wire format

This alpha profile stores a whole directory tree in one seekable file. Every COWAR-defined multibyte integer is big-endian. Payload, hash bytes and opaque native attributes retain their exact bytes. All offsets below are relative to byte zero of the archive unless marked logical. A field is a u32 byte length followed by exactly that many bytes. A vector is a u32 count followed by exactly that many records. IDs are zero-based indexes into their respective vectors.

## Envelope

| Offset | Size | Value |
| ---: | ---: | --- |
| 0 | 8 | ASCII `COWAR001` |
| 8 | 4 | u32 major version 1 |
| 12 | 4 | u32 minor version 0 |
| 16 | 4 | u32 archive page size P |
| 20 | 4 | u32 start B of full-page payload |
| 24 | 4 | u32 required feature mask, zero |
| 28 | 4 | u32 optional feature mask, zero |
| 32 through B−1 | B−32 | Required zero padding |
| B | variable | Distinct full P-byte pages followed by packed partial tails |
| M | L | Manifest |
| M+L | 8 | ASCII `COWEND01` |
| M+L+8 | 8 | u64 M |
| M+L+16 | 8 | u64 L |
| M+L+24 | 8 | u64 exact archive length M+L+64 |
| M+L+32 | 32 | SHA-256(header bytes 0–31, then raw manifest, then all 64 footer bytes with this digest zeroed) |

P and B are powers of two between 4 KiB and 1 MiB inclusive, B ≥ P. B can exceed P to make direct placement possible on a larger cluster. Full units precede every tail. Sorted by physical offset, indexed units cover [B,M) exactly. Unit IDs follow discovery order and can differ from physical order. There are no source physical addresses. The reader checks the commitment, bounds and padding before using the index. Complete verification hashes each used unit's exact bytes and rejects zero units. Archives with other versions or nonzero masks are refused by this reader. Future optional records require a defined bounded skip rule and cannot reinterpret names, data, maps or identity. Unknown descriptive field keys in this profile have explicit lengths and remain inert.

## Manifest in byte order

| Order | Encoding |
| --- | --- |
| 1 | u32 source name domain, 1 Linux, 2 Windows, 3 Apple |
| 2 | Vector of units. Each contains u64 offset, u32 nonzero length ≤ P and 32 raw SHA-256 bytes. |
| 3 | Vector of objects. Each contains u32 kind (1 directory, 2 regular file, 3 symlink), vector of metadata pairs (field key followed by field value), field symlink target, then vector of streams. |
| 4 | Vector of entries. Each contains u32 parent directory object ID, u32 child object ID and field native name. |
| 5 | Vector of field exclusion patterns selected at creation. |
| 6 | Vector of inert omissions. Each contains u32 parent directory ID, field omitted component and field nonempty reason. |
| 7 | Vector of field capture-loss messages. EOF of this vector must equal the end of the manifest. |

A stream contains field native name, u64 logical EOF and a vector of references. Each reference contains u64 logical byte offset and u32 unit ID. Regular files own exactly one unnamed stream and may own additional uniquely named streams. Directory and symlink objects own no streams. Only symlinks carry a nonempty target. Missing ranges up to the recorded EOF read as zero. Each mapped logical offset is P-aligned and ordered after the preceding extent. A short unit ends exactly at EOF. Multiple streams or objects can reuse one unit. Every indexed unit must be referenced.

Object zero is the directory root. It has no parent entry. Entries introduce parents before their children. Every non-root object must be reachable. Only regular-file objects may have multiple names. A unique independent file remains independent even when it shares every payload unit. Names are exact POSIX byte strings or Windows UTF-16 code units encoded as reversible WTF-8. Components exclude empty strings, NUL, slash, dot and dot-dot. Destination checks add native restrictions, including reserved Windows names, separators and implicit stream syntax. Windows streams use the dedicated stream field. The Apple resource fork is named `com.apple.ResourceFork`. A capture omission cannot shadow a represented entry.

Each metadata key is unique within its object. Prefixes specify the native interpretation. POSIX mode, UID/GID and Linux/Apple flags are u32. POSIX times and native Linux/Apple birth times use i64 Unix seconds and u32 nanoseconds below one billion. Windows attributes are u32. Windows birth/access/write/change times are u64 counts of native FILETIME ticks. Windows security records contain SDDL text with SID principals and captured rights. Native EA/xattr data and Windows symlink reparse buffers retain native bytes. The user-facing restoration policy is described in the [member README](../README.md).

## Limits and placement

The manifest is limited to 64 MiB, individual fields to 8 MiB, vector counts and aggregate mapped references to 1,000,000, directory depth including root to 256, path length to 32,768 bytes, and the sum of expanded entry path lengths to 64 MiB. The aggregate logical stream ceiling including holes is 16 TiB. A caller may lower the extraction ceiling. Portable format bounds also constrain dense input. For example, a million nonzero 4 KiB map references cover about 3.8 GiB of densely mapped data, even when every reference points to one unit. A larger P extends this practical limit. The source tree also needs enough native handles to retain observed multiply linked objects, and extraction needs handles for staged directories.

Creation hashes a page, compares the actual candidate bytes, and assigns a new unit only on inequality. The public digest belongs to the unit. The candidate bucket can be replaced in tests without weakening integrity checks. New contiguous compatible runs, up to 4 MiB, are submitted directly between source and archive handles. Equal offset residues permit a copy prefix, cloneable interior and copy suffix even when P differs from device alignment. An unsupported operation, incompatible range or cross-volume pair uses exact observed bytes. Unexpected I/O errors fail. The writer reads the placed bytes back. Packed unique tails are temporarily spooled until the full-page region closes. Restore performs the analogous guarded clone or copy after verifying each referenced unit. The final lengths preserve sparse suffixes regardless of target allocation.

Linux uses FICLONERANGE with explicit positive lengths that stay inside EOF. Windows uses FSCTL_DUPLICATE_EXTENTS_TO_FILE with queried cluster geometry, prior destination sizing and sparse-file handling. The APFS range adapter copies data. Eligible whole-file cloning on APFS uses the same units and offsets defined above. [APFS CLI behavior](../README.md#apfs-whole-file-cloning)

Ordinary byte transfer remains portable. Copy-on-write divergence, filesystem metadata, partial pages, archive metadata and allocation granularity affect actual disk consumption.

## Golden empty directory

This synthetic Linux-domain archive carries one directory and no descriptive metadata. It is intentionally independent of local clocks, user IDs or filesystems.

```text
header       434f574152303031000000010000000000001000000010000000000000000000
padding      4064 zero bytes
manifest     eleven big-endian u32 values: 1 0 1 1 0 0 0 0 0 0 0
footer head  434f57454e4430310000000000001000000000000000002c000000000000106c
commitment   4012a6d8314831eed7bc099c68bc73ec762dadccf5ce27493a63745f52859303
```

The file is 4,204 bytes. Its SHA-256 is `fb6e34ba85cc246e11de3fd61bb6e84efb5e6e86e1c569678621abd1fc7aaa71`. The Python CLI fixture independently constructs the full vector and verifies and extracts it. The C++ wire test also checks the 44-byte manifest encoding.
