# KEL-DOD-01 — Andrew Kelley: Practical Data-Oriented Design

## 1. Decision and scope

**Retain all five strategies as a worked representation-design reference.** The talk
explains how a high-population record can preserve its information while occupying
less memory, then follows that reasoning through a compiler pipeline. It does not
require ECS, a different programming language or removing all object-oriented code.

The complete supplied transcript and **12 screenshots** were reviewed. The five
strategies are **KEL-INDEX, KEL-STATE, KEL-SOA, KEL-SPARSE and KEL-ENCODE**. Supporting
sections cover cache reasoning, layout arithmetic, recomputation, the Zig case study
and application questions. These are knowledge-library admissions, not five qualified
local optimizations: **zero game implementation candidates are ranked or approved**.
Current game equivalents, superiority and payoff were not audited in this intake.

The central exercise is to find a common record, understand every consumer of its
information, and ask whether a different representation improves the complete workload.
Smaller records are a useful starting hypothesis, not a complete performance objective.
Lossless representation changes are compatible with required output; a new size limit,
weaker identity or reduced precision is a separate contract change, not free compression.

## 2. Provenance and review set

| Artifact | Evidence and boundary |
|---|---|
| Supplied video | [Andrew Kelley: A Practical Guide to Applying Data Oriented Design (DoD)](https://www.youtube.com/watch?v=IroPQ150F6c) |
| Live metadata | YouTube channel **ChimiChanga**, duration **46:40**; description credits Handmade Seattle and explicitly says the uploader is not the copyright owner |
| Credited original | [Vimeo 649009599](https://vimeo.com/649009599), linked by the re-upload; fetch returned a human-verification page, not the talk |
| Speaker | Andrew Kelley, introduced as president and lead developer of the Zig Software Foundation; transcript's “Kelly” normalized to the supplied title's spelling |
| Primary reviewed content | Entire user-supplied transcript, from the opening/background through the five strategies, compiler stages and closing summary; all 12 images below |
| Supporting article | Andre Weissflog, [Handles are the better pointers](https://floooh.github.io/2018/06/17/handles-vs-pointers.html), complete extracted article including its 28-Nov-2018 update |
| Language reference | [cppreference: Object](https://en.cppreference.com/cpp/language/objects), complete extracted page; practical reference for representation/alignment, not the normative C++ standard or target ABI |
| I/O reference | [POSIX.1-2024 writev](https://pubs.opengroup.org/onlinepubs/9799919799/functions/writev.html), complete extracted page for the vectored-I/O claim |
| Review date | 2026-10-07 |

Fetched artifact identities on that date:

- YouTube HTML: `bb4223636fe14d9501816d88f66bb29190bbcf5459451fbd32229b266d425f22`.
- Weissflog article HTML: `c1fdadb137325737be4aae902a7f9fb9460e18fb15d06056f0f6ee5e10b0dbd0`.
- cppreference HTML: `9402a4f57fbe26d256e3c27f2f285e4cd6f0ca80276fee73710a3570e27d186f`.
- POSIX writev HTML: `41b9c0e459ac73b37147d6c05bb80114fdff87dbd8763b56a48c309154be6b8a`.

These hashes describe fetched pages, not the supplied transcript or screenshot files.
Original attachments were not saved as repository assets. This is original analysis
with source locators, not a full transcript/slide mirror. No original video playback,
publication date, slide deck, gist, benchmark script, compiler commit, current Zig build
or exact benchmark hardware/flags was verified. An exact-title/slides search produced
no results; that is a discovery limitation, not proof the artifacts do not exist.

Discovery scope was one user-selected talk plus its explicitly relevant handle article
and two bounded corrective references, not a broad literature survey. Richard Fabian's
book, Mike Acton's talk, the IT Hare chart and other linked talks were mentioned, not
independently admitted through this note. The personal background motivates the lesson
but is not performance evidence. The five-strategy extraction does not depend on those
unreviewed sources or on a particular current Zig implementation.

Transcription normalization: “Malik” means `malloc`, “cash” means cache, “buol” means
`bool`, “as/ASC” means AST and the untyped IR discussion means ZIR. Slide notation is
Zig-style; historical language/API statements are not claims about Zig today.

### 2.1 Screenshot locators

| Image | Visible content | Qualification retained |
|---|---|---|
| S01 | Cache-line/main-memory mental model; typical 64-byte line | Simplified cache model, not exact latency, replacement or coherence behavior |
| S02 | u32, bool, untagged union, struct alignment/size table | Explicit assumed layout, not all-language/all-ABI guarantees |
| S03 | u32/u64/u32: alignment 8, size 24 | Internal and tail padding contribute |
| S04 | u32/u32/u64/bool: alignment 8, size 24 | Adding one bit of state increases this record's stride by eight bytes; bool itself is not eight bytes |
| S05 | Four pointers replaced with four u32 indices | 32 to 16 bytes on the assumed 64-bit model, with a bounded index domain |
| S06 | Five u32 fields, 20 bytes; type-safety warning and handle article | Handles need domain and lifetime semantics, not just narrower integers |
| S07 | Monster with animation pointer, HP, y, alive: 24/16 bytes | Reported 63/31 unused bits are information/stride accounting, not just padding bytes |
| S08 | Alive/dead arrays, no bool: 16/12 bytes | State represented by membership; container/transition costs are additional |
| S09 | Animation index plus partitioning: 12 bytes; active-only iteration | Smaller payload and less irrelevant scanning are separate effects |
| S10 | Rare held-item data in a hash map: reported 366 to 198 KB | Capacity/metadata and 10% occupancy assumptions matter |
| S11 | Encoding tags, common data and clothed-human side array: 17-byte average | Population-weighted payload, not the size of one C++ object |
| S12 | Summary of the five strategies | Conditional techniques, not unconditional coding rules |

The AoS-to-SoA diagrams and compiler benchmark slides are described in the transcript
but are not among the supplied images. Their exact printed tables were not recovered.

## 3. KEL-CACHE — Make the working set useful, not merely smaller on paper

The talk's cache model asks how much useful work each fetched line supports. Dense
records can reduce line demand, allocation metadata and cache/TLB pressure. Fewer bytes
may keep more useful state near the CPU and reduce traffic between pipeline stages.
High record count magnifies even small per-record overhead.

Retain the model without literalizing it:

- Cache-line size is hardware-specific; 64 bytes is an assumption for these examples,
  not a universal property. A miss at one cache level need not reach main memory.
- Accessing a new address does not necessarily evict useful data. Capacity, associativity,
  reuse, prefetching, write allocation and competing threads affect behavior.
- Arithmetic can be cheaper than a dependent memory access, but latency and throughput
  differ. Independent misses can overlap; expensive arithmetic can dominate. Cache
  levels do not universally differ by one order of magnitude each.
- A heap allocation can cause kernel work or faults, but `malloc` does not imply a
  syscall on every call. Allocator caches, size class, contention and initialization
  contribute their own costs.
- Data compression can increase decoding, branching, random side-table access or false
  sharing. Minimum footprint, fewest cache misses and minimum elapsed time are not
  interchangeable goals.

Choose a measured, materially costly population in an optimization task. Track useful
payload, allocated capacity, working set, resident/peak memory, access order and complete
pipeline timing separately. A large but cold record pool need not own the frame stall.

## 4. KEL-LAYOUT — Alignment explains why one flag can enlarge a record

The worked examples assume eight-bit bytes, u32 size/alignment 4, u64 size/alignment 8,
bool size/alignment 1, ordinary ordered aggregates and no packing/over-alignment. In
that model place each member at its required aligned offset, then round the total to
the record alignment for a valid array stride. The relevant aggregate alignment is the
largest **alignment requirement**, not necessarily that of the largest-sized member.

| Ordered fields | Offsets | Alignment | Size |
|---|---|---|---|
| u32, bool | 0, 4 | 4 | 8 |
| u32, u64, u32 | 0, 8, 16 | 8 | 24 |
| u32, u32, u64 | 0, 4, 8 | 8 | 16 |
| u32, u32, u64, bool | 0, 4, 8, 16 | 8 | 24 |

In the last row, the extra byte holding the bool and seven tail-padding bytes enlarge
the previous record by eight bytes. One meaningful bit uses an additional 64 bits of
stride; this does **not** mean a language requires a 64-bit bool. An untagged union of
u32/bool is size/alignment 4 in this model, but does not itself store which alternative
is active. A tagged union/variant has a discriminator and possibly additional padding.

All calculations here were checked with an explicit arithmetic model, not a compiled
Zig or C++ layout test. Real layouts depend on compiler, ABI, type definitions, language
layout guarantees, inheritance and attributes. Use `sizeof`, `alignof` and appropriate
offset assertions in actual code. Neither ordinary Zig struct field order nor the
talk's sizes should be assumed to define a stable external ABI.

For injected code, a native layout is an observed contract. Reordering recovered fields
or replacing a game pointer with an index changes that contract. A compact owned
representation can be designed at a verified boundary, or both producer and consumers
can be redesigned, but writing a smaller declaration over unchanged native bytes is
not an optimization. Packed structs are not a general substitute: unaligned storage,
access legality and performance still need their own contract.

## 5. KEL-INDEX — Strategy 1: indices instead of pointers

**Mechanism:** the owner stores records in arrays; references encode an index rather
than a full address. Four eight-byte pointers occupy 32 bytes. Four four-byte indices
occupy 16 bytes, with alignment reduced from eight to four in the example. Adding a
u32 produces 40 bytes in the pointer form versus 20 in the index form. On the example's
32-bit pointer model, four pointers and four u32 indices both occupy 16 bytes.

The saving is not a truncating cast. A resolver must know the correct backing store
and meaning of the index. An array may itself live on the heap; the change is not
“never allocate,” but ownership of grouped storage instead of separate allocations
and arbitrary addresses. Compact references need not reduce target lookup latency if
access remains random or adds another translation table.

**Required contracts:**

- Capacity, reserved/null encodings, growth and arithmetic overflow. A 32-bit index
  limits the addressable logical domain; generation/type bits reduce that domain.
- Distinct handle types for unrelated stores. A C++ alias of u32 alone does not create
  a distinct type; the supporting article recommends separate wrapper types.
- Stable identity under removal and reuse. Reallocation can preserve array indices;
  swap-removal, reordering and compaction do not unless the identity mapping is repaired.
- Lifetime and synchronization between resolution and use. A generation check is not
  ownership or a lock, and a returned pointer can become stale after movement/reentry.
- Serialization, callbacks and cross-system references. A process-local index is not
  automatically a persistent or network identity.

### 5.1 Supporting handle article, including its correction

Weissflog places memory ownership in domain systems, keeps backing pointers private,
returns typed handles and resolves short-lived borrows at controlled boundaries. The
article explicitly distinguishes creation/destruction from allocation/freeing and
acknowledges that general allocators can already be fast.

Its initial discussion warns that a valid occupied slot may contain a **different**
object after reuse. The November update assigns a per-slot generation and retires a
slot before generation overflow, avoiding that class of collision under the stated
no-reuse contract at the cost of eventual handle-space exhaustion. Re-enabling slots
requires proving old handles cannot remain. Finite generations that wrap silently do
not provide the same guarantee. The article is not proof of C++ memory isolation:
API encapsulation is not a security boundary, and escaped pointers or data races can
still corrupt memory.

Use existing stable native IDs where adequate rather than introduce a second registry
by reflex. If many consumers require raw native addresses, include their mapping and
publication costs in the comparison.

## 6. KEL-STATE — Strategy 2: store booleans out-of-band

**Mechanism:** encode a frequently queried binary distinction in storage membership.
Alive records go in one array, dead records in another. A loop over alive records no
longer reads a per-record alive flag or scans dead records just to reject them.

Under the slide assumptions, an animation pointer, two u32 values and bool occupy
24 bytes on the 64-bit model. Removing bool reduces the payload to 16; replacing the
pointer with an index reduces it to 12. For 100 records that is 2,400 → 1,600 → 1,200
payload bytes, excluding containers and spare capacity. On the 32-bit model the first
two sizes are 16 and 12. The S07 “63 wasted bits” comprises unused bits in the bool
plus padding in the extra stride; it is not 63 bits of C++ padding.

The information is **encoded by the partition**, not deleted. Any consumer asking
“is this particular identity alive?” still needs a way to find its membership. Transitions
move data or update membership structures; both arrays may retain capacity. External
references, iteration order, concurrent readers, callbacks and resurrection must remain
correct. Two arrays can consume more allocated memory than one even with smaller records.

This works well when consumers repeatedly process one relatively stable partition.
When state flips often, the population is tiny or identity lookup dominates, alternatives
include a compact flag stream, a bitset, an active-index list or a source-owned changed
set. Bitsets add mask/read-modify-write and concurrency considerations. A branch may be
cheap and predictable; eliminating it is not an automatic speedup.

Connection to [MASS-TAG](../unreal-engine/mass-entity-gameplay-design.md): composition
can amortize state selection in a similar way, but Mass tag migration and native array
partitioning have different costs. Neither is permission to suppress required dead-state
processing, retirement or other consumers.

## 7. KEL-SOA — Strategy 3: remove cross-field padding with SoA

**Mechanism:** array-of-structs repeats each record's complete aligned stride. A
struct-of-arrays stores each field in a homogeneous stream, so a pointer array does not
need per-record padding to accommodate an adjacent one-byte tag. A pass can read only
the streams it needs. The talk illustrates Zig's `MultiArrayList`; use of that container
is not a requirement or a current API compatibility claim.

For an eight-byte pointer plus one-byte tag, conventional AoS size is 16 in this model.
With 10,000 records the payload is 160,000 bytes. Separate pointer/tag arrays need
80,000 + 10,000 = **90,000 payload bytes** before allocation headers, capacity and block
alignment. The transcript reports **91 KB**; its exact convention/overhead is not
recoverable from the supplied material. Do not call 91 KB the exact raw-field sum.

SoA removes padding **between these fields per record**, not all padding in every
field type, all alignment gaps or all allocation overhead. It may reduce traffic and
enable simpler vector loads; it also creates more streams and can hurt kernels that
consume most fields of a small record. AoS, SoA, AoSoA/chunks and hot/cold splitting
are alternative responses to an access matrix, not a ranking by acronym.

All streams must agree on logical length, index identity, insert/erase ordering and
publication. Growth/moves cannot invalidate borrowed field views unnoticed. C++ object
lifetime, nontrivial constructors/destructors and exception safety still apply; raw
byte relocation is not justified by a SoA diagram. More compact data can also put
independent writers on the same cache line. Include gather/scatter, conversion, stream
metadata and whole-pipeline effects rather than benchmark only one favored loop.

## 8. KEL-SPARSE — Strategy 4: put rare payloads in a side store

The example has HP, x and y (12 bytes) plus four held-item indices (16 bytes) for every
monster. If 90% hold nothing, reserve the four-item payload only for the remaining
10%, keyed by monster identity. The transcript reports 366 KB → 198 KB for 10,000
records **including ArrayList/hash-map overhead** in its scripts. Those scripts and
their capacity policies were not supplied or reproduced.

Independent payload model at that population:

| Model | Bytes, before capacity/container metadata |
|---|---|
| Dense: 10,000 × (12 + 16) | 280,000 |
| Base plus 1,000 populated payloads: 120,000 + 16,000 | 136,000 |
| Same, explicitly adding one u32 key per populated entry | 140,000 |

The lower two are accounting terms, **not a 140 KB hash-map implementation claim**.
Load factor, control bytes, bucket/value layout, allocator rounding and unused capacity
must be counted. In general compare dense `N × (base + rare_payload)` against
`N × base + side-store allocation(N × occupancy) + identity/metadata overhead`.
Lookup/update costs and peak migration storage accompany the memory model.

Use measured **joint distributions**, not a convenient anecdotal sparsity percentage.
If most objects hold one item, an inline common case plus an overflow representation
may be better than either four inline slots or a map. Missing membership must mean
the same thing as the native default; missing, unknown and explicitly empty need not
be equivalent. Reused IDs must not inherit another object's payload.

The source names hash maps, but a dense side array with offsets, sparse-set indexing or
sorted sparse data may fit better. A map in every hot iteration can trade saved bytes
for random lookups and repeated hashing. Compare against the existing container rather
than introduce a custom map without a residual need. If almost every item needs the
payload, inlining it can be simpler and faster.

## 9. KEL-ENCODE — Strategy 5: distribution-aware encodings

The talk compares a uniform tagged-union representation, a variable-size polymorphic
representation, and a compact tag/common-data representation with out-of-line uncommon
payloads. It explicitly reports the polymorphic version as **smaller than its first
tagged union**. This is not evidence that every class hierarchy is larger than every
variant, or that OOP and polymorphism are identical concepts.

The worked encoding combines the earlier strategies:

1. Use tag alternatives for the bee colors and for human clothing/braces combinations.
2. Store a small common record containing two coordinates and an extra index.
3. Keep tag and common data in separate streams so no per-record tag padding is needed.
4. Interpret the extra index according to the tag; clothed humans use a separate
   four-item clothing record, while other alternatives need no such payload.

Under the explicit example assumptions a one-byte tag plus 12 common bytes is **13
payload bytes per record**. A clothed human adds 16 side bytes, giving 29 attributed
bytes. Equal humans/bees and half the humans clothed means a clothed fraction of 1/4:
`13 + (1/4 × 16) = 17` average payload bytes. The speaker compares that with a reported
32-byte tagged-union form and 24-byte average polymorphic form. The earlier full type
definitions are not present in the supplied images, so their full layouts are not
independently reconstructed here.

This is a **population-weighted storage calculation**, not `sizeof` of a 17-byte C++
struct, a lower information-theoretic bound or an overhead-inclusive allocation figure.
As the clothing fraction changes, the modeled average becomes `13 + 16p`. The common
extra-index field is unused in some alternatives; the talk itself says its design was
simplified to fit the slide. Do not manufacture precision from the average.

### 9.1 Make the interpretation explicit

An encoding tag is a schema: it defines which fields are meaningful, what an index
refers to, whether a value is inline and how optional data is represented. This can
avoid allocating uniform maximum-size payloads while preserving semantics. Compiler
instructions are a useful example: one common operation can have multiple compact
representations selected by operand shape.

Counterexamples and obligations:

- An invalid tag/index pair reads the wrong side store or loses state. Define validation,
  transitions and complete encode/decode mappings for every supported alternative.
- Combining many independent flags into tags can cause a combinatorial explosion and
  duplicated handlers. Factor genuinely independent state instead of enumerating all
  combinations by default.
- Unknown future variants, plugins, serialized formats and native interfaces need a
  compatibility/version policy; a closed enum is not a universal replacement for an
  open polymorphic interface.
- Compact handles/immediates partition a finite number space. Reserved values,
  overflow and source generations are part of the format, not debug-only assumptions.
- C++ strict aliasing, alignment and active object lifetime still apply. A tag does
  not authorize reading arbitrary bytes as an unrelated object type.

Separate a convenient authoring/interface model from an internal compact execution
model when that boundary exists. Pay for translation once at the appropriate owner
when possible; converting back and forth every frame can erase the saving. This is
related to [EA-PREFORMAT](ea-data-oriented-design.md), not a requirement to make every
public gameplay API use packed unions or hand-written bytecode.

## 10. KEL-RECOMPUTE — Store facts; derive cheap, infrequent results

The compiler examples remove stored line/column numbers, defer literal parsing and
derive token ends from a fixed token kind or re-tokenization. The principle is to
compare compute and access costs **at their actual use frequency**, not to ban caches.

Recomputation works when the source remains available and stable, the derivation is
cheap enough, and consumers rarely need the value or can derive it in bulk. It can
fail when diagnostics repeatedly scan a large prefix for line numbers, variable-length
tokens are long, parsing is expensive, or source state changes between phases. A
newline index, lazy cache or shared prepared result may be the stronger baseline.
Unnecessary copies of the same derivable value and a justified cache are different.

Deferring literal parsing must preserve validation, error timing where observable,
source lifetime and required diagnostics. A smaller memory footprint does not excuse
skipping invalid inputs or doing the same expensive parse for every consumer. CPU time,
retained source bytes and peak overlap of old/new representations belong in the model.

## 11. KEL-COMPILER — Reported Zig case study

The talk separates representations from transformations. Source syntax and machine
code have external contracts; intermediate data layout is largely compiler-owned:

```mermaid
flowchart LR
    S[Source text] --> T[Tokenization]
    T --> K[Token data]
    K --> P[Parsing]
    P --> A[AST]
    A --> L[Lowering]
    L --> Z[Untyped ZIR]
    Z --> V[Semantic analysis]
    V --> I[Analyzed representation]
    I --> C[Target code generation]
    C --> M[Machine code]
```

This is a conceptual map reconstructed from the transcript, not a current Zig source
graph. The speaker describes source-to-ZIR work as per-file and independent of later
target-specific work; the right-hand phases require additional semantic/target handling.
Those independence/cache-key claims must be rechecked for any actual compiler version.

### 11.1 Tokens and AST

| Stage | Reported representation change | Important meaning |
|---|---|---|
| Tokens | 64 → 5 bytes per token | Kind plus source position in compact streams, not necessarily `sizeof` of an ordinary aggregate |
| AST | 120 → 15.6 bytes per node on average | Compact encodings plus variable extra payload, with a distribution sampled by the author's standard-library test script |
| Tokens + AST timing | Transcript says roughly **22% faster wall-clock** for parsing a collection of files | Author's report, not reproduced; exact printed timing table and percentage definition are unavailable |

Tokens drop stored line/column, eagerly parsed literal payload and end positions when
derivable. The offset width is reduced to u32 under an explicit source-size limitation.
“4 GB source files” is shorthand, not a complete bound: the maximum representable
offset, EOF position, sentinels and counts must fit their encoding. A four-byte offset
can represent at most `2^32 - 1`; valid file size depends on how those values are used.
Adopting a new limit requires the product's input-domain approval, not silent narrowing.

AST forms reuse common slots differently according to a tag and keep uncommon data
elsewhere. Multiple forms for variable declarations/if/while encode the observed common
cases rather than paying the largest alternative in every node. The averages cannot be
carried to a different source corpus without measuring its node distribution.

### 11.2 Untyped intermediate representation

The original ZIR design uses pointer-linked, different-sized instruction forms. The
reported replacement applies compact indices, tag-dependent source locations, shared
common fields and side arrays. Some references directly encode simple constants such
as true/false instead of allocating an instruction for each. Strong/weak alternatives
illustrate moving another Boolean into a tag.

| Report | Evidence boundary |
|---|---|
| Average ZIR instruction footprint 54.0 → 20.3 bytes | Author's scripts over a standard-library workload; complete allocation accounting not independently verified |
| Roughly 39% wall-clock reduction after that change | Reported after earlier improvements; no baseline timing table or harness available here |
| Per-file thread-pool stage reaches 8.9 million source lines/second | Source-to-ZIR/front-end subset, including reported cache output; not end-to-end compilation throughput |
| ZIR persisted as four arrays: tags, common data, extra data and strings | A simpler serialization opportunity, not automatic format portability or one-call durability |
| Self-hosted implementation about 35% through behavior tests at talk time | Historical status warning; not the state of the current compiler |

The talk attributes its improved rates to representation work and then parallelizing
the independent stage. It does not isolate cache misses as the sole cause: changed
allocation, less eager parsing, fewer bytes copied and different work can contribute.
No PMU evidence, variance, full workload manifest, exact source commit or paired test
outputs were supplied. Do not add 22% and 39%, compose them into a new figure without
matched baselines, or treat “22% faster” as an unambiguous 22% time reduction.

The speaker explicitly excludes later semantic/code-generation cost from the 8.9M
figure and warns that total compilation will be slower. The improvements were in the
then-development self-hosted path, not the default release at talk time. Neither the
unfinished test percentage nor the language remarks should be repeated as current
Zig facts. This review did not download, build or run any compiler version.

### 11.3 Array serialization is simpler, not a complete persistence protocol

Relative indices and arrays avoid fixing up arbitrary pointer graphs on load. That
can enable bulk I/O and more direct reconstruction. The POSIX `writev` reference
supports gathering buffers in order and returns the bytes actually written; it is
equivalent to `write` subject to the described vector rules. Successful full transfer,
crash durability and portable serialization do not follow merely from one API call.

Check short I/O/error handling, vector/count limits, integer overflow, lengths, byte
order, schema/compiler versions, input/configuration identity and integrity before
using cache data. Raw padding or process addresses must not become persistent meaning.
Atomic cache publication and supported platform APIs are separate responsibilities.
Neither direct mapping into C++ live objects nor the Windows injected-game I/O path is
established by the talk's POSIX illustration.

## 12. Retrieval, library overlap and application

The local comparison is deliberately a **research/routing comparison**, not an audit
of OBR's implementation. The reviewed C++ conventions already cover measured layouts,
prepared/private state, stable identity, complete costs and ABI boundaries. BQ-DOD-01
already explains generation IDs, packed arrays and resources; EA-DOD-01 already explains
output-first transformations and separate execution formats. MASS-01 supplies the
adjacent ECS examples recorded in the immediately preceding intake. This source adds
a step-by-step five-strategy exercise and a compiler application; it is not five new
repository runtime capabilities or a reason to rewrite those owners.

| Observed question | Retrieve | Compare, then try to disprove |
|---|---|---|
| Large repeated pointer-heavy records | KEL-INDEX + [BQ-IDENTITY/BQ-STORAGE](bitsquid-data-oriented-entities.md) | Is a narrower typed handle valid, and does lookup/generation machinery erase the saving? |
| Flags enlarge records or loops mostly skip inactive data | KEL-STATE + [MASS-TAG](../unreal-engine/mass-entity-gameplay-design.md) | Does partition maintenance cost more than scanning/branching? Are inactive consumers preserved? |
| Padding, cold fields or excessive bytes per useful field | KEL-LAYOUT/KEL-SOA + [MASS-FRAG](../unreal-engine/mass-entity-gameplay-design.md) | Do actual passes benefit after gathers, conversion and writes? |
| Rare optional per-instance payloads | KEL-SPARSE | Does measured occupancy justify side-store overhead and lookup locality? |
| Uniform max-size variants or heavy polymorphic graphs | KEL-ENCODE + [EA-PREFORMAT](ea-data-oriented-design.md) | Can all alternatives, identity and mutation behavior be represented without a second mutable truth? |
| Duplicated derivable state or oversized pipeline intermediates | KEL-RECOMPUTE/KEL-COMPILER | Is regeneration cheaper at real use counts, including source retention and diagnostic paths? |

For a real optimization, preserve the locked workload and collect the decision-changing
fields: record population/distribution, fields used per phase, required output, writer
ownership, identity/lifetime, publication and complete costs. Consider producer relevance
as well as packing the admitted population. Do not shrink a record to conceal an
unjustified population, or discard required work just because its state is cold.

Native memory belongs to the current ABI. ASI-owned compact plans, immutable prepared
data or coherent producer/consumer redesigns are possible applications, but this note
supplies no target address, hook boundary or authority to replace native UObject fields.
The existing [data-oriented redesign skill](../../.agents/skills/data-oriented-redesign/SKILL.md)
owns the application procedure; an external benchmark never substitutes for its local
cost, correctness and lifecycle evidence.

## 13. Integration and validation

This source-specific note belongs under engine-design because its mechanisms are
cross-engine and its example implementation is a compiler. The shared index and existing
design skill link it by problem. No new skill, always-on rule, container, allocator,
benchmark framework, MCP, game code or deployed artifact is required.

Validation tiers are separate: explicit arithmetic under slide assumptions; Markdown
links/structure; existing documentation retrieval tests; and live indexed source-ID/
section retrieval. None establishes native ABI layout, benchmark reproducibility,
automatic future agent retrieval or a game speedup.

Completed on 2026-10-07:

- Explicit arithmetic checked thirteen ordered-layout cases, the SoA payload sum,
  dense/sparse payload accounting and the population-weighted 17-byte encoding example.
  This was a model check, not a compiler ABI test or benchmark.
- Eight existing focused `DocsResearchTests` passed: nested sections, continuation,
  scope/path restrictions, protocol, reload, text transport, generated-owner exclusion
  and historical-role handling. No test source or MCP implementation changed.
- All three edited files passed IDE diagnostics and exact-path checks for 48 relative
  links/anchors, five strategy headings, twelve screenshot locators, unique headings,
  fences, whitespace and skill metadata. The research folder has 18 Markdown files:
  seventeen assessments and its index.
- Live search found `source_id=KEL-DOD-01` and all three new skill routes. The initial
  32,745-character assessment was read to exhaustion with hash-checked continuation;
  its normalized hash matched source, and the persisted first 32,000 characters matched
  source exactly. This receipt update changes that hash; use the final indexed hash
  for subsequent reads.
- Both pre-existing owners were untracked. Exact original text/hashes were retained
  and validated; reviewed scoped diffs preserve the previous Mass intake and unrelated
  work. Rollback is limited to this note and this intake's README/skill edits.

Validation correction, before final acceptance: the first local script assumed that
enumerating a PowerShell hashtable put the skill at array index one. It instead read
the README at that position and failed its skill-metadata assertion. This was a
preventable validator selection error; no repository bytes were corrupted. The
eight tests, original hashes and already-completed link checks remained valid. The
corrected validator names every file explicitly and passed the entire check set.
Use owner paths, not incidental map order, to select typed validation inputs.

Anchored heading-pattern discovery also returned fewer/no matches despite the complete
document being retrievable. That query result is not missing-content evidence; exact
concept text and direct section reads are the relevant retrieval checks. No indexing
bug, infrastructure repair or host restart is inferred from that search behavior.