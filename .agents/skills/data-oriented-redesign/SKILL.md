---
name: data-oriented-redesign
description: "Use for any measured performance workload before choosing a fix: first decide whether the workload needs to exist (consumer output, minimal source-to-output path, delete or rebuild before optimising). Use for architecture-scale C/C++ or game-engine optimization, DOD/ECS/entity-component-system redesign, scene-graph and transform/attachment hierarchies, research application, system replacement contracts, AoS/SoA, immutable preparation, persistent precomputation/caching, benchmark result extraction, compact private state, bulk construction, incremental work, scheduling or SIMD. Requires an applied data/access and ECS processing design with a costed integrated endpoint, not citations or serial kernel wins."
argument-hint: "measured owner, existing evidence, required outputs, unresolved implementation boundary"
---

# Data-Oriented Redesign

## Using this skill in RenoDX

This skill was written for another project. Only the [Kelley note](../../../research/engine-design/kelley-practical-data-oriented-design.md) is included here. Links to `.github/instructions/`, other skills and other `research/` files do not exist in this repository: skip them and do not recreate them. Its rules about those files do not apply. `AGENTS.md`, nested `AGENTS.md` files, `docs/CXX_STYLE.md` and the user's instructions take precedence. RenoDX addons hook a finished game, so native object layouts are fixed; apply these ideas to data the addon owns, and to game work that can be skipped, reused, moved or replaced at a verified function boundary.

Use existing evidence and the current campaign owner. Do not reopen broad attribution
or turn a bounded source change into a new research campaign. The
[No Copium policy](../../../.github/instructions/base--no-copium.instructions.md) owns
qualification, accepted-owner continuation, quality, deletion and deployment gates.
[C++ conventions](../../../.github/instructions/base--coding-conventions.instructions.md)
remain mandatory, including all 28 review checks.

Optimize equivalent-output frame completion and complete workload cost, not code
prettiness or purity. Correctness/quality, deadlines and stability remain acceptance
constraints. Compare less recomputation with the memory, synchronization and publication
cost of reuse; async, zero allocation and fewer waits are mechanisms, not standalone
success metrics. Prefer the best supported coordinated design over isolated counters.

## Procedure

Start with the **First-Principles Workload Test** in No Copium: name the consumer output; follow the trigger chain
(what event makes the work run, which system owns it, whether that owner consumes the output) and size the whole
population a consumer could need; decide whether the measured workload needs to exist at all; design the minimal
source-facts-to-output path; and take the largest
option that keeps the output (delete → rebuild from source facts → redesign → optimise in place). Optimising
the hot function a profile names is the last option, not the first. An existing contract framed around that
function does not settle this question; revisit it.

When the workload builds state that is later destroyed and built again (streamed cells, spawns, menus, launches),
run [lifecycle-first](../lifecycle-first/SKILL.md) first: it decides the state's lifetime (resident or prepared-once
by default), and this skill then designs its representation. When the workload's items are actors or components,
run [instance-first](../instance-first/SKILL.md) as well: an actor per item is justified per output, never assumed
because the game uses one, and gameplay that needs an actor gets it through hydration on data-driven prerequisites.

0. Recover the existing **System replacement contract** from the active owner. If
   absent/inadequate, repair it in place from existing evidence: objective, actual
   outputs/consumers, replaceable internals, retained/replaced/adaptor cost and residual,
   research decision, integrated endpoint and next boundary. This is bounded design
   work, not permission for a new research/observer framework. Never select the next
   task merely because it is easier to prove locally.
1. Recover the locked pipeline, population, actual consumers and required output from
   its authoritative document/trace. Identify the exact implementation-changing gap.
   Nested envelopes and worker elapsed are not additive frame savings.
2. Map source → admission → preparation → independent state → execution → publication
   → retirement. Count justified items, changes, scans and useful outputs. Audit both
   content/relevance/representation and downstream execution, not just duplicate calls.
