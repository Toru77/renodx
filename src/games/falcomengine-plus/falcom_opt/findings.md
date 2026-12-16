# Falcom Engine (`fdk::`) — Cross-Game Engine Rework Findings

> **Scope:** Engine-level architectural bottlenecks shared across **Trails beyond the Horizon (`kai.exe`)**, **Trails in the Sky 1st Chapter (`sora_1st.exe`)**, and **Trails in the Sky 2nd Chapter (`sora_2nd.exe`)**.
> **Golden Rule:** **Zero visual regression** (bit-identical or pixel-diff verified). Lossy/half-resolution approximations (e.g., half-res shadow mask) are permanently rejected. All solutions must be **hashless**, **exe-update-proof**, and implemented at the D3D11 API / DXBC contract boundary inside `src/games/falcomengine-plus/`.

---

## 1. Hard Evidence: Cross-Game Deep Frame Profile Baseline (1440p Native, Vanilla / Optimizations Off)

Measured with `falcom_opt::deep_profile` (zero overflow across all 3 titles, `D3D11_QUERY_TIMESTAMP` + `D3D11_QUERY_PIPELINE_STATISTICS` + API state counters):

| Metric / Subsystem | **Kai** (`kai.exe`) | **Sora 2nd** (`sora_2nd.exe`) | **Sora 1st** (`sora_1st.exe`) |
|---|---:|---:|---:|
| Passes captured (`overflow`) | `110` (`0`) | `101` (`0`) | `96` (`0`) |
| Frame GPU ms *(excl. 1-frame bubble\*)* | `14.35 ms` *(`~8.75 ms`)* | `12.74 ms` *(`~11.38 ms`)* | `11.61 ms` *(`~7.28 ms`)* |
| Frame CPU ms | **`12.36 ms`** | **`12.39 ms`** | **`9.98 ms`** |
| Total Draws (`Indirect` draws) | `1,372` (**`630`**) | `1,625` (**`934`**) | `1,250` (**`647`**) |
| `UpdateSubresource` / frame | **`1,386`** | **`2,291`** | **`1,835`** |
| `Map` (`WRITE_DISCARD` / `READ`) | `661` / **`2`** (`#0, #3`) | `145` / **`2`** (`#0, #3`) | `136` / **`1`** (`#0`) |
| `bind_pipeline` (**Redundant**) | `1,391` (**`428` = 31%**) | `1,659` (**`593` = 36%**) | `1,282` (**`449` = 35%**) |
| **Main G-Buffer (`GBUFFER_GP`)** | `1.31 ms` GPU / `2.80 ms` CPU<br>`827` draws, **`2.47×` overdraw**, `1.97M` tris | **`4.03 ms` GPU / `5.33 ms` CPU**<br>`1,036` draws, **`2.60×` overdraw**, `1.03M` tris | `1.59 ms` GPU / `2.39 ms` CPU<br>`773` draws, **`4.75×` overdraw!**, `961K` tris |
| **Shadow Static Blits (`0x7EE16CCB` + `0xDB25D13E`)** | **`0.706 ms`** (`3× 4096²` = `50.3M` px) | **`0.857 ms`** (`4× 4096²` = `67.1M` px) | **`0.931 ms`** (`4× 4096²` = `67.1M` px) |
| **Shadow Geometry (`SHADOW_GRP`)** | `0.137 ms` GPU / `0.526 ms` CPU (`212` draws) | `0.202 ms` GPU / `1.047 ms` CPU (`313` draws) | `0.247 ms` GPU / `0.509 ms` CPU (`203` draws) |
| **Fullscreen Color & Depth Blits** (`0xA22BF9AA`, `0xC9FA40B7`, `0x38C870D1`/`0x3B840E02`) | **`0.827 ms`** (`17` blits) | **`0.618 ms`** (`13` blits) | **`0.719 ms`** (`12` blits) |
| **Pre-Frame Compute & `CS 0x98DFA972`** | `#3`: **`4.56 ms` CPU** (`Map(READ)`)<br>`#62 CS 0x98DFA972`: **`1.24 ms` CPU** | `#3 CS 0xCC4E26E7`: **`1.75 ms` GPU**<br>`#59 CS 0x98DFA972`: `0.40 ms` GPU / `0.23 ms` CPU | `#4 CS 0x7711E67F`: `0.30 ms` GPU / `0.40 ms` CPU<br>`#59 CS 0x98DFA972`: **`0.98 ms` CPU** |
| **Deferred Lighting + Sun Shadows** | `1.693 ms` (`0x430ED091`, inline PCSS) | `1.129 ms` (decoupled CSM + blur + lighting) | `0.711 ms` (decoupled CSM + blur + lighting) |
| **10-Pass Depth Mip-Chain (`HiZBuild`)** | `0.110 ms` (`10` PS passes down to `2×1`) | `0.110 ms` (`10` PS passes down to `2×1`) | `0.114 ms` (`10` PS passes down to `2×1`) |

