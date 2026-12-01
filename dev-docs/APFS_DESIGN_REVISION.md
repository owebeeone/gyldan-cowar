# APFS-friendly COWAR design revision

Draft for discussion. Prospective target is `main`, alpha. Both optimizations
use the existing [COWAR 1.0 wire format](FORMAT.md), including its byte-zero
header, version, feature masks, manifest and verification rules. The archive
carries no marker for APFS or its source file. Verbose diagnostics may report
the creation or restore path taken. The ordinary writer remains the default
and fallback.

| Operation | Proposed behavior |
| --- | --- |
| Local creation | Start the archive with a whole-file clone of one eligible dense input. Preserve its offsets beyond the header prefix. |
| Local extraction | Infer whether a verified archive can be cloned back into a file. Clone already restored files to accelerate similar peers where profitable. |
| Transfer and portable restore | Copy the archive as bytes and use the existing reader on any supported filesystem. |

Apple's public `fclonefileat` interface clones a whole file into an absent
name on the same filesystem. A subsequent write to either file is private
to that file. The clone can also inherit filesystem attributes, so both
optimizations use private staging and explicit metadata handling.
[Apple clonefile(2)](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/clonefile.2)

## Choose a seed for local creation

Choose at most one included ordinary regular-file object on the same APFS
volume as staging. Seed from its unnamed stream. Let `P` be the archive page
size, `B` the existing full-page payload start and `E` the candidate's
original EOF. The following checks define eligibility for the initial path.

- Use existing geometry. `P` and `B` are powers of two from 4 KiB to
  1 MiB, with `B >= P`. The overwritten prefix `[0,B)` contains one or
  more complete pages. Require `E > B` and `E % P == 0`. Candidates with
  a short final page use ordinary capture. Every byte of `[B,E)` can then
  remain in a full-page unit, and the next unit starts exactly at `E`.
- Require no actual holes anywhere in `[0,E)`. Use allocation evidence from
  the pinned file that reliably covers the entire range, including holes
  smaller than `P`. A byte scan cannot prove allocation. A seek query that
  reports the whole file as data when it lacks hole support, or an aggregate
  block count alone, is insufficient. If the adapter cannot establish
  reliable coverage for the file and volume, use ordinary capture.
  A source allocation scan is preliminary unless a trusted stability
  guarantee protects allocation through the clone. Otherwise qualify the
  provider's hole-preserving clone behavior and query allocation on the
  pinned, untouched private clone over `[0,E)` before changing its data.
  This check binds eligibility to the state actually captured, including
  a hole introduced between the source scan and the clone.
  [Apple lseek(2)](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/lseek.2)
- Read every page, including the prefix, and reject all-zero pages even when
  they are allocated. Require every seed page to have different contents.
  Hash to find candidate matches and compare bytes before declaring them
  equal. Repeated seed pages would force either duplicate physical payload
  or remapping of a retained offset, so they make the initial path
  ineligible. Equal pages in *other* files can reuse seed units.