3. Search Docs MCP `scope="research"` using the relevant IDs below. Read decision,
   mechanism, limitations and provenance via `docs_read`; follow `next_offset` with the
   same content hash. Search hits are not full evidence. An explicit review set must
   be read completely; a normal design task need not load the whole library.
4. Compare efficient current-owner repair, coordinated changes and coherent redesign
   from the outset. **Apply** prepared-definition/private-state, access-pattern and
   batch-processing reasoning; work through ECS identity/composition/processor design.
   Framework adoption, pooling, async and SIMD remain costed choices, not a reason
   to skip the DOD/ECS design. Preserve useful accepted optimizations while
   evaluating replacements against the current optimized baseline.
   **Parallel/async cost includes the allocator:** count allocations per item before
   adding threads. In UE (GMalloc Binned2) a thread that allocates and publishes refills
   under one global mutex every 32 blocks per size class, so per-item cost rises with
   thread count (OBR S412: 2.3 → 9.5 µs per foliage body on 8 threads,
   [pitfall 122](../../../.github/instructions/obr--hooking-pitfalls.md#pitfall-122)).
   Shared definitions, bulk storage and deleted intermediates come before threads.
5. Close the chosen mechanism's actual source identity/writers/invalidation, aliasing,
   independent state, ordering, reentry, cancellation, deadline and teardown contract.
   An adapter is justified at a real representation boundary, not to conceal bad data.
6. Include preparation, conversion, copies, lookup, native publication, retained/peak
   memory and neighboring-thread effects in the counterfactual. Avoid leaf-only wins
   and double-counting. Don't build a new allocator/registry/fixture until the existing
   owners' residual limitation is demonstrated.
7. Implement or construct the complete bounded falsifier under the active authorization.
   Use deterministic parity/cardinality/lifecycle cases before asking for new runtime
   evidence. Integrate and measure natively before promotion; never substitute a
   microbenchmark for complete output/critical-path acceptance.

Before each subordinate test, name the replacement edge, measured changed-work
connection, actual product obligation, pass/fail integration edit and stop condition.
Then integrate or reject that edge; do not accumulate unrelated kernels. A synthetic
mutation is a recipe counterexample, not proof of a native writer. A local failure
does not reject a different representation and consumer design. If compatibility
facades reproduce the dominant cost, change the boundary rather than add another
layer. Research must change a design decision, not merely supply citations.

## Required DOD/ECS application

Maintain this inside the existing replacement contract, not a second research ledger.
Read relevant source assessments, then produce a concrete data/access design before
another mechanism-specific fixture. Unknown native fields are named open boundaries,
not filled with imagined ABI or used to retreat into the next easy helper.

| Design question | Required design artifact | Research to apply |
|---|---|---|
| What useful result is computed, from which data and how often? | Output-to-input dependency map, actual admitted/changed population and consumer deadline | EA-OUTPUT, DOD-DATA, RT-INCREMENT |
| What must be stored per instance versus per definition? | Named fields/records and writers, hot/cold/shared/private split, representation alternatives and validity owner | BQ-RESOURCE, KEL-LAYOUT/KEL-ENCODE, RT-PREPARE |
| How is data traversed and built? | AoS/SoA/AoSoA or other justified layout, bytes/indirections per pass where known, bulk construction and destruction; include joins and adapters | BQ-STORAGE/BQ-SPAWN, KEL-SOA/KEL-SPARSE, PBD-COMPUTATION |
| What is the ECS decomposition? | Logical identities, components/data groups, processor read/write sets, query population, indirect-write conflicts and composition/lifetime transitions | MASS-ENTITY/MASS-FRAG/MASS-ACCESS/MASS-EVENT |
| What owns execution and visibility? | Fused/split batches, hierarchy completion, one authoritative mutable state, first-use/publication/retirement boundaries | MASS-PROC/MASS-HIER/MASS-UNIFIED, RT-SCHEDULE/RT-PUBLISH |
| Which processor runs each step? | Two rows per processor (pass, task, loop): its CPU form and its GPU form, each priced on the thread or queue it runs on and on the frame's limiting stage, with where its inputs live, who reads its output (upload, readback), N against the GPU form's fixed cost, what it removes downstream, and whether its output needs a fixed order or stable slots. Neither form is the default: where the engine runs it today is no reason, and GPU-driven is not faster by default. Physics is the exception: its GPU form is the default and a CPU form carries its `Physics placement:` reason ([physics-gpu-first](../physics-gpu-first/SKILL.md)). The CPU row is priced as the SPMD kernel over SoA records that would replace the loop, not as the scalar loop that exists (ENG-ISPC-01 R2) | [GPU-DRIVEN-01 section 8](../../../research/gpu-workloads/gpu-driven-data-oriented-rendering.md#8-placement-when-cpu-work-takes-its-gpu-form), design target 9 |
| How is a CPU batch loop written? | A per-element kernel over SoA or AoSoA streams with uniform batch constants and varying items, membership lists in place of per-item branches, its vectorization read from the compiled output, its ISA set per file with a run-time CPU and OS check | [base--coding-conventions](../../../.github/instructions/base--coding-conventions.instructions.md#spmd-batch-kernels), [ENG-ISPC-01](../../../research/engine-design/ispc-spmd-cpu-kernels.md) ISPC-SPMD, ISPC-MASK, ISPC-SOA, ISPC-MULTI; KEL-SOA; AAL-CPU |
| Does the data form a tree (attachments, bones, rigs, TES `NiNode`s, cells)? | The relations it carries (ownership, spatial following, update order) and which split; pointer nodes or parent-first index arrays; the fraction of nodes changing per frame; the read contract (immediate or deferred, and each reader's rule for stale values); per-node versus once-per-frame publication to physics, overlaps, render and navigation; many small roots or a few deep trees | [HIER-01](../../../research/engine-architecture/data-oriented-hierarchies.md) HIER-SPLIT/FLAT/DIRTY/TIMING/PUBLISH/ROOTS/STORAGE, SG-ORIGIN, XFORM-STATE, MASS-HIER |
| Which work does this replace in the real system? | Current optimized baseline versus proposed complete path, removed/retained machinery, cold/warm/churn cost and residual; immediate integration edit and falsifier | RT-COMBINE, DOD-BUILD, MASS-DESIGN |

**Mechanism disposition must be specific:** applied → named data/processing change and
integration destination; rejected → actual conflicting consumer or unfavorable full
cost and the stronger design chosen; unresolved → exact missing fact and next action.
The design must actually use the applicable concepts, not just list these questions.
An ECS-style design can be a domain-specific store and bulk processors. Mass, another
library and bespoke C++ are implementation choices to compare only when they supply
needed services. No mandatory framework migration or artificial extra prototype follows.

No escape through caveats: OOP can contain efficient data and ECS can be inefficient,
but that observation is not a design. “No qualified port” in a historical assessment
means its runtime benefit was not established then; it does not mean its separable
mechanisms are unavailable or irrelevant now. If a source example omits damage or
uses lower fidelity, reject that configuration and still apply its useful independent
representation/processing ideas where the actual contract permits. A rejected SoA
layout may lead to compact AoS; a rejected global ECS migration may lead to a complete
data-oriented subsystem. Retaining the current object graph requires an affirmative
consumer/cost argument, not merely citing uncertainty or the old engine's existence.

Revisit the same design when new population, access, lifetime or consumer facts change
it; do not repeat the whole literature review or benchmark campaign at every helper.
The endpoint is integrated cheaper required work, not a completed application table.

## Persistent preparation and measurable results

Apply the canonical persistent-precomputation contract in
[No Copium](../../../.github/instructions/base--no-copium.instructions.md). For eligible
derived data compare runtime computation,memory-only preparation,disk-persisted
preparation and incremental rebuilds. Choose persistence when it materially benefits
the full path;do not preserve repeated computation simply because the stock engine
does it. Keep dynamic state dynamic and optimize its algorithms. Recover stable input
identity,dependency invalidation,format/algorithm compatibility and safe publication;
do not serialize live pointers. Cost loading/validation/reconstruction and initial/
partial rebuild as well as warm hits. Use project storage/scheduling/UI policy,not a
new generic cache framework or presumed storage limit.

For performance experiments use **Performance result extraction and architectural
review** in the [Tracy protocol](../../../.github/instructions/base--tracy-profiling-protocol.instructions.md):
preserve raw observations and emit matched baseline/candidate absolute times,delta,
time-reduction percentage,speedup,distributions,parity,scope and complete residual cost.
First build,valid-cache launch,cold/warm,miss and invalidation/rebuild are separate
cases where applicable. Correctness-only tests state **performance not measured**.
For major redesigns of bloated systems,1–15% or mixed/negative gains require a critical
review of retained work,adapters,admission,invalidation,cold costs and test fidelity.
Do not hide small results or fabricate a40–99% pass threshold. Expand an inadequate
replacement boundary rather than commissioning the next easy kernel. A large local
percentage still does not establish full-pipeline or game-frame benefit.

## Retrieve by decision

| Question | Canonical reference |
|---|---|
| Which state is actually shared/private? | [DOD-DATA/DOD-BUILD](../../../research/unreal-engine/data-oriented-design.md) |
| Immutable resources, identity, bulk spawning | [BQ-RESOURCE/BQ-SPAWN](../../../research/engine-design/bitsquid-data-oriented-entities.md) |
| Output-first runtime representations | [EA-OUTPUT/EA-PREFORMAT](../../../research/engine-design/ea-data-oriented-design.md) |
| Flat scratch, reentry, C++ lifetime | [PBD-COMPUTATION/PBD-CXX](../../../research/engine-design/performance-by-design-cpp.md) |
| Short keys, strings, safe wide comparisons | [STR-INLINE/STR-SIMD/STR-BOUNDS](../../../research/engine-design/strings-allocation-and-simd.md) |
| Packed formats, SIMD and CPU+OS support | [AAL-LOAD/AAL-CPU](../../../research/engine-design/aaltonen-data-layout-and-simd.md) |
| Pooling or delayed queries | [TL-DOD-POOL/DEFER/QUERY](../../../research/unreal-engine/tom-looman-data-oriented-sample.md) |
| Event storms versus dense scans or changed sets | [MASS-SCAN/MASS-EVENT/MASS-TAG](../../../research/unreal-engine/mass-entity-gameplay-design.md) |
| Broad write sets, processor serialization or oversized fragments | [MASS-ACCESS/MASS-PROC/MASS-FRAG](../../../research/unreal-engine/mass-entity-gameplay-design.md) |
| ECS chunk occupancy, shared-value groups and useful memory | [MASS-ENTITY/MASS-TYPE/MASS-MEM](../../../research/unreal-engine/mass-entity-gameplay-design.md) |
| Per-entity data most entities lack, or membership that changes per frame: sparse-set pools against archetype tables against one owned table, by measured change rate, join width and occupancy; editing a store while iterating it | [SPARSE-ECS-01 section 5, S1/S6/S12](../../../research/engine-design/seecs-sparse-set-ecs.md#5-the-storage-choice-this-note-records) |
| Pointer-heavy records or flags inflating hot storage | [KEL-INDEX/KEL-STATE/KEL-LAYOUT](../../../research/engine-design/kelley-practical-data-oriented-design.md) |
| AoS padding, field streams or rarely populated payloads | [KEL-SOA/KEL-SPARSE](../../../research/engine-design/kelley-practical-data-oriented-design.md) |
| Large variants, derivable state or pipeline intermediates | [KEL-ENCODE/KEL-RECOMPUTE/KEL-COMPILER](../../../research/engine-design/kelley-practical-data-oriented-design.md) |
| Rebuilding derived data after small source changes | [RT-INCREMENT](../../../research/engine-design/real-time-pipeline-architecture.md) |
| Stable inputs, repeated preparation or intermediate traffic | [RT-PREPARE/RT-SCHEDULE](../../../research/engine-design/real-time-pipeline-architecture.md) |
| Allocation/copy churn or retained generations | [RT-REUSE](../../../research/engine-design/real-time-pipeline-architecture.md) |
| Broad flushes, queue drains or first-use waits | [RT-PUBLISH/RT-COMBINE](../../../research/engine-design/real-time-pipeline-architecture.md) |
| The same derived state republished once per change (overlaps, transforms, collision, render, nav) | [XFORM-BATCH/XFORM-SCOPES/XFORM-STATE](../../../research/unreal-engine/scene-component-transform-batching.md) |
| Keeping actors/components as the identity layer while per-frame work moves to dense data | [Two layers, engine-architecture README §3](../../../research/engine-architecture/README.md#3-two-layers-what-a-scene-graph-is-and-where-the-data-oriented-part-lives); [SG-MASS-BRIDGE](../../../research/engine-architecture/ue6-scene-graph-mass-execution.md) |
| Many per-object ticks, or ticks that run with nothing changed | [SG-EXEC-SIGNAL](../../../research/engine-architecture/ue6-scene-graph-mass-execution.md) (signal-gated walk). Size dispatch against tick bodies first: in OBR the tick manager's own cost is 0.18 of 4.30 ms per frame, and UE6's merged, threaded object nodes are not implemented |
| Spawning or tearing down many similar objects one at a time | [SG-MASS-BATCH/SG-MASS-TEARDOWN](../../../research/engine-architecture/ue6-scene-graph-mass-execution.md) |
| Transforms or physics bodies written on every move | [SG-XFORM-LAZY/SG-PHYS-PUSH](../../../research/engine-architecture/ue6-scene-graph-mass-execution.md) |
| Game-to-render publication per change (render commands, dirty render state) | [SG-STATESTREAM/SG-MASS-RENDER](../../../research/engine-architecture/ue6-scene-graph-mass-execution.md) |
| A tree whose moves fan out (attachment chains, per-node republication, chained moves recomputing children) | [HIER-01](../../../research/engine-architecture/data-oriented-hierarchies.md): split relations, parent-first flat arrays, dirty subtrees only, a chosen read contract, once-per-frame publication. Size the traversal against what each node publishes first |
| Parallel processors over shared arrays: deriving the task graph and catching races | [RHI-SCENEDATA](../../../research/engine-architecture/ue6-rhi-rdg-scene-data.md) (declared read/write sets per task) |
| Derived copies (tables, records, GPU mirrors) rebuilt every frame whether their inputs changed or not | [RHI-SBT-PERSIST](../../../research/engine-architecture/ue6-rhi-rdg-scene-data.md) (versioned sources, listeners, per-copy slot deltas) |
| A CPU loop that appends, filters or buckets items (`push_back`, a culled list, a variable output per item, per-bucket lists) and whose result feeds the GPU | [GPU-DRIVEN-01](../../../research/gpu-workloads/gpu-driven-data-oriented-rendering.md#4-neutral-extraction-mechanisms) GPU-SCAN (count, prefix sum, write: compaction, expansion, binning), GPU-EXPAND (push or pull), GPU-ORDER (atomic or scan order). Price it against the CPU form by section 8. A dense list rebuilt by a scan is ordered but not stable: work that persists across frames needs stable slots (UE's ray-tracing instance list, render/ray-tracing) |

These rows are keyed by mechanism. When none matches a measured cost, search
`scope="research"` with the mechanism's own words before choosing a repair.

## Deliverable and counterexamples

Update the existing owner once with the measured population, source-to-consumer design,
required output, mechanism, full cost prediction, independent-instance/stale-generation/
reentry counterexamples, validation actually run and next executable boundary. Distinguish
prediction, offline proof and runtime acceptance. Persist rejected mechanisms without
closing the expensive owner merely because work is unique or required.

For UE lifecycle/representation use `unreal-realization-design`; for GPU resources use
`gpu-contract-review`; for GPU pass cost and GPU-side design use `gpu-workload-design`. No new game capture, framework migration, fidelity reduction or
subagent is authorized by loading a skill. Respect an active "continue until runtime"
contract after a fixture/build succeeds.