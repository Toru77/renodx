# Falcom Engine (`fdk::`) — Cross-Game Tracy & Engine Rework Findings

> **Scope:** Engine-level architectural bottlenecks shared across **Trails beyond the Horizon (`kai.exe`)**, **Trails in the Sky 1st Chapter (`sora_1st.exe`)**, and **Trails in the Sky 2nd Chapter (`sora_2nd.exe`)** (and future `fdk::` D3D11 titles).
> **Golden Rule:** **Zero visual regression** (bit-identical or pixel-diff verified). All solutions must be **100% hashless**, **exe-update-proof**, and implemented at the D3D11 API / DXBC contract boundary inside `src/games/falcomengine-plus/`.

---

## 1. Hard Evidence: Full-Admin Tracy ETW + GPU Baseline (1440p Native, All Techniques & Opts OFF)

Captured via `falcom_opt::tracy_prof` (`Tracy v0.15.0`, `TRACY_ON_DEMAND`) with full Administrator ETW kernel sampling + context switches and `dbghelp.dll`-verified synthetic `fdk::` PDBs (`E:\Falcom Engine Slop Fix\Tracy\pdbs\`):

| Metric / Subsystem | **Sora 1st** (`sora_1st.exe`) | **Sora 2nd** (`sora_2nd.exe`) | **Kai** (`kai.exe`) |
|---|---:|---:|---:|
| Frames captured (`median` / `p90` / `p99`) | `925` (**`11.30 ms`** / `12.56` / `14.20`) | `927` (**`10.34 ms`** / `11.37` / `12.87`) | `860` (**`14.70 ms`** / `16.25` / `21.70`) |
| Draws / Dispatches per frame | `1,257` / `38` | `1,591` / `39` | `1,408` / `31` |
| `UpdateSubresource` / `Map(Discard)` per frame | **`1,849`** / `136` | **`2,240`** / `145` | **`1,420`** / **`688`** |
| `Map(Read)` per frame (cost) | `0.83/f` (**`0.000 ms`**) | `1.83/f` (**`0.000 ms`**) | `1.40/f` (**`0.000 ms`**) |
| Redundant `bind_pipeline` (from `deep_profile`) | `449 / 1,282` (**`35%`**) | `593 / 1,659` (**`36%`**) | `428 / 1,391` (**`31%`**) |
| **MT CPU: `addon64` + ReShade** *(pre-M11 idle)* | **`34.75%`** (`29.9%` + `4.9%`) | **`40.92%`** (`35.0%` + `5.9%`) | **`33.35%`** (`28.5%` + `4.9%`) |
| **MT CPU: Game EXE (`fdk::` + `sub_14*`)** | **`23.08%`** | **`21.65%`** | **`27.22%`** |
| **MT CPU: `d3d11.dll` + `nvwgf2umx.dll`** | **`17.93%`** (`10.6%` + `7.3%`) | **`17.24%`** (`10.5%` + `6.8%`) | **`19.70%`** (`12.9%` + `6.8%`) |
| **All-Thread NVIDIA Driver Worker** | **`27.66%`** | **`22.36%`** | **`34.17%`** *(incl. 11.2% live shader compile)* |
| **GPU: `PS GBUFFER` (`4–5× RGBA16F`)** | `1.709 ms` (`4.75×` overdraw) | **`2.097 ms`** (`2.60×` overdraw) | `1.477 ms` (`2.47×` overdraw) |
| **GPU: Shadow Stitch (`0x7EE16CCB` + `0xDB25D13E`)** | **`0.906 ms`** (`4× 4096²`) | **`0.854 ms`** (`4× 4096²`) | **`0.759 ms`** (`3× 4096²`) |
| **GPU: Fullscreen Blits (`0xA22BF9AA` + depth)** | `0.569 ms` | `0.382 ms` | `0.624 ms` |
| **GPU: Plant-Grow CS (`0x7711E67F` / `0xCC4E26E7`)** | `0.290 ms` (`40` temps) | **`1.424 ms`** (`40` temps) | — |
| **GPU: Deferred Lighting** | `0.241 ms` (`0xFDAAF80E`) | `0.779 ms` (`0xCA3D8596`) | **`1.904 ms`** (`0x430ED091`) |

### Critical Reality Checks Corrected by Tracy
1. **`Map(READ)` is NOT a CPU stall (`0.000 ms/f` across all 3 games):** The earlier "`4.56 ms` CPU stall on `Map(READ)`" was wall-clock game logic between passes `#2` and `#3`, not a synchronous GPU wait.
2. **`PS 0x1343A4D6` (`4.501 ms` in Sora 1st, `1.396 ms` in Sora 2nd) is active DLSS/DLAA:** `0x1343A4D6` itself is the `~0.05 ms` GodRay composite; `NVSDK_NGX_D3D11_EvaluateFeature` runs directly between `#85` and `#86` outside ReShade hooks, so its GPU cost is billed to `0x1343A4D6`.
3. **Kai `PS 0x8C8333BF [341×341]` (`6.093 ms`) is a CPU-bound GPU-idle bubble:** `ui_basic_p.fxo` on 19k pixels takes `< 0.01 ms`; Kai's Main Thread CPU starvation leaves the GPU idle before `#103..#112`.
4. **Idle `addon64` + ReShade CPU Tax (`33%–41%` MT pre-M11):** Even with all techniques and optimizations OFF, `std::shared_mutex`/`unique_lock` + `GetDesc` + FNV-1a hooks fired on `3,300–4,000` D3D11 calls/frame. `M11` eliminates idle `falcom_opt` locks and exposes `renodx-falcomengine-plus-tracy.pdb` to Tracy to audit any remaining addon overhead.

---

## 2. Engine Internals Proven via Ghidra / REA + Tracy Targeted RE

All 3 executables share the exact same `fdk::` class hierarchy (`fdk::SceneRenderer`, `fdk::MeshBatch`, `fdk::MeshPartInstance`, `fdk::RendererDX11`, `fdk::RenderDeviceDX11`, `fdk::RenderFlow`, `fdk::ConstantBufferDX11`, `fdk::GPUBufferDX11`):

| Reversed `fdk::` Hotspot | `sora_1st.exe` | `sora_2nd.exe` | `kai.exe` | Behavior & Architectural Takeaway |
|---|---|---|---|---|
| **`fdk::MeshBatch::Draw` + `Draw_Loop`** | `0x140503640` / `0x140503690` (**`19.01%` incl**) | `0x140627ce0` / `0x140627d30` (**`26.88%` incl**) | `0x140711a50` (**`15.58%` incl**) | Identical shrink-wrapped draw-submission loop across all 3 games. Rebinds VB/IB/shader state on `RendererDX11`, updates per-draw CB (`UpdateSubresource`), and calls `MeshPartInstance::vfunc_01` (`14–23%` all-thread incl). |
| **`fdk::Matrix4::Transpose`** | `0x140266280` (**`2.36%` MT excl**, 73 callers) | `0x1402c2f20` | `0x140311d00` (**`1.27%` MT excl**, 47 callers) | Non-inlined `Matrix4* Transpose(out, in)` spilling/restoring **10 callee-saved XMM regs (`xmm6..xmm15`, 160 B)** per call (plus 16 scalar `movss` stores in Kai). Replaceable with a 21-insn volatile-only SSE2 4×4 transpose (`~1.0–2.0%` MT CPU, bit-exact). |
| **`fdk::RenderDeviceDX11` leaf getters** | — | — | `0x140737340..0x1407373dd` (`1.17%` MT) | 6 short leaf getters lacking `.pdata` (previously misattributed to `sub_140737310`). Now split & named in `kai.pdb`. |
| **`fdk::RenderFlow::SortDrawItems_Partition`** | in `RenderFlow` TU | `0x140611ff0` (`0.89%` MT) | in `RenderFlow` TU | MSVC `std::sort` partitioning draw items by float camera depth `[elem+0x50]`. |
| **`sora::fieldmap::Scene::SubmitObjects`** | `0x140283fb0` (`0.73%` MT) | `0x1402e4bd0` / `0x1402e4beb` (`1.01%` MT) | `ed9::` equivalent | Walks fieldmap object arrays calling `ObjectActor::vfunc_10`. |
| **`fdk::ui::MouseManager::UpdateHitTestRecursive`** | `0x14052c1f0` (`2.39%` MT) | in UI TU | in UI TU | Per-frame recursive UI tree cursor hit-test. |
| **`fdk::Material::FindShaderSwitch` / `FindParameter`** | Inlined/pre-hashed | Inlined/pre-hashed | `0x1406fb3d0` + `0x1406fb000` (`1.66%` MT) | Kai-only runtime CRC32 + `std::string` lookup; already fixed by Falcom in Sora 1st/2nd. |

All confirmed symbols are stored in `E:\Falcom Engine Slop Fix\Tracy\scripts\reversed_symbols.json` and baked into `dbghelp`-verified synthetic PDBs (`kai.pdb`: 48,869 syms, `sora_2nd`: 29,302 syms, `sora_1st`: 26,054 syms).

---

## 3. Vetted Cross-Game Hashless Optimization Roadmap (Zero Visual Regression)

### Rank #1 — Direct `ID3D11DeviceContext` Vtable State-Filter + `UpdateSubresource` CB `memcmp` Dedup
- **Target:** Main-Thread CPU (`d3d11.dll` + `nvwgf2umx.dll` + ReShade = `~3.5–4.5 ms/f`) & NV Driver Worker (`22–28%` all-thread).
- **Mechanism:** Hook `ID3D11DeviceContext` vtable at the game→context boundary with a **lock-free flat POD shadow state** (shaders, IL, topo, BS, DSS, RS, VBs, IB, samplers, SRVs, CBVs; hazard-invalidated on `OMSetRenderTargets*`/`CSSetUnorderedAccessViews`/`ClearState`/`Present`). Skip `31–36%` redundant pipeline/state binds from `fdk::MeshBatch::Draw` before they hit ReShade/`d3d11.dll`/`nvwgf2umx.dll`, and AVX2 `memcmp`-elide unchanged small CB `UpdateSubresource` calls (`1,420–2,240/f`) while feeding live CB shadows to Rank #2.
- **Estimated Win:** **`-1.0 to -2.2 ms/f` MT CPU** + **`-15% to -25%` NV driver worker CPU** (collapses Kai's CPU-bound GPU-idle bubble). **Risk:** Low–Medium.

### Rank #2 — Hashless Runtime DXBC Constant-Propagation & Dead-Branch Ubershader Specializer (`PS` + `CS`)
- **Target:** Heavy GPU `PS` & `CS` passes (`PS 0x430ED091`, `PS 0xCA3D8596`, `PS GBUFFER`, `CS 0xCC4E26E7` / `0x7711E67F`, `CS 0xF52B73EB`).
- **Mechanism:** Generalize `opt_lighting_spec.hpp` to **any** `PS`/`CS` with `dcl_temps >= 24` (or `>= 120` insts) and CB-driven dynamic branches using `falcom_world::dxbc`. Observe stable `cbN[idx].comp` values via Rank #1's live CB shadow, background-compile specialized DXBC with dead branches/loads pruned and `dcl_temps` compacted for higher SM occupancy, and dispatch only on exact `uint32_t` CB match (`<5 ns`, instant fallback to original on mismatch — mathematically bit-identical).
- **Estimated Win:** **`-0.4 to -1.5 ms/f` GPU** across all 3 games. **Risk:** Medium.

### Rank #3 — Render-Graph Bandwidth Consolidation (Shadow-Stitch + `0xDB25D13E` + Depth-Blit Aliasing)
- **Target:** Pure copy/stitch passes burning **`1.44–1.59 ms/f`** across all 3 games (`2×` larger at 4K).
- **Mechanism:** (1) Extend `opt_shadow_cache.hpp` (now with M10 2-frame stability gate) to `0xDB25D13E` (`0–1` CBV fullscreen `SV_Depth` passes); (2) add moving-camera dirty-border / Hi-Z-preserving depth copy for `0x7EE16CCB`; (3) extend `opt_rt_alias.hpp` (stale-free after M9.1) to 1-sample depth blits (`0x3B840E02` / `0x38C870D1`); (4) optional single-pass Compute SPD for the 10-pass `HiZBuild` chain.
- **Estimated Win:** **`-0.75 to -1.25 ms/f` GPU** at 1440p (`~2×` at 4K). **Risk:** Low–Medium.

### Rank #4 (Conditional / GPU-Bound Only) — RAM-Shadowed Deferred-Context Opaque Z-Prepass
- **Target:** `PS GBUFFER` `2.47×–4.75×` overdraw (`1.48–4.03 ms/f`).
- **Mechanism:** Only after Rank #1 frees CPU headroom: shadow `Map(WRITE_DISCARD)` in cached system RAM (zero WC memory readbacks) and record into two D3D11 Deferred Contexts (`cmd_zprepass` with `PS=NULL` for provably non-alpha-test opaques + `cmd_gbuffer` with `EQUAL` depth) executed in one batch (zero per-draw RTV swaps).
- **Estimated Win:** **`-0.4 to -1.8 ms/f` GPU** (at `+0.4–0.8 ms` MT CPU trade-off). **Risk:** High.

### Bonus Cross-Game CPU Micro-Patch
- **`fdk::Matrix4::Transpose` SSE2 4×4 replacement:** 21-instruction volatile-only (`xmm0..xmm5`) transpose via unique byte signature across all 3 titles — **`~1.0–2.0%` MT CPU**, bit-exact IEEE-754.

---

## 4. Permanently Rejected Approaches (Proven Bad by Testing / Tracy)

| Approach | Why Permanently Rejected |
|---|---|
| **Half-res / tiled shadow mask (`M4`, reverted)** | Violates zero visual regression (heavy soft-shadow noise even with IS-FAST + 32-tap Vogel + 3×3 bilateral). |
| **Immediate-context Z-prepass (`M8`/`M8.1`, removed)** | Reading `Map(WRITE_DISCARD)` WC memory caused micro-stutters; CB/dynamic-VB replay dropped opaque geometry & lighting; per-draw RTV swaps doubled G-buffer cost. |
| **D3D11 CB Ring (`Map(NO_OVERWRITE)` + `*SSetConstantBuffers1`) to replace `UpdateSubresource`** | D3D11 forbids drawing while mapped -> requires `Map`/`Unmap` around every draw, causing a net CPU regression vs. Rank #1 `memcmp` elision. |
| **Generic DXBC peephole / dead-UAV-store stripper** | `nvgpucomp64.dll` already runs full SSA DCE/CSE in SASS; stripping UAV stores without global liveness risks missing foliage/geometry. |
| **Hashless 2-phase GPU Hi-Z occlusion culling on Indirect Draws** | Indirect args lack AABBs/transforms; hashless reconstruction across arbitrary VS layouts is too fragile vs. Rank #4. |
| **Async `Map(READ)` staging deferral** | Tracy proved `Map(READ)` is `0.000 ms/f` across all 3 games. |
