# APFS design revision — CONSISTENCY-AXIS REVIEW

**Review object:** Remediated draft `gyldan-cowar/dev-docs/APFS_DESIGN_REVISION.md` at `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb`, blob `72d5f188d0d04995193962c705013d6c1a99b60a`, targeting `main` / alpha.  
**Baseline:** COWAR `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb` and workspace `c91d0c1e4b154ab6400c42fbd350fcb4606780f9`. Reference files were read with `git show` at those commits.  
**Date:** 1 December 2026.  
**Axis:** Focused Consistency re-verdict. Independent, adversarial, read-only. The other axis runs in parallel. This report uses only evidence examined on this axis. Filed verbatim by the lane owner.

**Verdict: GO** — both P2 findings and the P3 finding are closed. No new findings.

---

## Prior-finding closure table

| ID | Disposition claimed | Verified on corrected tree | Status |
| --- | --- | --- | --- |
| P2-1 | Bind hole-free eligibility to the cloned state in creation and clone-back. | Retraced the original `P = B = 64 KiB`, `E = 192 KiB` case. A 4 KiB aligned zero range at 80 KiB is deallocated after an initially successful source probe. The bytes, EOF and identity stay equal. Under lines 34–45 and 175–182, testing the pinned, untouched clone detects the hole both in `[0,E)` and in `[B,E)`. The prior probe can only stand on its own if a trusted guarantee would rule out that interleaving. The in-memory model also declined the 16 KiB case and an unqualified probe. The dense control qualified in both directions. Lines 298–303 require both race tests and correct ordinary output where normal capture allows continuing. | Closed |
| P2-2 | Neutralize inherited named streams and replay only the current object’s authorized streams after its last dependent clone. | Retraced the resource-fork parent and the child with no fork. Lines 94–110 and 240–250 require a fork-free clone and defer parent replay, so verification of the child’s main bytes cannot silently accept an inherited fork. Extended the model to the second child with a distinct authorized fork. The resulting inventories were the parent’s fork, no fork, and the second child’s fork, respectively. Under explicit omission all three were absent. Lines 191–201 also require clearing a container fork before clone-back and leave the archive unchanged. Lines 327–331 require those regressions. | Closed |
| P3-1 | Use the undirected forest shortcut only for equal directed savings and interchangeable directions with unconstrained scratch roots. | Retraced scratch costs of 5 and 10 and clone cost 6 in either direction. The directed savings are 4 and −1, which excludes the forest shortcut under lines 226–230. The directed plan chooses scratch A then clone B, total 11, versus totals 15 for both scratch and 16 in the reverse direction. Lines 234–236 record the expected ordering and result. | Closed |

## Changed-range analysis

The patch adds allocation checks scoped to the clone actually used, a common preparation rule for private whole-file clones, explicit named-stream neutralization and replay, a precise forest-selection condition, and matching qualification cases. The new staging rule requires safe isolation and discard from creation. A restrictive inherited mode can be normalized on a safe metadata handle before reopening for data writes. An incompatible candidate can take the copy path after safe discard, and real I/O or cleanup failures remain errors. This ordering addresses the preparation failure described in the merged plan without requiring changes to normal extraction or publication.

The altered clauses stay within the authorized optimization and remediation. The exact payload layout, prefix arithmetic, footer, format version, ordinary reader, writer-lock scope and no-replacement publication are unaffected by the draft changes. No new architectural root cause was found.

## 0. Evidence base

- Start and end `git rev-parse` checks returned both expected commits and the same reviewed draft blob.
- Read the Round 2 Consistency prompt, the exact committed draft, the merged `APFSDesignRevision-RemPlan.md`, and the permitted draft diff from `7e563edd043a7f930920f020ee04f794bbc13327` to the revised commit. Relevant new spans are the draft’s lines 34–45, 76–110, 114–123, 175–203, 218–253 and 298–331.
- Rechecked the controlling root guidance and design clauses, including `COWAR_DESIGN.md:43,92,104,112`, `COWAR_IMPLEMENTATION_DECISIONS.md:8–13`, and `COWAR-ReviewVerdict.md:3–5`. Rechecked the member format and baseline at `FORMAT.md:25,39,51`, `README.md:62,69–74`, `VALIDATION.md:15`, and the relevant exact-revision excerpts from `wire.h`, `archive.h`, `restore.h`, `gyldan_lock.h`, `native.h` and the macOS and POSIX adapters.
- Ran read-only JavaScript models for the original counterexamples and their dense, authorized-stream and scratch-build controls. The supplied existing-reader fixture evidence remains the basis for the prior compatibility witness. I did not rerun the native executable, perform a build, or measure APFS allocation or sharing.

## Problem, requirement provenance, and scope

The operator authorized review of a hole-free APFS seed route and map-derived clone-back under existing COWAR 1.0. The shipped macOS adapter copies unique ranges. Whole-file cloning provides a possible local improvement while preserving ordinary portability, capture, verification and metadata policies. Apple documents that whole-file cloning carries inherited attributes. The metadata preparation and named-stream rules are necessary to make that optimization honor the existing output contract. The allocation check is necessary to establish the operator’s hole-free seed requirement. [Apple clonefile(2)](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/man/man2/clonefile.2)

The localized checks belong to the writer and extractor that select the optimization. A qualified allocation observation on a private clone is a supported design alternative to requiring a stable original through the probe and clone. Neither route adds a snapshot or lock prerequisite to ordinary archiving. The editable object is the draft. Code, wire definition, baseline policy and historical review records remain references. Native capability qualification remains an implementation dependency for enabling the fast path.

## 2. Invariant analysis

- For bounded powers of two `B ≥ P`, `B` is page-aligned. With `E > B` and `E % P = 0`, the retained units cover `[B,E)` and the saved prefix units cover `[E,E+B)`. Appending more full pages before short units gives the current reader’s exact coverage through `M`. A candidate with `E = B` or partial EOF still declines the route.
- The reader validates archive structure, exact index coverage and payload digests, including rejection of zero units. Clone-back resolves unit IDs to offsets, checks every seed page and checks candidate content uniqueness beyond the reader’s ordinary checks. The allocation decision uses separate evidence tied to the captured file state. Permuted IDs are harmless, while a swapped prefix or unrelated interleaved payload still declines clone-back without invalidating an otherwise valid archive.
- Source seeding, archive clone-back and peer cloning now share a common rule before data mutation. Private preparation preserves the ordinary stream authorization, including explicit omission. A regular file may become a peer parent only after its main data is verified and while its final native streams and metadata remain deferred.
- The corrected graph rule preserves parent-first staging and independent file identity. Uniform symmetric savings support an undirected forest. Directed costs or additional root choices can use the scratch-root branching objective. Neither selection supplies a format feature or a portable restore dependency.

## 3. Risks and next action

Real APFS allocation reporting, hole-preserving clone behavior, inherited attribute handling, effective unsharing and physical savings remain to be qualified. The design review verifies the specified behavior and closure cases.

File this re-verdict against the exact tuple and merge it with the other axis to resolve the design gate.