- Apply the ordinary object, archive and map limits and check arithmetic
  before committing to the plan. Pin the candidate, establish its identity
  and check that source metadata can be handled safely. Respect the
  existing Gyldan unit-writer locks before scanning and cloning a
  recognized file, and hold them through capture verification and flush.
  Start with a bounded inventory, then run eligibility checks with the
  same source-change rules as normal capture. [Capture policy](../README.md#files-metadata-and-live-capture)

Rank eligible sources by the shared allocation likely to survive header
writes and appending, with a separate estimate for the eventual clone-back
and truncation. Charge for copying `B` bytes in each direction, clone
setup, verification reads and any additional scanning. Prefer candidates
with an EOF on an effective allocation-group boundary when measurements
show a benefit. Choose the smallest supported `B` for the selected
geometry unless measurements favor a larger prefix. The byte layout
requires alignment to `P`. APFS's reported block size, actual unsharing
granularity and the choice of `B` affect cost. Writing next to `E` can
unshare the last allocation group even when `E` is page-aligned. Charge
this cost rather than inserting unchecked bytes or padding. Use a
conservative estimate or ordinary capture when savings are unclear.
The 16 KiB unsharing seen on Apple Silicon is a measurement to reproduce
on target volumes. [APFS allocation observations](https://github.com/natbro/apfs-compact/blob/main/README.md#clone-granularity)

## Prepare a private whole-file clone

Use this staging rule for source seeding, archive clone-back and peer
cloning. Before calling the clone operation, admit only inputs for which
the adapter can enforce isolation from the moment of creation and can
safely discard the cloned entry even if preparation fails partway.
Use a new name in a verified private directory, descriptor-relative
operations, owner-copy suppression and no source ACL copy request. Check
source modes, flags and other inherited attributes against the adapter's
safe-open and cleanup route. Reject the optimization if the clone might
inherit an access grant that bypasses isolation or a restriction that
the adapter cannot safely clear from the clone. For mutable inputs,
an attribute preflight by itself is insufficient. The native route
must enforce isolation and discard despite any possible inherited
attributes, or have trustworthy evidence that the relevant source
attributes stay stable through the clone. The ordinary copy route
still uses the usual source-read and new-file staging rules.

Pin and identify the clone using a safe metadata handle before relying
on a writable data handle. Establish the normal private staging access,
clear inherited mutation or removal restrictions, remove inherited
native attributes that this stage would not otherwise carry, and clear
and confirm absence of inherited named streams, including the Apple
resource fork. Complete this preparation before overwriting, appending,
truncating or reopening for data writes. For example, a clone of an
owner-readable `0444` file may need a safe mode change before an
`O_RDWR` reopen. Metadata preparation must preserve data allocation
until any required density check on the private clone has run.
[Apple clonefile(2)](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/clonefile.2)

When expected incompatibility prevents safe preparation, use the
ordinary path after verifying safe discard of any private clone.
Unexpected I/O, failed cleanup or a loss of isolation is an error
and prevents publication. A stage whose final permissions or streams
have been replayed cannot be a clone parent.

## Build a 1.0 archive around the clone

1. Register the seed's full-page units in the canonical dictionary before
   placing any other data. Record each logical page's SHA-256 and compare
   equal-hash candidates using pinned observed bytes. Keep the first `B`
   bytes in a bounded buffer. Clone from the pinned descriptor into a
   verified private staging directory under the clone preparation rule.
   Check the pinned clone's length, allocation and bytes against the
   eligibility checks and capture observations before relying on it.
   Apply the existing source identity and live-capture checks. The seed
   can still be a member of a tree captured under the ordinary
   live-observation contract.
2. Reserve the archive's `[0,B)` for the ordinary 32-byte header and
   required zero padding. Map each seed logical page at offset `x` in
   `[B,E)` to the full unit at physical offset `x`. Map each seed prefix
   page at logical offset `x` in `[0,B)` to a full unit at physical offset
   `E + x`. Copy the saved prefix into `[E,E+B)` in that order. These
   relocated pages are canonical just like the retained pages. Overwrite
   `[0,B)` on the staged clone only.
3. Append additional distinct full pages from `E+B`, then packed short
   units, the ordinary manifest and the ordinary footer. Other streams
   can reference seed units at either placement after byte comparison.
   The full pages and tails cover `[B,M)` exactly, where `M` is the
   manifest start. A tail may end immediately at `M`. Other files keep
   the existing sparse map semantics. Their holes need no payload space.
4. Keep the archive file's own attributes and stream inventory under
   the normal archive-file policy. Capture the source's selected
   metadata and streams from the source under the ordinary manifest
   rules.

| Archive byte range | Contents |
| --- | --- |
| `[0,B)` | Checked COWAR 1.0 header at byte zero and zero padding |
| `[B,E)` | Canonical retained full pages at their seed logical offsets |
| `[E,E+B)` | Canonical prefix pages in logical order |
| `[E+B,M)` | Additional canonical full pages, then packed short units |
| `[M,archive EOF)` | Ordinary manifest and footer |

A capability or eligibility failure can discard the private clone and
use the ordinary writer. A detected source change, short read,
integrity failure, disk-full or unexpected I/O error follows normal
error handling. Verify the complete staged file with the existing 1.0
reader before flush and no-replacement publication. A normal byte copy
carries all the payload and can be verified and restored by an existing
reader after deleting the original tree.

## Infer clone-back from a verified archive

During extraction, use the existing parser and integrity checks on the
pinned archive before looking for a candidate. Take `P` and `B` from
the validated header and `M` from the validated footer. For each regular
object's unnamed stream, use its own EOF as `E`. Its ordinary map must
prove all of the following.

- `E > B`, `E % P == 0` and checked `E+B <= M`.
- It maps every logical offset `0, P, …, E-P` exactly once. Every
  referenced unit has length `P` and verified nonzero contents.
- Each unit's archive offset is exactly `E+x` for `x < B` and `x` for
  `B <= x < E`. In the current validated unit table these intervals
  account for every byte of `[B,E+B)`. The ordered offsets imply distinct
  unit IDs. Check candidate content uniqueness with byte comparison in
  equal-digest buckets if the current reader has only checked each unit's
  digest and nonzero contents.
- The archive and staging location support whole-file cloning on the
  same APFS volume. Require reliable allocation coverage of the inherited
  `[B,E)` range on the actual private clone before changing its data, or
  on the pinned archive under a trusted stability guarantee that protects
  allocation through the clone. Use the same qualified hole-preservation
  rule as creation for the private probe. The map describes logical
  coverage, while these checks establish current allocation. Neither
  requires knowing how the archive was produced.

An archive from any writer can match this shape. The checks prove exactly
which bytes the clone inherits and which bytes it must replace. Two
independent file objects can also qualify from the same page sequence.
Each remains an independent object after restore. Report eligibility as
a derived observation. A valid archive or object that fails the shape or
capability check uses normal restore.

Prepare the private clone of the pinned archive, including checking its
required allocation and confirming absence of any inherited archive
fork. Truncate it to `E` and write all `B` prefix bytes from the
verified units in order. Verify the complete restored unnamed stream
against its committed map and exact EOF before using it as a parent
or publishing. Every page is mapped, so no data-fork range needs clearing
or punching. At final replay, create only the current object's authorized
streams and verify their inventory and bytes under the ordinary policy.
If this object serves as a peer parent, defer named streams and final
metadata until its last dependent clone. Create in-tree hard links
through the normal object-identity path. An integrity failure aborts.
The ordinary sparse writer handles files with holes and other ineligible
cases.

## Clone similar files during extraction

This works on any archive with the existing logical stream map. Group outputs
by target APFS volume. Use one vertex per regular-file object, regardless
of its hard-link count. Plan the unnamed stream and handle native streams
separately under the existing authorization and fidelity rules. Select
parents only from within this restore. For a candidate pair, equal canonical
unit IDs at equal **logical** offsets establish matching verified content.
For layouts or identities where IDs differ, use verified byte comparisons
before treating bytes as equal. Repeated content shifted by a page can
help archive deduplication. A whole-file clone preserves offsets, so such
a shift normally gives no clone savings.

Bucket files by measured allocation-group fingerprints of their same-offset
maps. Suppress all-hole buckets and cap the fan-out of popular buckets.
Keep only a bounded number of promising neighbors per object, using verified
equal data as evidence for sharing. Score each candidate edge by the cost
avoided versus building the child from scratch. Charge once per touched
granule, including writes, hole clearing and unsharing, and estimate clone
setup, shrink/extend, tails and verification. Matching holes can avoid
clearing but contribute zero shared payload bytes. Drop nonpositive edges.
Use a deterministic maximum-savings spanning forest only when edge
directions are interchangeable, the directed savings against each child's
scratch cost are equal, and any vertex can be a scratch root at its
baseline cost. Use the directed plan when including non-scratch root
options or root constraints. Add a super-root with scratch-build edges
and choose a minimum-cost rooted
directed branching using actual parent-to-child costs. The super-root can
also offer a verified seed's clone-back cost when it is available. If
scratch A costs 5 and scratch B costs 10, a clone costing 6 in either
direction only saves work for A → B. Build A before cloning B for a
total cost of 11.
These optimizers are exact only on the retained candidate graph and under
the stated cost model. [Related work on file reference graphs](https://research.engineering.nyu.edu/~suel/papers/cluster.pdf)

Build in parent-first order. A verified staged parent can have multiple
children. Prepare each clone in private, set the correct length, overwrite
changed data from verified canonical units, and clear missing ranges that
inherited data. Preserve bytes outside a patch or deallocation range, and
verify the finished child against its full logical map and hole policy
before it becomes a parent. Keep potential parents data-stable and free of
named streams until their last dependent clone. Then replay each object's
own authorized named streams and final metadata, and verify its stream
inventory and bytes. Explicit omission leaves the omitted streams absent.
If preparation cannot establish an empty inherited stream inventory, use
scratch restore after safe discard. Reuse the existing no-replacement
publication, metadata, limits and failure handling. Scratch restore also
covers missing capabilities, incompatible sources, unprofitable edges and
plans that exceed a bounded work or handle budget.

## Worked fixture

Use `P = 4 KiB` and `B = 8 KiB`. The seed holds six different nonzero
pages `[A, B, C, D, E, F]`, with reliable allocation coverage through its
EOF at 24,576. A second file contains page `C`, a new full page `X` and
a 3-byte nonzero tail. These are the archive ranges before the manifest.

| Disk offset | Content | Seed logical offset |
| ---: | --- | ---: |
| 0–8,191 | Header and zero padding | — |
| 8,192 | C, also referenced by the second file | 8,192 |
| 12,288 | D | 12,288 |
| 16,384 | E | 16,384 |
| 20,480 | F | 20,480 |
| 24,576 | A, saved prefix | 0 |
| 28,672 | B, saved prefix | 4,096 |
| 32,768 | X, second file only | — |
| 36,864 | Three-byte tail, second file only | — |

The manifest starts at 36,867. Clone-back restores the seed by
truncating to 24,576 and copying the two saved pages over the first
8 KiB. A candidate with zero bytes across page `D`, any physical hole
inside a nonzero page, a repeat of page `C` in place of `D` or an
unaligned EOF uses ordinary creation. A valid archive with the prefix
pages in reverse physical order uses ordinary restore for the seed.
Peer cloning can still reuse matching pages at identical logical
offsets in the resulting restored tree.

## Qualification before acceptance

- Build a synthetic archive with the fixture offsets and the ordinary
  header, manifest and footer. Verify and extract it with an existing
  1.0 reader. Round-trip a normal byte copy after removing the source
  tree. Compare it with ordinary creation at the logical file and
  metadata level. Check that the original golden fixture still works.
- Exercise one-page and multi-page prefixes, an EOF exactly one page
  beyond `B`, EOF equal to `B`, partial EOF, and an EOF aligned to `P`
  inside a larger APFS allocation group. Cover an all-zero page at
  the prefix or body, known holes smaller than `P`, unavailable or
  inconclusive allocation evidence, and duplicate pages within and
  across the prefix and body. Verify equal pages across different
  files reuse seed units and unequal pages with matching lookup hashes
  remain distinct.
- In both directions, punch or inject a 4 KiB and a 16 KiB allocation-only
  hole after the source probe and before cloning, inside an otherwise
  nonzero page. Keep bytes, EOF and identity equal. The private clone
  must decline fast handling before data edits and the dense control must
  still qualify. Check correct ordinary output where normal capture
  rules permit continuing.
- Challenge inference with valid ordinary archives containing sparse
  maps, short mapped units, unrelated payload interleaved with the
  candidate, swapped or misplaced prefix units, and retained units at
  different offsets. Exercise a valid ordinary archive that happens to
  satisfy the predicate. A matching map with unqualified APFS allocation
  evidence must take the ordinary path. Check corrupt headers, padding,
  bounds, footer commitments and canonical data using normal validation.
- On real APFS, compare ordinary creation and extraction, peer cloning
  alone, and seeding with and without clone-back. Measure physical
  sharing where the OS exposes it, plus allocation deltas, wall time
  and bytes read and written on an isolated volume. Confirm divergence
  after writes to source, archive and output. Exercise busy Gyldan
  authority, clone-source substitution, inherited ACLs and named forks,
  unsupported and cross-volume clone, disk-full and injected I/O errors.
- In creation and clone-back, exercise a `0444` input, an inherited
  protective flag and an injected failure during clone preparation.
  Require a safe normalized stage or ordinary fallback after discard,
  without altering the source or a preexisting destination. Confirm that
  actual I/O or cleanup faults surface as errors before publication.
- For peer cloning, exercise multiple children from one parent,
  page shifts, a sparse child of a dense parent, asymmetric shrink/grow,
  and bounded graphs. Verify bytes, sparse output and ordinary fallback
  independently of the predicted savings.
- Clone a peer parent with a manifest fork to a child with no fork and
  another with a distinct authorized fork. Also clone back an archive
  with a container fork absent from the manifest. Check exact resulting
  stream inventories and bytes under authorized replay and explicit
  omission, and check that the source archive remains intact.

Treat the fixture as a wire-compatibility witness. APFS qualification
measures the effect of whole-file cloning and establishes whether
allocation reporting is reliable enough to enable seeding.
[Baseline validation](VALIDATION.md)