*\*Single-frame GPU preemption/sync bubbles observed on `#102` in Kai (`5.61 ms` on 18,842 minimap pixels) and `#82`/`#85` in Sora 1st/2nd (`4.33 ms`/`1.36 ms` on a 17-inst 2-tex quad) are excluded from the true GPU work column.*

---

## 2. Engine Internals Proven via Ghidra / REA (`fdk::` Architecture)

Reverse-engineering `kai.exe`, `sora_2nd.exe`, and `sora_1st.exe` with Ghidra 12.1.4 confirmed all three games run on the **exact same `fdk::` (Falcom Development Kit) rendering architecture**:

- **Shared `fdk::` RTTI Class Hierarchy (all 3 titles):** `fdk::RendererDX11`, `fdk::RenderDeviceDX11`, `fdk::RenderFlow`, `fdk::SceneRenderer`, `fdk::MeshBatch`, `fdk::StaticMeshBatch`, `fdk::MeshBatchRendererInterface`, `fdk::Occluder` / `OccluderBox` / `OccluderPlane`, `fdk::ConstantBufferDX11`, `fdk::GPUBufferDX11`, `fdk::RenderTargetDX11`.
- **Main Frame Pipeline (`fdk::SceneRenderer::Render`, `kai.exe` `FUN_1403e0d40`):**
  1. `ShadowMap` → `VolumeFogInjection` → `PreRenderParticleFog` → `PreRenderSky` → `ClearRenderTargets` → `SkyRenderer` → `BackGround`
  2. **`Opaque` (`GBUFFER_GP`)** — issues **one single unsorted pass** (`FUN_1406d8ff0`) writing directly into **4–5 full-resolution `RGBA16F` G-Buffer MRTs** with **no global Z-prepass** and **no GPU Hi-Z occlusion culling**.
  3. **`HiZBuild`** — runs **strictly AFTER `Opaque` has already finished** (`FUN_1403c6ad0`), feeding only `SkyCloud`, `SSR`, and `SSAO` — **never fed back to cull `Opaque` or `ShadowMap` draws**.
  4. **`Deferred` → `SSR Prepare` → `VolumeFogRender` → `MapMask` → `Transparent0` → `VFXback` → `ToneMap` → `Atomosphere` → `Transparent2` → `VFXmain` → `DepthOfField` → `VFXfront` → `HeatHaze` → `GodRay` → `ColorCorrect` → `MotionBlur` → `Temporal AA` → `RestoreDepth`** — 30+ separate fullscreen passes ping-ponging ~30 MB `RGBA16F` targets via `RenderTargetPool` (`FUN_1403c8870`).
- **Material & Early-Z Behavior (`sora_2nd.exe` `FUN_140317880`):**
  - `SWITCH_ZPREPASS` (`0x1000000`) is **opt-in per material**, not global.
  - Sora 2nd added `CUSTOM_BUILD_DITHER_DISABLE` (`0x800000`), which reduced its G-buffer overdraw to `2.60×` compared to Sora 1st's **`4.75×`** (where `disc=2` near-fade `discard` kills hardware Early-Z on nearly every G-buffer shader).

---

## 3. The 4 Big Engine-Level Rework Pillars (All 3 Games, Hashless, Zero Visual Regression)

### Pillar 1 — GPU-Driven Hi-Z Occlusion Culling on Existing Indirect Draws
- **Root Cause:** All 3 games already submit **`630–934` draws via `DrawIndexedInstancedIndirect`** and already build a **10-level Hi-Z depth pyramid**, yet never use Hi-Z to cull `Opaque` (`GBUFFER_GP`), leaving **`2.47×–4.75×` pixel overdraw** and **`1.0M–2.0M` rasterized triangles** writing 4–5 `RGBA16F` MRTs every frame (`1.31–4.03 ms` GPU + `2.39–5.33 ms` CPU).
- **Engine Rework:** Intercept the indirect-argument buffers feeding `Opaque` `DrawIndexedInstancedIndirect` draws and run a **two-phase GPU Hi-Z occlusion cull** (Phase 1: cull against previous-frame Hi-Z with conservative reprojected bounds; Phase 2: re-test newly disoccluded draws against current-frame depth) — zeroing `InstanceCount` on the GPU with **zero CPU readback** and **zero visual regression**.
- **Target Win:** **`-0.8 to -2.2 ms` GPU** (largest in Sora 2nd `4.03 ms` G-buffer and Sora 1st `4.75×` overdraw).

