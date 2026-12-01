# APFS design revision — SAFETY-AXIS REVIEW

**Review object:** Round 2 draft `dev-docs/APFS_DESIGN_REVISION.md` at `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb`, blob `72d5f188d0d04995193962c705013d6c1a99b60a`. Prospective target `main`, alpha.  
**Baseline:** Prior COWAR draft `7e563edd043a7f930920f020ee04f794bbc13327`, revised COWAR `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb` and root GWZ `c91d0c1e4b154ab6400c42fbd350fcb4606780f9`. Read the reviewed files and references from their committed blobs.  
**Date:** 2026-12-01  
**Axis:** Safety of whole-file clone eligibility, mutation, fallback and publication. Independent, adversarial, read-only. The other axis runs in parallel. Nothing here relies on it. Filed verbatim by the lane owner.

**Verdict: GO.** All three prior Safety blockers are closed in the design. No new findings.

---

## Prior-finding closure table

| ID | Disposition claimed | Verified on corrected tree | Status |
| --- | --- | --- | --- |
| P2-1 | Bind the physical allocation proof to the state actually cloned for both operations. | Retraced `P = B = 64 KiB`, `E = 192 KiB`, and the allocated zero interval `[80 KiB,96 KiB)` punched after source preflight. Content and EOF remain equal. The corrected seed check covers `[0,E)` and clone-back covers `[B,E)` on the untouched private clone, using a route qualified to preserve holes, or uses evidence that protects source allocation through the clone. The punched run therefore rejects fast handling in both directions. The dense control remains eligible. Lines 34–45, 102–103, 175–182 and 298–303 capture the checks and regression. | Closed |
| P2-2 | Establish isolation and safe discard before cloning. Normalize inherited access and restrictions before opening for data writes. | Retraced the `0444` source, an inherited mutation-blocking flag and a preparation failure. A safe metadata handle and mode change precede `O_RDWR`. An attribute the adapter cannot safely clear and discard disqualifies the fast path before cloning. Expected incompatibility after creating a disposable clone permits ordinary fallback only after verified discard. An I/O or cleanup fault stays an error before publication. Lines 76–110 and 318–322 encode those roles and outcomes for creation and clone-back. | Closed |
| P2-3 | Start from an empty inherited named-stream inventory and defer replay on clone parents. | Retraced a parent with a resource fork, a similar child with no fork and a second child with a different authorized fork. The parent remains fork-free until both dependent clones complete. Both children start with a verified empty inventory and final replay gives each object only its own selected streams. Under omission, all three forks are absent. The same neutralization discards any inherited archive-container fork before clone-back. Lines 94–110, 191–201, 240–251 and 327–331 encode these checks and tests. | Closed |

## Changed-range analysis

The patch adds clone-time allocation evidence, one private clone preparation rule for all three routes, deferred named-stream replay and explicit qualification cases. These changes refine the entry conditions and ordering inside the existing private staging boundary. They preserve the wire layout, parent construction and ordinary restore paths. I found no new architectural root cause.

The graph change limits the undirected forest to interchangeable directions with equal savings against each child's scratch cost and unconstrained scratch roots. I retraced its asymmetric example. Scratch A then clone B costs 11, both from scratch cost 15 and scratch B then clone A costs 16. The directed route selects the viable 11-cost plan. This change leaves parent-first staging, per-object identity and safe fallback intact.

## 0. Evidence base

- `git rev-parse HEAD` in each repository and `git rev-parse HEAD:dev-docs/APFS_DESIGN_REVISION.md` in the COWAR repository matched the exact tuple at the start and end.
- Read the full revised draft, its exact round-to-round diff and the merged remediation plan. Checked the committed workspace instructions, root design §§4–6 and root historical disposition. Rechecked the member wire contract for object and stream identity, the staged publication and readback in `include/gyldan/cowar/archive.h`, authorization and replay in `include/gyldan/cowar/restore.h`, and the resource-fork and no-replacement implementation in `platform/macos/native.cpp`. The revised member commit adds the remediation and review documents and changes the draft. Its production files are unchanged.
- Retraced all three original counterexamples using the revised text and an in-memory model. It confirmed the hole can leave byte equality and EOF intact while the new density gate rejects both directions. It also traced expected fallback versus preparation failure and the separate final fork inventories. No native APFS operations or builds ran for this document review.

## Problem, requirement provenance, and scope

The requested change is an APFS whole-file clone optimization using a demonstrably hole-free seed, the checked header at byte zero, a saved prefix and inferred clone-back under the unchanged COWAR 1.0 format. The shipped APFS adapter copies the relevant ranges. A whole-file clone can preserve source layout for the retained body, provided its admission and staging rules deal with concurrent allocation changes and inherited attributes. Peer clone-and-patch can use the same existing format and staging policy.

The density rule follows the operator's direction. The preparation and stream rules follow the existing isolation, cleanup and per-object replay contracts. These checks belong to the clone path and use ordinary capture or restore when the optimization cannot establish them. They require neither a new format feature nor a broader application locking protocol. The settled object is the design document. Existing implementation, release policy and platform evidence are references. No new prerequisite for ordinary archiving or restore was introduced.

## 2. Invariant analysis

- **Creation and clone-back content.** The prefix relocation and verified-map predicate retain the earlier disjoint coverage proof. A matching map proves source bytes for restored output. The separate allocation check proves whether the current clone is eligible. Exact EOF and verification against the committed map still precede publication and eligibility as a parent.
- **Preparation and publication.** The corrected sequence admits only clones that are isolated upon creation and can be discarded safely. It calls for checking relevant inherited-attribute races on mutable inputs, and for preparing the pinned clone before the first data edit. The expected-incompatibility path stays within private staging. Unexpected I/O and cleanup failures remain visible, and the publication path still requires atomic no-replacement.
- **Fork and hard-link identity.** A clone-back result can become a peer parent only after its unnamed stream verifies and while it has no named streams. Final replay follows per-object authorization. Omitted streams remain absent. Graph vertices still represent regular-file objects, and hard-link creation follows the ordinary identity path.
- **Scope of source stability.** The optimization can use stronger allocation and attribute evidence for a particular clone without imposing it on ordinary live capture. Existing unit-writer locking for recognized Gyldan files remains in force through capture verification and flush. It does not supply a whole-tree snapshot.

## 3. Risks and next action

The design still needs native APFS qualification for allocation reporting, safe attribute handling, injected failures and physical sharing. The existing-reader fixture evidence supports wire compatibility. It does not qualify the new native paths. Record this GO against the exact revised design and leave implementation and platform qualification to their own gate.
