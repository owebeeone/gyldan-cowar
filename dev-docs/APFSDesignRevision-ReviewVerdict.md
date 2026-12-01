# APFS design revision verdict

**GO.** The [APFS design revision](APFS_DESIGN_REVISION.md) is accepted at
COWAR commit `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb` after
[Consistency](APFSDesignRevision-ReviewConsistency-2.md) and
[Safety](APFSDesignRevision-ReviewSafety-2.md) both returned GO on that
revision. Acceptance covers the design for `main`, alpha. Native
implementation and platform qualification are subsequent work.

## Review ledger

| Round | Exact COWAR revision | Consistency | Safety | Disposition |
| --- | --- | --- | --- | --- |
| 1 | `7e563edd043a7f930920f020ee04f794bbc13327` | [NO-GO](APFSDesignRevision-ReviewConsistency.md), two P2 and one P3 | [NO-GO](APFSDesignRevision-ReviewSafety.md), three P2 | Both axes independently found stale allocation evidence and inherited resource forks. Safety also found a staging-attribute ordering defect. The [merged remediation plan](APFSDesignRevision-RemPlan.md) assigns all six findings closure cases. |
| 2 | `4a8beb604d531ccf1776b9e8d9c534a8595a0ecb` | [GO](APFSDesignRevision-ReviewConsistency-2.md), all three findings closed | [GO](APFSDesignRevision-ReviewSafety-2.md), all three findings closed | One remediation round. The same two reviewers independently retraced their counterexamples. No open findings. |

The reference workspace commit for both rounds is
`c91d0c1e4b154ab6400c42fbd350fcb4606780f9`. The accepted design blob is
`72d5f188d0d04995193962c705013d6c1a99b60a`. Its SHA-256 is
`3f36a5bcec10e5514414fecea05952e2843c93442db70d8ca1f786dfa53465d4`.
All review evidence lives in the COWAR member's
`codex/cowar-apfs-review` local branch.

## Accepted design

The fast path stays within COWAR 1.0. A seed must have no holes or all-zero
pages, a page-aligned EOF and distinct full pages. The archive retains
the body at matching logical offsets and stores the saved prefix directly
after the seed EOF. Clone-back eligibility comes from the verified map
and allocation evidence tied to the state actually cloned. The archive
uses the standard header, index and footer. Ordinary capture and restore
provide the fallback.

Private whole-file clones require safe isolation and discard before the
operation begins. Metadata preparation precedes data mutation. Native
streams are cleared from staging clones and replayed per object after
their dependent clones finish. Peer clone-and-patch can use any 1.0
archive with suitable verified same-offset matches.

## Evidence and open qualification

The lane owner checked the worked layout, modeled 80 bounded geometry
combinations and retraced the changed allocation, stream and graph cases.
The existing 1.0 executable verified and restored both a conforming
saved-prefix fixture and a valid swapped-prefix fixture. The placement
predicate accepted only the conforming map. The six existing Windows
Release CTest cases passed, including the golden wire fixture and CLI
round trip. Those runs used the baseline implementation.

Native APFS evidence is still needed for hole-preserving clone behavior
and allocation reporting, safe inherited-attribute handling and discard,
failure injection, and measured physical sharing and cost. The design's
qualification section defines those tests. This ledger records a
documentation-only gate with local commits.
