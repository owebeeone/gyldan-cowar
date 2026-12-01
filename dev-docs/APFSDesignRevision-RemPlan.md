# APFS design revision review remediation

The initial review at `7e563edd043a7f930920f020ee04f794bbc13327` returned
NO-GO on [Consistency](APFSDesignRevision-ReviewConsistency.md) and
[Safety](APFSDesignRevision-ReviewSafety.md). Both independently found
the allocation race and the inherited resource-fork problem.
Safety found a separate inherited-attributes problem. The two reviewers
reported five blocking findings across three root causes.

| Finding | Disposition | Closure test |
| --- | --- | --- |
| Consistency P2-1 | Require allocation evidence for the state actually cloned in both directions, using an isolated clone and qualified hole-preserving behavior or a stable source-allocation guarantee. | Retrace the original 4 KiB allocation-only change in a 64 KiB page between preflight and clone. With identical bytes and EOF, require the check to select ordinary handling. Show the dense control can still qualify. |
| Safety P2-1 | Use the same allocation rule for the complete source seed and the clone-back body. Keep integrity and real I/O checks on their current paths. | Retrace the retained 16 KiB zero run at 80–96 KiB and test both creation and clone-back. With the hole punched before cloning and bytes/EOF unchanged, require a private discard and ordinary handling when otherwise allowed. |
| Safety P2-2 | Admit only native clones that are isolated at creation and safely discardable. Bound metadata normalization by safe opening and complete it before altering data. | Retrace a readable `0444` file, a mutation-blocking inherited flag and a preparation failure. Check that the optimizer can either safely normalize the private clone or take the ordinary route after cleanup, with genuine I/O failures still visible. |
| Consistency P2-2 | Start every clone-back and peer clone with an explicitly empty inherited native-stream inventory. Apply only the current object's authorized streams after its last dependent clone. | Retrace a resource-fork parent, children with absent or distinct forks, and an archive container with a fork absent from the manifest. Check each final stream inventory under replay and omission. |
| Safety P2-3 | Use the same explicit native-stream neutralization and deferred replay, preserving per-object authorization and identity. | Retrace authorized replay for the parent and both children. Require no fork on the first, only the distinct fork on the second and the parent's original fork on the parent. Repeat with omission. |
| Consistency P3-1 | Clarify the optional forest optimization using equal directed savings, interchangeable directions and unconstrained roots. Use the directed plan otherwise. | With scratch costs 5 and 10, and bidirectional clone cost 6, require scratch A then clone B, total 11. |

This is one design patch. The changes refine checks inside the existing
private staging boundary. Wire semantics, clone topology options, fallback
and publication stay on the existing design paths. The same two reviewers
will retrace the original counterexamples on the corrected committed draft.
Native platform qualification remains implementation work.
