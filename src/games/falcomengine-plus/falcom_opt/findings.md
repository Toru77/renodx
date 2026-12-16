# Falcom Engine (`fdk::`) — Cross-Game Tracy & Engine Rework Findings

> **Scope:** Engine-level architectural bottlenecks shared across **Trails beyond the Horizon (`kai.exe`)**, **Trails in the Sky 1st Chapter (`sora_1st.exe`)**, and **Trails in the Sky 2nd Chapter (`sora_2nd.exe`)** (and future `fdk::` D3D11 titles).
> **Golden Rule:** **Zero visual regression** (bit-identical or pixel-diff verified). All solutions must be **100% hashless**, **exe-update-proof**, and implemented at the D3D11 API / DXBC contract boundary inside `src/games/falcomengine-plus/`.

---

## 1. Hard Evidence: Full-Admin Tracy ETW + GPU Baseline (1440p Native, All Techniques & Opts OFF)

Captured via `falcom_opt::tracy_prof` (`Tracy v0.15.0`, `TRACY_ON_DEMAND`) with full Administrator ETW kernel sampling + context switches, `dbghelp.dll`-verified synthetic `fdk::` PDBs (`E:\Falcom Engine Slop Fix\Tracy\pdbs\`), and the `67.2 MB` `renodx-falcomengine-plus-tracy.pdb` (post-M11 zero-lock idle fast-paths):

| Metric / Subsystem | **Sora 1st** (`sora_1st.exe`) | **Sora 2nd** (`sora_2nd.exe`) | **Kai** (`kai.exe`) |
|---|---:|---:|---:|
| Frames captured (`median` / `p90` / `p99`) | `878` (**`11.59 ms`** / `12.79` / `14.44`) | `943` (**`9.26 ms`** / `10.09` / `11.93`) | `806` (**`14.52 ms`** / `16.26` / `21.85`) |
| Pre-M11 → Post-M11 `addon64` MT CPU | `29.90%` → **`23.00%`** (**`-6.90%`**) | `34.98%` → **`26.93%`** (**`-8.05%`**, `-1.08 ms/f`!) | `28.48%` → **`22.91%`** (**`-5.57%`**) |
| Draws / Dispatches per frame | `1,267` / `38` | `1,617` / `39` | `1,395` / `32` |
| `UpdateSubresource` / `Map(Discard)` per frame | **`1,870`** / `137` | **`2,275`** / `144` | **`1,408`** / **`678`** |
| `Map(Read)` per frame (cost) | `0.83/f` (**`0.000 ms`**) | `1.83/f` (**`0.000 ms`**) | `1.49/f` (**`0.000 ms`**) |
| Redundant `bind_pipeline` (from `deep_profile`) | `449 / 1,282` (**`35%`**) | `593 / 1,659` (**`36%`**) | `428 / 1,391` (**`31%`**) |
| **MT CPU: `addon64` + ReShade** *(post-M11)* | **`28.43%`** (`23.0%` + `5.4%`) | **`31.49%`** (`26.9%` + `4.6%`) | **`27.99%`** (`22.9%` + `5.1%`) |
| **MT CPU: Game EXE (`fdk::` + `sub_14*` + app)** | **`25.77%`** (`13.9%` `fdk::`) | **`21.58%`** (`8.9%` `fdk::`) | **`29.43%`** (`14.4%` `fdk::`) |
| **MT CPU: `d3d11.dll` + `nvwgf2umx.dll`** | **`20.19%`** (`12.1%` + `8.1%`) | **`15.90%`** (`10.5%` + `5.5%`) | **`21.09%`** (`13.4%` + `7.7%`) |
| **All-Thread NVIDIA Driver Worker** | **`24.78%`** | **`26.93%`** | **`46.46%`** *(incl. 30.9% `nvgpucomp64`)* |
| **GPU: `PS GBUFFER` (`4–5× RGBA16F`)** | `1.764 ms` (`4.75×` overdraw) | **`1.992 ms`** (`2.60×` overdraw) | `1.464 ms` (`2.47×` overdraw) |
| **GPU: Shadow Stitch (`0x7EE16CCB` + `0xDB25D13E`)** | **`0.915 ms`** (`4× 4096²`) | **`0.876 ms`** (`4× 4096²`) | **`0.708 ms`** (`3× 4096²`) |
| **GPU: Fullscreen Blits (`0xA22BF9AA` + depth)** | `0.578 ms` | `0.485 ms` | `0.591 ms` |
| **GPU: Heavy Compute (`0x7711E67F` / `0xCC4E26E7` + `0xF52B73EB`)** | `0.314 ms` (`40` temps) | **`1.027 ms`** (`0.546 + 0.481`) | `0.134 ms` (`0xBF66CF08`) |
| **GPU: Deferred Lighting** | `0.227 ms` (`0xFDAAF80E`) | `0.780 ms` (`0xCA3D8596`) | **`1.918 ms`** (`0x430ED091`) |

### Critical Reality Checks & M11 PDB Discoveries
1. **`Map(READ)` is NOT a CPU stall (`0.000 ms/f` across all 3 games):** The earlier "`4.56 ms` CPU stall on `Map(READ)`" was wall-clock game logic between passes `#2` and `#3`, not a synchronous GPU wait.
2. **`PS 0x1343A4D6` (`4.581 ms` in Sora 1st, `1.444 ms` in Sora 2nd) is active DLSS/DLAA:** `0x1343A4D6` itself is the `~0.05 ms` GodRay composite; `NVSDK_NGX_D3D11_EvaluateFeature` runs directly between `#85` and `#86` outside ReShade hooks, so its GPU cost is billed to `0x1343A4D6`.
3. **Kai `PS 0x8C8333BF [341×341]` (`6.040 ms`) is a CPU-bound GPU-idle bubble:** `ui_basic_p.fxo` on 19k pixels takes `< 0.01 ms`; Kai's Main Thread CPU starvation leaves the GPU idle before `#103..#112`.
4. **M11 Zero-Lock Idle Fast-Path Verified + Remaining Addon Hotspots Exposed:** Removing idle locks in `falcom_opt/*` immediately cut `addon64` MT CPU by **`-5.57%` to `-8.05%`** across all 3 games (dropping `sora_2nd` median frame from **`10.34 ms → 9.26 ms`**, **`+11.7%` FPS**). With `renodx-falcomengine-plus-tracy.pdb` now live, Tracy exposed the **remaining non-`falcom_opt` idle CPU hotspots** still running on every D3D11 call:
   - **`gtl::priv::raw_hash_set<PipelineInfo>::find_impl`** (`renodx::utils::pipeline`): **`2.07%` MT excl** in `sora_2nd` alone — hash-map lookup under `SRWLock` on every shader bind / draw.
   - **`'anonymous namespace'::OnPushDescriptorsCapture`** (`addon.cpp:8545`): **`1.00%` MT excl** (`kai`), **`1.11%` MT excl / `1.80%` incl** (`sora_2nd`), **`1.03%` MT excl** (`sora_1st`) — fires on every `push_descriptors` (`~6,000–12,000/f`), constructing `PoolCpuTimer` and evaluating 11 cross-module feature predicates even when all features are OFF.
   - **`ntdll!RtlAcquireSRWLockShared`**: still **`0.77%–1.16%` MT excl** across all 3 games (from `renodx::utils::pipeline` / `shader` and non-`falcom_opt` hooks in `addon.cpp`).
   - Note: `tracy::Callstack` (`ntdll!RtlVirtualUnwind2` `1.30–1.55%` MT) is Tracy-build-only overhead; the three items above are **real production Release overhead** even without Tracy.

---

## 2. Engine Internals Proven via Ghidra / REA + Tracy Targeted RE

All 3 executables share the exact same `fdk::` class hierarchy (`fdk::SceneRenderer`, `fdk::MeshBatch`, `fdk::MeshPartInstance`, `fdk::RendererDX11`, `fdk::RenderDeviceDX11`, `fdk::RenderFlow`, `fdk::ConstantBufferDX11`, `fdk::GPUBufferDX11`):

| Reversed `fdk::` Hotspot | `sora_1st.exe` | `sora_2nd.exe` | `kai.exe` | Behavior & Architectural Takeaway |
|---|---|---|---|---|
| **`fdk::MeshBatch::Draw` + `Draw_Loop`** | `0x140503640` / `0x140503690` (**`15.71%` incl**) | `0x140627ce0` / `0x140627d30` (**`31.88%` incl**) | `0x140711a50` (**`9.85%` incl**) | Identical shrink-wrapped draw-submission loop across all 3 games. Rebinds VB/IB/shader state on `RendererDX11`, updates per-draw CB (`UpdateSubresource`), and calls `MeshPartInstance::vfunc_01` (`3.1–5.5%` MT excl, `8.8–27.4%` all-thread incl). |
| **`fdk::Matrix4::Transpose`** | `0x140266280` (**`3.08%` MT excl**, 73 callers) | `0x1402c2f20` | `0x140311d00` (**`0.93%` MT excl**, 47 callers) | Non-inlined `Matrix4* Transpose(out, in)` spilling/restoring **10 callee-saved XMM regs (`xmm6..xmm15`, 160 B)** per call (plus 16 scalar `movss` stores in Kai). Replaceable with a 21-insn volatile-only SSE2 4×4 transpose (`~1.0–3.0%` MT CPU, bit-exact). |
| **`fdk::RenderDeviceDX11` leaf getters** | — | — | `0x140737340..0x1407373dd` (**`1.39%` MT**) | 6 short leaf getters lacking `.pdata` (previously misattributed to `sub_140737310`). Now split & named in `kai.pdb`. |
| **`fdk::RenderFlow::SortDrawItems_Partition`** | in `RenderFlow` TU | `0x140611ff0` (**`0.96%` MT**) | in `RenderFlow` TU | MSVC `std::sort` partitioning draw items by float camera depth `[elem+0x50]`. |
| **`sora::fieldmap::Scene::SubmitObjects`** | `0x140283fb0` (`0.81%` MT) | `0x1402e4bd0` / `0x1402e4beb` (**`1.06%` MT**) | `ed9::` equivalent | Walks fieldmap object arrays calling `ObjectActor::vfunc_10` (`0.90%` MT). |
| **`fdk::ui::MouseManager::UpdateHitTestRecursive`** | `0x14052c1f0` (**`2.65%` MT**) | in UI TU | in UI TU | Per-frame recursive UI tree cursor hit-test. |
| **`fdk::Material::FindShaderSwitch` / `FindParameter`** | Inlined/pre-hashed | Inlined/pre-hashed | `0x1406fb3d0` + `0x1406fb000` (**`1.76%` MT**) | Kai-only runtime CRC32 + `std::string` lookup; already fixed by Falcom in Sora 1st/2nd. |

All confirmed symbols are stored in `E:\Falcom Engine Slop Fix\Tracy\scripts\reversed_symbols.json` and baked into `dbghelp`-verified synthetic PDBs (`kai.pdb`: 48,869 syms, `sora_2nd`: 29,302 syms, `sora_1st`: 26,054 syms).

---

## 3. Audit of Currently Shipped `falcom_opt` Modules (Post-M11)

| Shipped Module | Status | Real Impact & Role Going Forward |
|---|---|---|
| `opt_hardware_copies.hpp` | **Keep** | Clean `~0.25–0.62 ms/f` GPU win replacing fullscreen color/depth blits with hardware copies. Zero visual regression; complements `opt_rt_alias` for depth copies. |
| `opt_shadow_raster.hpp` | **Keep** | Clean small GPU win (`PS SHADOW_GRP` `0.17–0.26 ms/f`) by nulling dither/dummy PS and unbinding RTVs on `4096²` shadow passes. Zero idle cost post-M11. |
| `opt_shadow_cache.hpp` (M6+M10) | **Keep & Expand (Rank #3)** | M10 2-frame stability gate eliminated dynamic-cascade copy thrashing. Static cascades skip redraws cleanly; Rank #3 extends this to `0xDB25D13E` + dirty-border `0x7EE16CCB`. |
| `opt_state_cache.hpp` (M7) | **Keep (Foundation for Rank #1)** | Eliminates redundant `Clear*` (`10–30/f`) and `OMGetRenderTargets` queries with zero idle lock cost. Rank #1's direct vtable filter is the real CPU multiplier. |
| `opt_rt_alias.hpp` (M9.1) | **Keep & Expand (Rank #3)** | Lazy materialization fixed stale-source bugs; elides fullscreen `COLOR_BLIT` (`0.25–0.36 ms/f`). Rank #3 extends it to 1-sample depth blits (`0x3B840E02` / `0x38C870D1`). |
| `opt_gbuffer.hpp` (M7) | **Keep (Minor)** | Low-risk state hygiene only; real `PS GBUFFER` (`1.46–1.99 ms/f`) wins require Rank #2 (DXBC specialization) or Rank #4 (Deferred-Context Z-prepass). |
| `opt_lighting_spec.hpp` | **Keep & Generalize (Rank #2)** | Currently lighting-only (huge in Kai `1.92 ms`, moderate in Sora 2nd `0.78 ms`, small in Sora 1st `0.23 ms`). Generalizing to all heavy `PS`+`CS` is Rank #2. |

---

## 4. Vetted Cross-Game Hashless Optimization Roadmap (Zero Visual Regression)

### Rank #1 — Direct `ID3D11DeviceContext` Vtable State-Filter + `UpdateSubresource` CB `memcmp` Dedup
- **Target:** Main-Thread CPU (`d3d11.dll` + `nvwgf2umx.dll` + ReShade + `renodx::utils::pipeline` + `addon.cpp` hooks = `~44–49%` of MT!) & NV Driver Worker (`25–27%` all-thread).
- **Mechanism:** Hook `ID3D11DeviceContext` vtable at the game→context boundary **before ReShade's wrapper** with a **lock-free flat POD shadow state** (shaders, IL, topo, BS, DSS, RS, VBs, IB, samplers, SRVs, CBVs; hazard-invalidated on `OMSetRenderTargets*`/`CSSetUnorderedAccessViews`/`ClearState`/`Present`). Skip `31–36%` redundant pipeline/state binds from `fdk::MeshBatch::Draw` before they ever reach ReShade, `OnPushDescriptorsCapture`, `PipelineInfo::find_impl` (`2.07%` MT), `RtlAcquireSRWLockShared` (`0.8–1.2%` MT), `d3d11.dll`, or `nvwgf2umx.dll`, and AVX2 `memcmp`-elide unchanged small CB `UpdateSubresource` calls (`1,408–2,275/f`) while feeding live CB shadows to Rank #2.
- **Estimated Win:** **`-1.5 to -3.0 ms/f` MT CPU** (upgraded after M11 PDB showed it also cuts ReShade/`PipelineInfo`/`OnPushDescriptorsCapture` fan-out!) + **`-15% to -25%` NV driver worker CPU** (collapses Kai's CPU-bound GPU-idle bubble). **Risk:** Low–Medium.

### Rank #1b (NEW — M11 PDB Discovery) — Addon-Wide Single-Flag Idle Fast-Paths
- **Target:** Remaining non-`falcom_opt` idle CPU overhead in `addon.cpp` (`OnPushDescriptorsCapture` `1.0–1.8%` MT, `OnBindDescriptorTables`, `OnBindRenderTargetsRCAS`, `falcom_wrv`, `falcom_framegen`, `falcom_extended_shadows`, `OnKaiHeroMapBuffer`).
- **Mechanism:** Collapse `OnPushDescriptorsCapture`'s `PoolCpuTimer` + 11 cross-module predicates into a **single cached `std::atomic<bool>`** updated once per `Present` (and apply the same M11 1-atomic-load idle early-return pattern to every hot `draw`/`bind`/`push_descriptors` hook in `addon.cpp`). Zero behavior change when any feature is enabled; eliminates idle branch/lock overhead when features are off.
- **Estimated Win:** **`-0.3 to -0.7 ms/f` MT CPU** (immediate, **Risk:** Very Low).

### Rank #2 — Hashless Runtime DXBC Constant-Propagation & Dead-Branch Ubershader Specializer (`PS` + `CS`)
- **Target:** Heavy GPU `PS` & `CS` passes (`PS 0x430ED091`, `PS 0xCA3D8596`, `PS GBUFFER`, `CS 0xCC4E26E7` / `0x7711E67F`, `CS 0xF52B73EB`).
- **Mechanism:** Generalize `opt_lighting_spec.hpp` to **any** `PS`/`CS` with `dcl_temps >= 24` (or `>= 120` insts) and CB-driven dynamic branches using `falcom_world::dxbc`. Observe stable `cbN[idx].comp` values via Rank #1's live CB shadow, background-compile specialized DXBC with dead branches/loads pruned and `dcl_temps` compacted for higher SM occupancy, and dispatch only on exact `uint32_t` CB match (`<5 ns`, instant fallback to original on mismatch — mathematically bit-identical).
- **Estimated Win:** **`-0.4 to -1.5 ms/f` GPU** across all 3 games. **Risk:** Medium.

### Rank #3 — Render-Graph Bandwidth Consolidation (Shadow-Stitch + `0xDB25D13E` + Depth-Blit Aliasing)
- **Target:** Pure copy/stitch passes burning **`1.30–1.50 ms/f`** across all 3 games (`2×` larger at 4K).
- **Mechanism:** (1) Extend `opt_shadow_cache.hpp` (now with M10 2-frame stability gate) to `0xDB25D13E` (`0–1` CBV fullscreen `SV_Depth` passes); (2) add moving-camera dirty-border / Hi-Z-preserving depth copy for `0x7EE16CCB`; (3) extend `opt_rt_alias.hpp` (stale-free after M9.1) to 1-sample depth blits (`0x3B840E02` / `0x38C870D1`); (4) optional single-pass Compute SPD for the 10-pass `HiZBuild` chain.
- **Estimated Win:** **`-0.75 to -1.25 ms/f` GPU** at 1440p (`~2×` at 4K). **Risk:** Low–Medium.

### Rank #4 (Conditional / GPU-Bound Only) — RAM-Shadowed Deferred-Context Opaque Z-Prepass
- **Target:** `PS GBUFFER` `2.47×–4.75×` overdraw (`1.46–1.99 ms/f` at 1440p, `~4 ms` at 4K).
- **Mechanism:** Only after Rank #1 frees CPU headroom: shadow `Map(WRITE_DISCARD)` in cached system RAM (zero WC memory readbacks) and record into two D3D11 Deferred Contexts (`cmd_zprepass` with `PS=NULL` for provably non-alpha-test opaques + `cmd_gbuffer` with `EQUAL` depth) executed in one batch (zero per-draw RTV swaps).
- **Estimated Win:** **`-0.4 to -1.8 ms/f` GPU** (at `+0.4–0.8 ms` MT CPU trade-off). **Risk:** High.

### Bonus Cross-Game CPU Micro-Patch
- **`fdk::Matrix4::Transpose` SSE2 4×4 replacement:** 21-instruction volatile-only (`xmm0..xmm5`) transpose via unique byte signature across all 3 titles — **`~1.0–3.0%` MT CPU**, bit-exact IEEE-754.

---

## 5. Permanently Rejected Approaches (Proven Bad by Testing / Tracy)

| Approach | Why Permanently Rejected |
|---|---|
| **Half-res / tiled shadow mask (`M4`, reverted)** | Violates zero visual regression (heavy soft-shadow noise even with IS-FAST + 32-tap Vogel + 3×3 bilateral). |
| **Immediate-context Z-prepass (`M8`/`M8.1`, removed)** | Reading `Map(WRITE_DISCARD)` WC memory caused micro-stutters; CB/dynamic-VB replay dropped opaque geometry & lighting; per-draw RTV swaps doubled G-buffer cost. |
| **D3D11 CB Ring (`Map(NO_OVERWRITE)` + `*SSetConstantBuffers1`) to replace `UpdateSubresource`** | D3D11 forbids drawing while mapped -> requires `Map`/`Unmap` around every draw, causing a net CPU regression vs. Rank #1 `memcmp` elision. |
| **Generic DXBC peephole / dead-UAV-store stripper** | `nvgpucomp64.dll` already runs full SSA DCE/CSE in SASS; stripping UAV stores without global liveness risks missing foliage/geometry. |
| **Hashless 2-phase GPU Hi-Z occlusion culling on Indirect Draws** | Indirect args lack AABBs/transforms; hashless reconstruction across arbitrary VS layouts is too fragile vs. Rank #4. |
| **Async `Map(READ)` staging deferral** | Tracy proved `Map(READ)` is `0.000 ms/f` across all 3 games. |
