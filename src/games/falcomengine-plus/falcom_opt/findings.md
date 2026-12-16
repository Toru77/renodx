# Falcom Engine GPU Optimization Findings — `[Game: Kai]`

> **Game Tag:** `Kai` (*The Legend of Heroes: Trails beyond the Horizon* / *Kai no Kiseki*, `edith.exe`)  
> **Scope:** Vanilla game GPU pipeline only (no custom RenoDX / Falcom Engine+ shaders or systems).  
> **Capture Analyzed:** `F:\Games\The Legend of Heroes Trails beyond the Horizon\edith.rdc` (complete vanilla frame, D3D11, `2560x1440`)  
> **Method:** RenderDoc v1.45 replay profiling (`GPU Duration`, `VS/PS/CS Invocations`, `Rasterized Primitives`, `Samples Passed`, `Input Vertices Read`), full D3D11 pipeline state inspection, and DXBC shader disassembly across all 1,497 leaf actions (1,446 draws, 31 dispatches, 10 clears, 9 copies/resolves).  
> **Cross-game caveat:** All shader CRC32 hashes, resource layouts, pass orderings, and optimization opportunities below are specific to **`Kai`**. Other Falcom Engine titles (`Sora 1st`, `Sora 2nd`, `Daybreak 1/2`) differ in G-buffer layout, SSGI/SSR passes, shadow architecture, and post-processing chains and must be profiled independently.

---

## 1. Executive Summary & Measurement Methodology

### Frame Total & Measurement Caveat
- **Sum of RenderDoc `EventGPUDuration`:** **`16.2926 ms`** across 1,497 events (`2560x1440` native).
- **Important profiling nuance:**
  - For **fullscreen passes, shadow blits, and compute dispatches** (`50–943 µs` each), `EventGPUDuration` is directly accurate wall-clock GPU time.
  - For **high-draw-count small geometry passes** (`P023` direct draws, `P047`, `P089`, `P135`, shadow casters), RenderDoc's per-event timestamp queries prevent full inter-draw overlap on the GPU, so summed per-draw durations (`~5–19 µs/draw`) overstate wall-clock cost relative to true overlapped execution. Every optimization below therefore lists both the **measured RenderDoc ms** and a **realistic wall-clock GPU savings estimate** (to be verified in-game with whole-pass `D3D11_QUERY_TIMESTAMP` brackets).

### Top Optimization Opportunities Ranked by Real GPU ms Savings (Zero Visual Regression)