### Pillar 2 — CPU Submission & Sync Architecture Rework (`Map(READ)` + Redundant State + Zero-Overhead Early-Z)
- **Root Cause:** All 3 games spend **`10.0–12.4 ms` CPU** per frame:
  - Synchronous **`Map(READ)`** at pass `#0` and `#3` (causing a **`4.56 ms` CPU stall** at `#3` in Kai).
  - **`CS 0x98DFA972`** stalling the CPU for **`0.98–1.24 ms`** in Kai and Sora 1st (and `0.40 ms` GPU in Sora 2nd).
  - **`31%–36%` redundant `bind_pipeline` calls** (`428–593`/frame) and **`1,386–2,291` `UpdateSubresource` calls/frame**.
  - Current `opt_gbuffer.hpp` Early-Z calls `OMGetRenderTargets` + `PSGetShader` per draw (~800×/frame), adding CPU overhead.
- **Engine Rework:**
  1. Decompile the `#0`/`#3` `Map(READ)` callers and `CS 0x98DFA972` in Ghidra to eliminate or async-defer GPU→CPU readback stalls.
  2. Add a **hashless D3D11 redundant-state filter** (deduplicate redundant `bind_pipeline` / shader / state binds).
  3. Upgrade `opt_gbuffer.hpp` to track bound RTV/DSV via ReShade's `bind_render_targets_and_depth_stencil` event (**zero `OMGetRenderTargets` calls per draw**).
- **Target Win:** **`-2.5 to -5.5 ms` CPU** (removes CPU bottleneck so GPU wins actually translate to FPS at 1440p).

### Pillar 3 — Shadow Pipeline Rework (Static-Cascade Cache + Hardware Depth Restore)
- **Root Cause:** Across all 3 games, rendering all dynamic shadow geometry (`SHADOW_GRP`) costs only **`0.14–0.25 ms` GPU**, while **`PS 0x7EE16CCB`** (3×3 static-tile stitch) + **`PS 0xDB25D13E`** burn **`0.71–0.93 ms` GPU** (`50M–67M` pixels at `4096×4096`) every single frame — up to **4× the cost of rendering the shadow map itself** — while also destroying Hi-Z by writing `oDepth` via PS.
- **Engine Rework:** Hash the constant buffer (`cb1`) driving `PS 0x7EE16CCB` per cascade slice; when the static cascade frustum is unchanged, restore the cached static cascade depth via hardware **`CopySubresourceRegion`** (preserving Hi-Z and skipping the `16.8M`-pixel stitch PS) — **100% bit-identical** and works across all 3 games.
- **Target Win:** **`-0.45 to -0.75 ms` GPU** across Kai, Sora 1st, and Sora 2nd.

### Pillar 4 — Render-Graph Bandwidth Consolidation (Virtual RT Aliasing + Single-Pass Compute Mip-Chains)
- **Root Cause:** The engine ping-pongs ~30 MB `RGBA16F` targets through **12–17× fullscreen copy blits (`0.62–0.83 ms`)** and **20+ sequential fullscreen mip-chain / blur passes (`~0.50 ms`)** every frame.
- **Engine Rework:**
  1. **Zero-Copy Virtual RT Aliasing:** Track copy-on-write aliases when a 1-sample `COLOR_BLIT` (`0xA22BF9AA`, `0xC9FA40B7`) copies `A → B` and redirect downstream SRV reads of `B` directly to `A` until either resource is written or cleared.
  2. **Single-Pass Compute Mip-Chain (SPD):** Replace the 10-pass `HiZBuild` PS chain (`0xCBC6E393`/`0x43B76E44`, `1280×720 → 2×1`) with a single-pass compute downsample (`~0.02 ms` vs `0.11 ms`).
- **Target Win:** **`-0.60 to -1.10 ms` GPU** across all 3 games (and `~2×` larger at 4K/5K).

---

## 4. Combined Realistic Engine-Rework Budget (1440p Native, Zero Visual Regression)

| Pillar | GPU Savings (1440p) | CPU Savings (1440p) | Visual Regression | Cross-Game Scope |
|---|---:|---:|---|---|
| **1. GPU Hi-Z Occlusion Culling (Indirect Draws)** | `-0.8 to -2.2 ms` | `-0.5 to -1.5 ms` | **Zero** (2-phase conservative) | Kai, Sora 1st, Sora 2nd |
| **2. CPU Readback / State Churn / Zero-Cost Early-Z** | `-0.2 to -0.6 ms` | **`-2.5 to -5.5 ms`** | **Zero** (bit-identical) | Kai, Sora 1st, Sora 2nd |
| **3. Shadow Static-Cascade Cache (`0x7EE16CCB`)** | `-0.45 to -0.75 ms` | `-0.05 ms` | **Zero** (bit-identical) | Kai, Sora 1st, Sora 2nd |
| **4. Virtual RT Aliasing + Single-Pass SPD** | `-0.60 to -1.10 ms` | `-0.15 ms` | **Zero** (bit-identical) | Kai, Sora 1st, Sora 2nd |
| **Total Combined Engine Rework** | **`-2.1 to -4.7 ms` GPU** | **`-3.2 to -7.2 ms` CPU** | **Zero** | **All 3 Games (Hashless)** |