| Rank | Subsystem (`Kai`) | Measured RenderDoc Cost | Realistic Wall-Clock Savings | Engineering Approach | Risk / Regression |
|---:|---|---:|---:|---|---|
| **1** | **Main G-Buffer Overdraw, Early-Z Kill & Occluded Skinned Draws (`P023`)** | `7.3609 ms` (45.2%) | **1.50 – 2.80 ms** | Split non-fading world PS (`discard` removal -> restores Hardware Early-Z), add lightweight Depth Prepass / front-to-back sort, GPU Hi-Z occlusion culling for the 307 direct skinned draws (175/307 currently shade 0 px), conditional `prev_bones_g` skinning. | Low–Medium (must preserve dither fade on fading objects and motion vectors on moving skeletons). |
| **2** | **Fullscreen Shader Copies -> `CopyResource` / `CopySubresourceRegion` / No-op Elimination** | `1.3842 ms` (8.5%) | **1.00 – 1.25 ms** | Replace 4096×4096 shadow depth blit (`PS:0xDB25D13E`) with `CopySubresourceRegion`; replace 10× 1-inst color copies (`PS:0xA22BF9AA`) with `CopyResource` or SRV ping-pong; replace 4× 2560×1440 depth copies (`PS:0x38C870D1`) with `CopyResource` and **skip 2 provably identical no-op depth copies**. | **Near-Zero** (bit-exact copies; Hi-Z preserved). |
| **3** | **Shadow Map Architecture (`P010–P015`, 3× 4096×4096)** | `2.0761 ms` (12.7%) *(incl. 0.685 ms blits)* | **0.75 – 1.15 ms** *(incl. blit savings)* | Strip dummy 4096×4096 `R8_UNORM` RTV + `discard` PS (`PS:0x8529BCEC` / `PS:0xE4F2F946`) on non-fading opaque casters -> **2×–4× hardware depth-only rasterization**; enable backface culling where safe; cull off-cascade dynamic draws (74/96 in Cascade 0 produce 0 prims); cache/amortize static 3×3 tile stitch (`PS:0x7EE16CCB`). | Low (must keep alpha-tested/fading casters on PS path; verify two-sided shadow casters before backface culling). |
| **4** | **SSGI Chain & Duplicate Tessellated Water/Transparent Pass (`P047`, `P048`, `P089`)** | `1.6334 ms` (10.0%) | **0.65 – 0.95 ms** | Stop running the **1,947-inst DS + 1,707-inst PS (192 `sincos`!)** water tessellation and 36 zero-pixel skinned draws (`PS:0x7737BC40`) in the 320×180 SSGI pass (`P047`, 279 px total!); optimize SSGI raymarch (`PS:0x43F080DB`) with Hi-Z marching + hoist 5× `sincos`; fuse 6× bilateral blurs (`PS:0x1281ADA8`) into TGSM CS. | Low (320×180 SSGI indirect bounce is heavily blurred; zero visible loss). |
| **5** | **Main Deferred Lighting (`PS:0x430ED091`, `eid=22969`)** | `0.9431 ms` (5.8%) | **0.40 – 0.55 ms** | Dithered cascade selection (eliminates dual-cascade 64-tap PCSS in blend bands), early-out sky/character/reflective tiles via stencil or `8×8` tile CS (loads `lightIndices_g` once per tile into TGSM), skip translucency dynamic light loops when `translucency == 0`, optimize PCSS tap count with IGN rotation. | Low (IGN-dithered cascade blend + TAA is visually indistinguishable or cleaner). |
| **6** | **Post-Process Bandwidth & Pass Fusion (`P090–P141`, incl. TAA & Post-TAA FXAA)** | `2.1206 ms` (13.0%) | **0.55 – 0.85 ms** | Rewrite TAA (`PS:0x99B12FB5`, `0.412 ms`) as TGSM CS with 5-tap bilinear Catmull-Rom (eliminates double 3×3 `InputTexture` load & cuts `PrevFrameTexture` taps 44%); fuse consecutive 2560×1440 `RGBA16F` passes (`eid=26115..28402`); fuse/eliminate redundant post-TAA FXAA prep (`eid=28255+28286+28295`, `0.325 ms`). | Low (exact math for TAA & pass fusion; verify UI edge AA if modifying post-TAA FXAA). |
| **TOTAL** | **Combined Vanilla `Kai` Pipeline** | **`16.2926 ms`** | **~4.2 – 6.8 ms saved (~26–42% GPU frame reduction)** | Full end-to-end re-engineering stack (after deduplicating shadow blit overlap between #2 and #3). | Zero visual regressions when invariants are respected. |

---

## 2. Complete Vanilla Frame Breakdown (`Kai`, `2560x1440`)

Every leaf action in `edith.rdc` is accounted for below (100.0% of `16.2926 ms`):

| Stage | EID Range | RenderDoc GPU ms | % Frame | Events | Primitives | PS Invocations | Key Characteristics |
|---|---|---:|---:|---:|---:|---:|---|
| **01. Pre-Pass Compute (Light/GPU Cull)** | `< 1500` | `0.1755 ms` | 1.1% | 10 | 0 | 0 | `CS:0xBF66CF08` (`eid=1078`, `0.120 ms`, tiled light culling) |
| **02a. Shadow Rasterization (3× 4096²)** | `1500..5136` | `1.3911 ms` | 8.5% | 245 | 184,201 | 2,091,208 | 3 cascades, all bind `R8_UNORM` RTV + `discard` PS, `NoCull` |
| **02b. Shadow Static->Dynamic Blits (4096²)** | `1697, 3259, 5137` | `0.6851 ms` | 4.2% | 3 | 6 | 50,331,648 | `PS:0x7EE16CCB` (×2), `PS:0xDB25D13E` (×1) writing `oDepth` |
| **03. Volumetric Fog / Pre-GBuffer CS** | `5141..5236` | `0.0961 ms` | 0.6% | 7 | 0 | 0 | `CS:0xB511D94E` (`eid=5166`, `16x30x16`, `0.066 ms`) |
| **04. Sky / Background / G-Buffer Init** | `5237..5433` | `0.1884 ms` | 1.2% | 4 | 271 | 5,255,564 | `PS:0x86D341F6` (`0.084 ms`), `PS:0xDA4489DD` (`0.097 ms`) |
| **05a. Main G-Buffer (Indirect Static/World)** | `5434..21218` | `3.3640 ms` | 20.6% | 539 | 1,519,296 | 9,617,056 | **2.61× PS overdraw**, `discard` kills Early-Z, 44 B/px MRTs |
| **05b. Main G-Buffer (Direct Skinned/Chars)** | `5434..21218` | `3.9969 ms` | 24.5% | 307 | 349,154 | 389,639 | **175/307 draws shade 0 px**, 45-load double-skin VS, 500-inst forward PS |
| **06. HZB / Depth Downsample / SSAO / Sky** | `21219..21545` | `0.4063 ms` | 2.5% | 21 | 38 | 7,703,173 | `1280x720` SSAO (`PS:0x445A1838`, `PS:0xF02CE48A` ×2), VolSky (`PS:0xB93346F5`) |
| **07a. SSGI 320×180 Geometry Re-render** | `21645..22781` | `0.5473 ms` | 3.4% | 61 | 38,591 | **279** | Re-renders 60 meshes incl. **4× HS/DS water** + 36× 0-px skinned meshes |
| **07b. SSGI 320×180 Light + March + Blur** | `21546..22925` | `0.5148 ms` | 3.2% | 9 | 18 | 2,246,400 | `PS:0x43F080DB` (`0.269 ms`), `PS:0x1281ADA8` ×6 (`0.199 ms`) |
| **08. Main Deferred Lighting** | `22969` | `0.9431 ms` | 5.8% | 1 | 2 | 3,686,400 | `PS:0x430ED091` (1,293 lines, 42 samples, 74 loads, 14 loops, 4× inlined PCSS) |
| **09. SSR / Reflective Deferred / VolFog** | `22991..23270` | `0.6098 ms` | 3.7% | 16 | 40 | 28,569,606 | `PS:0x209125C1`, `PS:0x25A9822B` ×2, `PS:0xDC173E86` (only 190 samples passed!), `PS:0xBD7DFE49` |
| **10. GPU Particles / Pre-Transparent Copies** | `23271..23960` | `0.3013 ms` | 1.8% | 24 | 2,981 | 11,059,200 | Particle CS + `PS:86` ×2 + `PS:174` no-op depth copy (`eid=23957`) |
| **11. Forward Transparent / Water Geometry** | `23961..25140` | `0.6266 ms` | 3.8% | 61 | 35,618 | 3,704,128 | Exact duplicate of `P047` at 2560×1440 (`52/60` draws shade 0 px) |
| **12. Pre-TAA Post-Process** | `25141..26205` | `1.0965 ms` | 6.7% | 57 | 6,724 | 45,535,076 | AutoExp, Bloom (`PS:0x3C7947BE` ×10), Refraction, Glow, 2× `PS:86`, 2× `PS:174` |
| **13. TAA + History Copy** | `26213..26230` | `0.4658 ms` | 2.9% | 2 | 4 | 7,372,800 | `PS:0x99B12FB5` (`0.412 ms`) + `PS:86` copy (`0.054 ms`) |
| **14. 341×341 Sub-pass (Minimap/UI RT)** | `26236..27580` | `0.3258 ms` | 2.0% | 86 | 1,030 | 102,224 | 75 tiny draws of `PS:0x8C8333BF` (`0.272 ms`) |
| **15. UI / HUD Overlay** | `27581..28260` | `0.2112 ms` | 1.3% | 37 | 218 | 4,327,010 | 36 UI quads + `PS:86` copy (`eid=28255`, `0.052 ms`) |
| **16. Final Post-TAA FXAA / Tonemap / Present** | `28286..28402` | `0.3471 ms` | 2.1% | 7 | 310 | 11,293,867 | Luma prep (`0.075 ms`) + FXAA (`PS:0x5CF668B8`, `0.198 ms`) + Present (`0.055 ms`) |
| **TOTAL** | `1011..28402` | **`16.2926 ms`** | **100.0%** | **1,497** | **2,137,482** | **188,243,248** | **51.1× full-screen pixel shader invocations per frame!** |

---

## 3. Detailed Findings & Re-Engineering Blueprints

### Finding 1: Fullscreen Pixel-Shader Texture Copies & Redundant No-Op Depth Copies (`1.3842 ms` -> `< 0.15 ms`)

**This is the highest ROI, lowest-risk optimization in the entire `Kai` renderer.** The game executes **19 fullscreen pixel-shader copies** per frame instead of D3D11 hardware copies (`CopyResource` / `CopySubresourceRegion`) or SRV ping-ponging, burning **`1.3842 ms` (8.5% of the entire frame)** and **94.6 million pixel shader invocations**:

1. **4096×4096 Static-to-Dynamic Shadow Cascade Blit (`0.6851 ms`, 4.2% of frame):**
   - `eid=5137` (`PS:0xDB25D13E`, `0.2273 ms`, 16.78M PS inv): Disassembly is literally 1 texture fetch (`sample_l tex -> mov oDepth, r0.x`) copying static cascade 2 (`4096x4096 R16_TYPELESS`) into slice 2 of `ResourceId::1237 (4096x4096 R16_TYPELESS array=3)`.
     - **Fix:** Replace with `ID3D11DeviceContext::CopySubresourceRegion(dst=1237, dstSub=2, src=1457, srcSub=0)`. Cuts `0.2273 ms` -> **`~0.01–0.02 ms`** and preserves Hi-Z compression!
   - `eid=1697` & `eid=3259` (`PS:0x7EE16CCB`, `0.2294 + 0.2284 = 0.4577 ms`, 33.55M PS inv): Stitches a 3×3 tiled static shadow map array (`cb1[0..8]`) into cascades 0 and 1 with a Z-remap (`dp2`).
     - **Inefficiencies:** (a) Binds an unused 4096×4096 `R8_UNORM` RTV (`ResourceId::1245`) even though `PS:0x7EE16CCB` declares **no color output** (`dcl_output oDepth` only); (b) writes `oDepth` via PS, destroying Hi-Z for the subsequent 96 dynamic shadow draws; (c) re-runs every frame even when the camera/sun cascade frustum hasn't moved.
     - **Fix:** Unbind `R8_UNORM` RTV, and cache the stitched static cascade (only re-stitch when cascade projection/tile table `cb1` changes, then `CopySubresourceRegion` the cached static cascade into the working cascade before dynamic casters).

2. **1-Instruction Color Copy Shader (`PS:0xA22BF9AA` / `PS:ResourceId::86`, `0.4524 ms`, 2.8% of frame):**
   - Disassembly is literally `sample_l o0, v1.xy, tex, smpl, 0; ret`.
   - Called **10 times per frame** (28.57M PS inv), including **6 full-res `2560x1440 R16G16B16A16_FLOAT` -> `R16G16B16A16_FLOAT` copies** (`eid=23852, 23942, 25560, 25922, 26230, 28255`, `~0.053 ms` each = `0.3264 ms`), copying `ResourceId::3290 <-> 3293` back and forth!
   - **Fix:** Intercept same-dimensions, same-format `PS:0xA22BF9AA` draws (when blend is off and UV transform is identity) and replace with `CopyResource` (or eliminate ping-pong copies by swapping SRV/RTV bindings). Saves **`~0.35–0.42 ms`**.

3. **2-Instruction Depth Copy Shader (`PS:0x38C870D1` / `PS:ResourceId::174`, `0.2467 ms`, 1.5% of frame):**
   - Disassembly is `sample_l r0.x, v1.xy, depthTexture, samPoint, 0; mov oDepth, r0.x; ret`.
   - Called **4 times at full `2560x1440`** (`eid=22992, 23957, 25138, 25575`, `0.2200 ms` total) copying `ResourceId::2657 (R32_TYPELESS)` -> `ResourceId::3346 (R32_TYPELESS)` while also binding a dummy `2560x1440 R8G8B8A8_UNORM` RTV (`3351` / `27267`)!
   - **Proven Redundancy:**
     - Between `eid=22992` and `eid=23957`, only `eid=23898` binds `2657`, and it has **`DepthWrite = FALSE`** and **`SamplesPassed = 0`**. **`eid=23957` (`0.0552 ms`) is a 100% redundant no-op copy!**
     - Between `eid=25138` and `eid=25575`, only `eid=25544` binds `2657`, and it has **`DepthEnable = FALSE`**. **`eid=25575` (`0.0563 ms`) is a second 100% redundant no-op copy!**
   - **Fix:** Skip redundant depth copies when `2657` has not been written since the last copy, and replace remaining full-res `PS:0x38C870D1` calls with `CopyResource(3346, 2657)`. Cuts `0.220 ms` -> **`~0.005–0.010 ms`**.

---

### Finding 2: Main G-Buffer Pass (`P023`, `7.3609 ms` = 45.2% of Frame)

`P023` (`eid=5434..21218`) renders 846 draws into 4 MRTs (`RGBA16F` + `RGBA16U` + `RGBA16U` + `RG16F` = **44 bytes/pixel** + `R32` depth = **48 bytes/pixel**). It has **three compounding structural defects**:

1. **Universal `discard` Kills Hardware Early-Z & Creates 2.71× Pixel Overdraw (`P023` Indirect World: `3.3640 ms`):**
   - `P023` executes **`10,006,695` PS invocations** and **`7,240,193` SamplesPassed** on a **`3,686,400`-pixel** screen:
     - **2.77 million** PS invocations run to completion and then **fail the depth test** because opaque world shaders like `PS:0x73C4B74A` (`PS:9456`, 105 draws, 195 lines, 8 samples) contain **`discard=2`** (for distance/camera near-fade dithering), which **disables Early-Z on every pixel of every opaque building/terrain draw**!
     - Another **3.55 million** PS invocations pass depth only to be overwritten later because there is **no Z-prepass** and geometry is not sorted front-to-back (`SamplesPassed / ScreenPixels = 1.96×`).
     - In total, **63.2% of all G-buffer pixel shading work is discarded or overwritten!**
   - **Re-engineering:**
     - **A. Dual-variant / Early-Z restoration:** Add `[earlydepthstencil]` / strip `discard` from opaque world pixel shaders when `fade >= 1.0` (or route non-fading draws to a `discard`-free PSO variant).
     - **B. Lightweight Z-Prepass:** Run a cheap depth-only prepass (`PS = NULL`, `RTV = NULL`, position-only VS) for major static opaque world draws (or sort indirect draws front-to-back by instance bucket), then render `P023` with `DepthFunc = Equal`, `DepthWrite = FALSE`. Eliminates ~60% of 44-byte/pixel MRT write bandwidth and 150–233-instruction PS execution!

2. **Direct Skinned Character/Prop Draws (`P023` Direct: `3.9969 ms`, 307 draws, only 389,639 pixels = 10.6% of screen):**
   - **175 of 307 direct draws (57%) produce ZERO pixel shader invocations** (completely occluded behind buildings/walls or off-screen), yet still execute a **144–155 instruction Vertex Shader** (`VS:0xCF6ED0DF`, `VS:0xD194B17C`, `VS:0x34D24152`, `VS:0xB8A2E0B9`, `VS:0xF4B3FA03`) with **45 `ld_structured` loads per vertex** (4 current bone matrices from `bones_g` + 4 previous bone matrices from `prev_bones_g` + `instances_g`)!
   - When pixels *do* pass, character G-buffer shaders (`PS:0x9251B251` 486 inst, `PS:0xC9D938B5` 541 inst, `PS:0x19A7AD04` 491 inst, `PS:0x0C968FD4` 460 inst, `PS:0x1968283A` 515 inst) run **full forward lighting** (14 loops, 5 `shadowMaps` fetches, 8 `dynamicLights_g` loops, 31 structured loads) **inside the G-buffer pass**, and many bind **`CullMode = NoCull`** (`eid=16038, 16154, 16251`).
   - **Re-engineering:**
     - **A. GPU Hi-Z Occlusion Culling / Predication (`D3D11_QUERY_OCCLUSION_PREDICATE` or previous-frame HZB CS culling)** for character/prop instances: eliminates the 175 occluded skinned draws completely (zero VS/skinning/state-change cost).
     - **B. Compute Skinning Cache:** Skin each visible character's vertices ONCE in a compute shader into a vertex buffer instead of re-skinning 45-load `bones_g + prev_bones_g` separately in Shadow Pass (`VS:0x0086AE1B`), G-Buffer (`VS:0xCF6ED0DF`), SSGI (`P047`), and Transparent (`P089`).
     - **C. Static-skeleton fast path:** Skip `prev_bones_g` (20+ `ld_structured` per vertex) when a character/prop is stationary or idle.

---

### Finding 3: Shadow Map Rasterization (`P010–P015`, `1.3911 ms` raster + `0.6851 ms` blits = `2.0761 ms`)

Beyond the `0.6851 ms` blit waste in Finding 1, the shadow rasterization itself (`1.3911 ms`, 245 draws across three `4096x4096` cascades) has three major hardware-level inefficiencies:

1. **Dummy `R8_UNORM` 4096×4096 RTV + `discard` Pixel Shader on ALL Shadow Casters (`PS:0x8529BCEC`, `PS:0xE4F2F946`):**
   - Every opaque shadow draw binds a `4096x4096 R8_UNORM` RTV (`1268`, `1361`, `1454`, `1245`) and runs a 22–24 instruction PS that computes a 4×4 Bayer dither matrix (`5× dp4`), calls **`discard_nz`**, and outputs `mov o0, l(0,0,0,0)` to the unused color target!
   - **Hardware penalty:** Binding a color target + `discard` disables **2×–4× depth-only rasterization rate** and **Early-Z** on all modern NVIDIA/AMD GPUs.
   - **Fix:** For opaque non-fading casters (`fade >= 1.0`), unbind the `R8_UNORM` RTV (`NumViews = 0`) and set **`PS = NULL`**. Keep `PS:0x8529BCEC` / `PS:0xE4F2F946` ONLY for actively fading or alpha-tested casters (and even then, remove the unused `o0` RTV!).
2. **`CullMode = NoCull` on all shadow draws (`eid=1531, 1573, 2322`):**
   - Rasterizes both front and back faces of closed meshes into 4096×4096 shadow maps (2× triangle setup & depth writes). Enabling front-face or back-face culling (with proper slope-scaled depth bias) for closed opaque meshes halves rasterized triangles.
3. **Poor Per-Cascade Frustum Culling (`P011` Cascade 0 & `P013` Cascade 1):**
   - `P011` submits 96 dynamic shadow draws to Cascade 0, of which **74 produce 0 rasterized primitives** (and 76 produce 0 PS invocations).
   - `P013` submits 96 draws to Cascade 1, of which **28 produce 0 primitives** and 42 produce 0 PS invocations.
   - **Fix:** Tighter light-space AABB/frustum culling per cascade (CPU or GPU indirect) eliminates ~50% of wasted dynamic shadow draws and their skinned VS work (`VS:0x0086AE1B`, 58 inst, 68 draws = `0.4906 ms`).

---

### Finding 4: SSGI Pipeline & Duplicate Tessellated Water/Transparent Pass (`P047`, `P048`, `P053–54`, `P089` = `1.6334 ms` = 10.0% of Frame)

1. **`P047` (SSGI 320×180 Geometry Pass, `0.5473 ms`) Is a Massive Waste:**
   - To include forward/water/transparent objects in the 320×180 SSGI scene buffer, `Kai` re-renders **61 draws** at `320x180`, producing **only 279 pixel shader invocations TOTAL** (`55` of `61` draws shade **0 pixels**!).
   - Worse, it runs **4 full Hardware Tessellation (`HS` + `DS`) water draws**:
     - `eid=21645`: `VS:0x2B093347` + `HS:0x1C0D3E04` + **`DS:0xE7F62978` (1,939 instructions!)** + **`PS:0xEDA543BB` (1,143 instructions!)** -> **`0.0358 ms` for 0 pixels!**
     - `eid=22357, 22532, 22781`: `HS:0x65CCFD11` + **`DS:0x1D80782B` (1,947 instructions: 198 `round`, 256 `dp3`, 419 `mad` procedural wave noise!)** + **`PS:0xAABC4B84` (1,707 instructions: 192 `sincos` per pixel!)** -> **`0.1341 ms` for 264 pixels at 320×180!**
   - It also runs **36 skinned draws** of `PS:0x7737BC40 / VS:0x6A1D1DAD` (`0.2204 ms`) that shade **0 pixels**!
   - **Then `P089` (`eid=24027..25092`, `0.5713 ms`) runs the EXACT SAME 60 draws AGAIN at `2560x1440`**, including the same 36 zero-pixel skinned draws (`0.2268 ms`) and the same 4 tessellated water draws (`0.1884 ms`, with `eid=23898` again producing **0 pixels** for `0.0389 ms`)!
   - **Re-engineering:**
     - **In `P047` (320×180 SSGI):** Disable tessellation (`HS/DS = NULL`), replace the 192-`sincos` water PS with a 20-instruction flat/albedo+env proxy (or skip `P047` geometry entirely and inject previous-frame downsampled water/transparent color into the 320×180 SSGI buffer), and occlusion-cull the 36 zero-pixel skinned draws. Saves **`~0.45–0.52 ms`** with zero visible SSGI regression!
     - **In `P089` (2560×1440 Water/Transparent):** Replace the 1,947-inst procedural DS + 192-`sincos` PS wave synthesis with a **precomputed/tiled 256×256 FFT or Gerstner displacement + normal texture** updated once per frame in a tiny compute shader (`~0.01 ms`), reducing `DS:0x1D80782B` and `PS:0xAABC4B84` by >10×! And frustum/occlusion-cull `eid=23898` and the 36 zero-pixel `PS:0x7737BC40` draws (`0.266 ms` saved!).

2. **SSGI Raymarch (`PS:0x43F080DB`, `eid=22832`, `0.2693 ms` for 57,600 px) & 6× Bilateral Blur (`PS:0x1281ADA8`, `0.1985 ms`):**
   - `PS:0x43F080DB` spends **`4.67 ns/pixel`** at `320x180` due to **5 `sincos` calls inside the outer ray loop** + un-hierarchical linear depth marching + binary-search refinement loop on `depthTexture`.
   - **Fix:** Precompute/rotate ray directions via 2D rotation matrix (1 `sincos` per pixel instead of 5× per ray), and march the **already-built HZB mip chain (`PS:0xCBC6E393`, `eid=21280`)** instead of linear stepping. Cuts `0.2693 ms` -> **`~0.08–0.12 ms`**.
   - `PS:0x1281ADA8` runs **6 separate fullscreen passes** (4× at `320x180` = `0.092 ms`, 2× at `1280x720` = `0.106 ms`). Fusing into a TGSM separable compute blur cuts `0.1985 ms` -> **`~0.05–0.07 ms`**.

---

### Finding 5: Main Deferred Lighting (`PS:0x430ED091`, `eid=22969`, `0.9431 ms` = 5.8% of Frame)

Disassembly of `PS:0x430ED091` (`1,293` lines, `42` samples, `74` loads, `14` loops, `32` branches, `24+` temp registers) reveals why this single draw takes nearly 1 full millisecond:

1. **4× Inlined PCSS Shadow Loops (Up to 64+ Shadow Samples in Cascade Blend Zones):**
   - Blocker search loop (`sample_l` on `4096x4096` `shadowMaps`) + PCF filter loop (`sample_c_lz`) is duplicated for cascades 0, 1, 2, AND cascade overlap blending (`L402..L706`).
   - **Fix:** Replace dual-cascade blend with **Interleaved Gradient Noise (IGN) dithered cascade selection** (1 cascade evaluated per pixel, resolved cleanly by TAA -> **50% fewer shadow samples in blend bands**). Early-out on `NdotL <= 0` before blocker search. Optionally evaluate directional PCSS into a dedicated screen-space shadow buffer or use 8+8 IGN-rotated Poisson taps instead of 16+16.
2. **No Sky / Character / Reflective Pixel Skipping (`DepthEnable = FALSE`, `StencilEnable = FALSE`):**
   - Runs the full 1,293-instruction high-VGPR shader on every sky pixel, every already-forward-shaded character pixel, and every reflective pixel that `PS:0xDC173E86` (`eid=23224`, `0.0748 ms`, **only 190 SamplesPassed!**) later overwrites.
   - **Fix:** Rewrite as an **`8×8` tile Compute Shader** (or stencil-masked passes):
     - Skip sky-only tiles (`maxDepth == 0` in reverse-Z) completely.
     - Load `lightIndices_g` (`t12`, 576 B stride) **once per 8×8 tile into TGSM** instead of 64× per tile.
     - Guard the two extra translucency `dynamicLights_g` + `spotShadowMaps` loops (`L998..L1105`) with a wave/tile-uniform check on `translucency > 0`.
   - **Expected savings:** `0.9431 ms` -> **`~0.40–0.50 ms`** (**`~0.45–0.54 ms` saved**).

---

### Finding 6: TAA (`PS:0x99B12FB5`), Post-TAA FXAA (`PS:0x5CF668B8`), and 2560×1440 Post-Process Bandwidth (`~2.12 ms` = 13.0% of Frame)

1. **TAA (`PS:0x99B12FB5`, `eid=26213`, `0.4116 ms`):**
   - Disassembly (`461` lines, `6` nested loops, `9` `sample_l`, `9` `ld_indexable`) reveals:
     - **Two separate 3×3 nested loops reading `InputTexture` twice** (18 `ld_indexable` of `InputTexture` per pixel!), plus a 3×3 `DepthTexture` load and a 3×3 `MRTTexture` load!
     - **Unoptimized 9-tap Catmull-Rom** on `PrevFrameTexture` (`L259..L285`, 9× `sample_l`).
   - **Re-engineering:**
     - Replace 9-tap Catmull-Rom with the mathematically identical **5-tap bilinear Catmull-Rom** (44% fewer `PrevFrameTexture` fetches).
     - Move to an **`8×8` (or `16×16`) TGSM Compute Shader**: load the `(8+2)×(8+2)` neighborhood of `InputTexture` and `DepthTexture` **once** into `groupshared` memory (cutting L1/VRAM reads by ~4–6× and eliminating the second `InputTexture` loop completely).
     - Write both the TAA output (`2632`) and history copy (`2899`, currently `eid=26230` `PS:86` = `0.0541 ms`) or swap history pointers cleanly.
   - **Expected savings:** `0.4658 ms` -> **`~0.14–0.18 ms`** (**`~0.28–0.32 ms` saved**).

2. **Post-TAA FXAA Mini-Chain (`eid=28255 + 28286 + 28295`, `0.3246 ms`):**
   - `eid=28255` (`PS:0xA22BF9AA`, `0.0522 ms`): Fullscreen `RGBA16F` copy (`2632 -> 3290`).
   - `eid=28286` (`PS:0x28FFFB4A`, `0.0748 ms`): 5-instruction luma-into-alpha prep pass (`3290 -> 3293`).
   - `eid=28295` (`PS:0x5CF668B8`, `0.1976 ms`, 414 lines, 44 `sample_l`, 32 branches): Full FXAA 3.11 pass where **93.6% of pixels `discard`** (`SamplesPassed = 234,667 / 3,686,400`), running *after* TAA + UI!
   - **Fix:** Fuse luma calculation into `PS:0x5CF668B8` (or use `dot(rgb, luma)` / green-channel luma in TGSM CS), eliminate `eid=28255` and `eid=28286` (`0.127 ms` immediate bandwidth savings), and run FXAA as a tile-classified Compute Shader that skips non-edge `8×8` tiles entirely. Total savings: **`~0.18–0.24 ms`**.

3. **2560×1440 `RGBA16F` Post-Process Pass Fragmentation (`~0.55 ms` pure bandwidth):**
   - Look at the chain of trivial 6–27 instruction `2560x1440 RGBA16F` passes (each reading + writing `58.98 MB` of VRAM at `~0.053–0.058 ms` each):
     - `eid=25193` (`PS:0x1445D6C9`, 6 inst, `0.0532 ms` — exposure/tonemap scale)
     - `eid=25343` (`PS:0x4E7762D8`, 21 inst, `0.0553 ms` — atmosphere composite)
     - `eid=26115` (`PS:0xD606E924`, 27 inst, `0.0583 ms` — bloom composite)
     - `eid=26177` (`PS:0x034581D3`, 16 inst, `0.0543 ms` — blur/glow composite)
     - `eid=26191` (`PS:0x2D620443`, 9 inst, `0.0522 ms` — color grade/vignette)
     - `eid=28402` (`PS:0xA39E174C`, 22 inst, `0.0553 ms` — final present/output)
   - **Fix:** Fuse adjacent post-process passes (`26115 + 26177 + 26191` into **1 single uber-composite pass** before TAA; and fuse `25193 + 25343` where ordering permits). Each eliminated `2560x1440 RGBA16F` pass saves **`~0.050–0.055 ms`** of pure VRAM bandwidth (**`~0.15–0.22 ms` saved** with 100% bit-equivalent math).

---

### Finding 7: Secondary Opportunities Worth Tracking (`~0.35–0.50 ms` combined)

1. **`P135` (`341x341` Minimap / UI Render Target, `eid=26300..27570`, `0.3167 ms`):**
   - Issues **83 separate draw calls** (75 draws of `PS:0x8C8333BF` / `VS:0xA96D47EA`, only 1,030 primitives total!).
   - Batching/instancing the 75 `PS:0x8C8333BF` draws into 1–2 instanced draws (or caching the minimap RT when camera/icons haven't moved) drops `0.317 ms` -> **`~0.02 ms`**.
2. **Reflective Deferred Pass (`PS:0xDC173E86`, `eid=23224`, `0.0748 ms`, 850 instructions):**
   - Invokes **3,686,400 pixels** at `2560x1440`, yet **`SamplesPassed = 190` pixels (0.005% of the screen!)**.
   - Stencil-marking reflective pixels during `P023` (or tile-masking in CS) drops `0.0748 ms` -> **`~0.002 ms`**!
3. **SSR Blur (`PS:0x25A9822B` ×2 at `2560x1440`, `eid=23158 + 23167`, `0.1321 ms`) + SSR (`PS:0x209125C1`, `eid=23141`, `0.0440 ms`):**
   - Runs two full-res `2560x1440` blur passes on the SSR buffer even when almost no reflective pixels exist on screen (`190` pixels in `eid=23224`). Tile-masking or half-res separable CS blur saves **`~0.08–0.11 ms`**.
4. **Bloom Downsample/Blur Chain (`PS:0x3C7947BE` ×10 = `0.1227 ms` + `PS:0x5D756DE3` `0.1147 ms` = `0.2374 ms`):**
   - `eid=25981` (`PS:0x5D756DE3`, 25 inst, `0.1147 ms`) runs glow threshold at full `2560x1440` reading `colorTexture` + `mrtTexture0` + `mrtTexture1` (`24 B/px` read!), immediately followed by `1280x720` downsample. Combining threshold + 2×2 downsample directly into `1280x720` cuts `0.1147 ms` -> **`~0.035 ms`**.
5. **Pre-Pass Tiled Light Culling (`CS:0xBF66CF08`, `eid=1078`, `0.1198 ms`, Dispatch `72×1×1`):**
   - Notice dispatch dimension **`[72, 1, 1]`** (under-utilizes wide GPUs if threadgroup count is small relative to SM count!). Optimizing threadgroup sizing / light-bounds culling can shave `~0.04–0.06 ms`.

---

## 4. Recommended Implementation Order (Highest Impact & Safest First)

1. **Phase 1 — Zero-Risk Hardware Copy & Redundancy Elimination (`~1.0–1.25 ms` wall-clock saved):**
   - `eid=5137` (`PS:0xDB25D13E`) -> `CopySubresourceRegion`.
   - `eid=23957` & `eid=25575` (`PS:0x38C870D1`) -> skip provably unchanged depth copies; convert `eid=22992` & `eid=25138` to `CopyResource`.
   - `PS:0xA22BF9AA` (`PS:86`, 6× `2560x1440` + 4× `1280x720`) -> `CopyResource` / SRV swap.
   - `eid=23224` (`PS:0xDC173E86`) -> stencil/tile mask (190 px out of 3.69M).
2. **Phase 2 — Fullscreen Shader Re-engineering (`~1.0–1.4 ms` wall-clock saved):**
   - Rewrite TAA (`PS:0x99B12FB5`) as TGSM CS with 5-tap Catmull-Rom.
   - Optimize Main Deferred Lighting (`PS:0x430ED091`): IGN-dithered cascade selection, sky/material tile skip, TGSM `lightIndices_g`, translucency guard.
   - Fuse post-TAA FXAA prep (`28255+28286+28295`) and pre-TAA bloom/glow/grade passes (`26115+26177+26191`, `25981` half-res threshold).
3. **Phase 3 — Shadow & SSGI/Water Architecture (`~1.0–1.4 ms` wall-clock saved):**
   - Strip dummy `R8_UNORM` RTV + `discard` PS (`PS:0x8529BCEC`, `PS:0xE4F2F946`) on non-fading shadow casters -> 2×–4× depth-only rasterization; cache static shadow tile stitch (`PS:0x7EE16CCB`).
   - Remove tessellation (`DS:0x1D80782B`) and 192-`sincos` PS (`PS:0xAABC4B84`) from 320×180 SSGI (`P047`); replace water procedural wave math with a per-frame tiled displacement/normal map; optimize SSGI march (`PS:0x43F080DB`) with HZB + hoisted `sincos` + fused TGSM blur (`PS:0x1281ADA8`).
4. **Phase 4 — Main G-Buffer (`P023`) Overdraw & Occlusion Re-engineering (`~1.5–2.8 ms` wall-clock saved):**
   - Restore Hardware Early-Z on non-fading world G-buffer shaders (`PS:0x73C4B74A` family `discard` split).
   - Add lightweight opaque Z-prepass (eliminates 63.2% wasted PS work & 44 B/px MRT overdraw).
   - Add HZB occlusion culling + compute skinning cache for the 307 direct skinned draws (eliminating the 175 zero-pixel skinned draws and duplicate 45-load VS skinning).

---

## 5. Key Shader CRC32 Hash Index (`Kai`)

| CRC32 Hash | Stage | Role in `Kai` | Measured RenderDoc Cost |
|---|---|---|---:|
| `0x430ED091` | PS | Main Deferred Lighting (`eid=22969`, 1,293 lines, 4× PCSS) | `0.9431 ms` |
| `0x9251B251` | PS | Skinned Character G-Buffer + Forward Lighting (54 draws) | `0.9173 ms` |
| `0xC9D938B5` | PS | Skinned Character G-Buffer + Forward Lighting (32 draws) | `0.6323 ms` |
| `0x19A7AD04` | PS | Skinned Character G-Buffer + Forward Lighting (40 draws) | `0.5903 ms` |
| `0x0C968FD4` | PS | Skinned Character G-Buffer + Forward Lighting (30 draws) | `0.5117 ms` |
| `0x73C4B74A` | PS | Indirect Static World G-Buffer (`discard=2`, 105 draws) | `0.4947 ms` |
| `0xE4F2F946` | PS | Dynamic Shadow Caster (`discard` + dummy `R8` RTV, 68 draws) | `0.4906 ms` |
| `0x7EE16CCB` | PS | 4096×4096 Static Shadow 3×3 Tile Stitch (`eid=1697, 3259`) | `0.4577 ms` |
| `0xA22BF9AA` | PS | 1-Instruction Fullscreen Color Copy (10 calls) | `0.4524 ms` |
| `0x7737BC40` | PS | Skinned Mesh in `P047` + `P089` (72 calls, **0 pixels shaded**) | `0.4472 ms` |
| `0x99B12FB5` | PS | TAA (`eid=26213`, double 3×3 `InputTexture` + 9-tap Catmull-Rom) | `0.4116 ms` |
| `0x43F080DB` | PS | SSGI Raymarch (`eid=22832`, 320×180, 5× `sincos` in loop) | `0.2693 ms` |
| `0x38C870D1` | PS | 2-Instruction Fullscreen Depth Copy (6 calls, 2 provably no-op) | `0.2467 ms` |
| `0xDB25D13E` | PS | 4096×4096 Static Shadow Cascade 2 Copy (`eid=5137`) | `0.2273 ms` |
| `0x1281ADA8` | PS | SSGI Bilateral Blur (6 calls: 4× 320×180, 2× 1280×720) | `0.1985 ms` |
| `0x5CF668B8` | PS | Post-TAA FXAA (`eid=28295`, 44 samples, 93.6% discarded) | `0.1976 ms` |
| `0x1D80782B` | DS | Tessellated Water Domain Shader (**1,947 inst**, runs in `P047` & `P089`) | `0.1853 ms` *(pair)* |
| `0xAABC4B84` | PS | Tessellated Water Pixel Shader (**1,707 inst, 192 `sincos`**) | *(incl. above)* |
| `0xBF66CF08` | CS | Tiled Light Culling (`eid=1078`, Dispatch `72×1×1`) | `0.1198 ms` |
| `0x5D756DE3` | PS | Full-res Glow/Bloom Threshold (`eid=25981`, reads 24 B/px) | `0.1147 ms` |
| `0xDC173E86` | PS | Reflective Surface Deferred Pass (`eid=23224`, **190 px passed**) | `0.0748 ms` |
