# Falcom Engine (`fdk::`) — Cross-Game Tracy & Engine Rework Findings

> **Scope:** Engine-level architectural bottlenecks shared across **Trails beyond the Horizon (`kai.exe`)**, **Trails in the Sky 1st Chapter (`sora_1st.exe`)**, and **Trails in the Sky 2nd Chapter (`sora_2nd.exe`)** (and future `fdk::` D3D11 titles).
> **Golden Rule:** **Zero visual regression** (bit-identical or pixel-diff verified). All solutions must be **100% hashless**, **exe-update-proof**, and implemented at the D3D11 API / DXBC contract boundary inside `src/games/falcomengine-plus/`.

---

## 0. Bottleneck Attribution — Read This Before Picking Any Optimization (Dec 17, post-M18 Tracy)

**Kai = GPU-bound. Sora 2nd = borderline: CPU sets the pace during geometry passes, GPU everywhere else. Sora 1st (DLSS on) = GPU-bound.** Earlier milestones assumed "CPU-bound" because `cpu_ms > gpu_ms` in the report. That comparison means nothing: `cpu_ms` is present-to-present wall time, and `gpu_ms` is a first-to-last timestamp span that includes GPU idle gaps, so the two are always about equal.

Method: `tracy_analyze` now prints `CPU SUBMIT vs GPU EXECUTE`. For each GPU pass zone it compares the CPU time spent submitting the pass, the GPU time spent executing it, and the lag between CPU submit and GPU start. A lag that stays positive means the GPU always has queued work, so it is the limiter. A lag near zero with `gpu/cpu ≈ 1` means the GPU is executing at the speed the CPU submits.

| Game (1440p, post-M18 Tracy build) | Frame | CPU→GPU lag p10 / p50 / p90 | Verdict |
|---|---:|---:|---|
| **Kai** (native, no DLSS) | `8.06 ms` | `1.52 / 4.06 / 6.21 ms` | **GPU-bound.** The GPU is always 1.5–6 ms behind the CPU. CPU or draw-call savings do not raise FPS on this machine and setting. |
| **Sora 2nd** (native, no DLSS) | `8.29 ms` | `0.63 / 1.80 / 2.23 ms` | **Borderline.** `SHADOW_GRP` CPU `0.794` vs GPU `0.796 ms` (`gpu/cpu = 1.00`): the GPU runs at CPU submit speed. `GBUFFER` CPU `3.58` vs GPU `2.00 ms`. The GPU catches up during fullscreen passes. |
| **Sora 1st** (DLSS on) | `11.28 ms` | `29.6 / 31.7 / 33.9 ms` | **Heavily GPU-bound** (about 3 frames queued; DLSS is billed to `0x1343A4D6` at `4.57 ms`). |

The Tracy build adds CPU work per pass change, so Release builds are *more* GPU-bound than this table shows.

Consequences:
- **M19's "143 FPS" result was a different spot, not a win.** The same-spot A/B gave `141.5` (OFF) vs `138.9` (Aggressive) FPS. It skipped `91` caster draws worth `0.07 ms` GPU and `0` clears. M19.1 has not been verified in game yet.
- **Where the GPU time goes in Kai:** geometry passes total only about `1.5 ms` (`GBUFFER 1.33` + `SHADOW_GRP 0.15`). Fullscreen and full-res passes total about `6.5 ms`: `0x430ED091` lighting `1.75`, 4096² shadow stitch `0x7EE16CCB ×2 + 0xDB25D13E` `0.66`, blits `0xA22BF9AA ×9` `0.38`, SSGI march+blur `0x43F080DB`/`0x1281ADA8` `~0.48`, plus about 15 more full-res passes at `0.1–0.25 ms` each.
- **Draw-call reduction pays off only where the CPU sets the pace:** Sora 2nd geometry passes, weaker CPUs, and lower internal resolutions. It does nothing for Kai at native 1440p on an RTX 4070.
- `0x7EE16CCB` is a fullscreen `SV_Depth`-export pass that writes the static shadow tile (`t0` + `cb1` tile transform) into every 4096² cascade every frame. It is bandwidth-bound: a `CopySubresourceRegion` restore costs the same, which is why M6 failed. Only *not running it* saves time.
- Every future milestone should state which of the two limiters it attacks and what this test showed for that game.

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
3. **Kai `PS 0x8C8333BF [341×341]` (`5.80–6.04 ms`) is NVIDIA DLSS 4.5 Transformer DLAA (100% GPU-bound!):** Corrected via RTSS (`RTX 4070: 100% | 194.5 W | 75.5 FPS`) and `C:\Users\Toru\AppData\Local\FALCOM\Kai\settings.yaml` (`render_scale: 100`, `dlss: DLSS45`). `sl.dlss.dll` / `nvngx_dlss.dll` executes outside ReShade's `Draw`/`Dispatch` hooks right after the `341×341` minimap pass (`0x8C8333BF`), so `opt_timer` / `opt_tracy` bills DLSS 4.5's `5.80 ms` GPU time to `0x8C8333BF` — identical to `PS 0x1343A4D6` billing `4.32 ms` of DLSS 4.5 in Sora 1st (`1.32 ms` in Sora 2nd). Kai's non-DLSS game GPU budget is **`7.81 ms`** (`6.08 ms` Sora 2nd, `6.43 ms` Sora 1st).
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

| **`fdk::StaticMeshBatch::Render` & `instance_cull` CS** | `0x140505a20` (`use_indirect +0x154`, `indirect_args +0xe0`, `world_aabb +0x68/+0x78`) | `0x14062a2e0` (`use_indirect +0x170`, `indirect_args +0xf8`, `world_aabb +0x68/+0x78`) | `0x140712170` (`use_indirect +0x14c`, `indirect_args +0xe0`, `world_aabb +0x68/+0x78`) | **GAME-CHANGING RE FINDING:** All 3 games ALREADY run a GPU Compute Culling pass (`instance_cull.fxo` / `instance_cull_plant_grow.fxo`) that puts every static world instance's exact world transform & bounding volume on the GPU, frustum-culls them, compacts visible indices into `culled_idx_buf`, and `InterlockedAdd`s `InstanceCount` in `indirect_args_buf` (`20 B` stride) for `DrawIndexedInstancedIndirect` — **but does ZERO Hi-Z occlusion culling**, even though the engine already builds a Hi-Z pyramid (`fdk::SceneRenderer::BuildHiZ` `0x1403c6ad0` / `post_hiz.fxo`) for SSR & light culling! |

All confirmed symbols are stored in `E:\Falcom Engine Slop Fix\Tracy\scripts\reversed_symbols.json` and baked into `dbghelp`-verified synthetic PDBs (`kai.pdb`: 48,869 syms, `sora_2nd`: 29,302 syms, `sora_1st`: 26,054 syms).

---

## 3. Audit of Currently Shipped `falcom_opt` Modules (Post-M14)

| Shipped Module | Status | Verified Impact Across Kai / Sora 2nd / Sora 1st |
|---|---|---|
| `addon.cpp` M18 (`use_snapshot` DevKit gate + dynamic hook gating) | **SHIPPED — BIG WIN** | Gated `renodx::utils::state::use_snapshot` to DevKit-only (eliminating 11 global `utils::state` hooks on ~25,000 D3D11 calls/f) and dynamically registered/unregistered 14 hot callback groups (~42 ReShade hooks) on `OnPresent`. **15s benchmark (Kai, 1440p native, no TAA/DLSS, All Opts ON):** **`109.0 → 125.1 FPS` (`+14.8%` FPS, `-1.18 ms` CPU mean)**, beating Everything OFF (`120.7 FPS` / `80.7` 1% low) on both avg (**`125.1 FPS`**) and 1% low (**`97.3 FPS`**, `+16.6 FPS`). **Sora 2nd (1440p native, no TAA/DLSS):** **`117.2 FPS` avg / `100.9 FPS` 1% low** (`8.53 ms` CPU / `8.15 ms` GPU). |
| `opt_d3d11_vtable_filter.hpp` (M12+M13.1+M16) | **SHIPPED — KEEP** | Hooks 28 immediate-context D3D11 methods via MinHook on first `OnDraw` (auto-unregistering its draw bootstrap hooks after frame 1 since M18). Elides **`11,336` calls/f** in Sora 2nd, **`7,580` calls/f** in Kai (`99.3%` of `UpdateSubresource` CBs identical!), **`8,270` calls/f** in Sora 1st. Uses a 512-slot flat open-addressed CB cache. *(Note: currently hooks below ReShade; moving above ReShade is the next CPU candidate pending post-M18 Tracy verification.)* |
| `opt_shadow_raster.hpp` | **SHIPPED — KEEP** | Clean zero-regression GPU win (`ps_nulled`: `220` Kai, `210` Sora 2nd, `65` Sora 1st) on `4096²` shadow passes. |
| `opt_lighting_spec.hpp` | **SHIPPED — KEEP** | Proven **`-18.5%` GPU** (`1.92 → 1.56–1.68 ms`, `dcl_temps 53 → 26`) on Kai `PS 0x430ED091`, zero visual regression. M16/M17 isolation: `PS 0x430ED091` drops `-1.51 ms` (`3.33 → 1.82 ms`) and `1% low` improves `+10–13 FPS`, while in CPU-adjacent DLSS-OFF tests the GPU starves mid-frame (moving bubble across `gbuffer_world` / `shadows` / `CS 0xF81B3709`). |
| `opt_shader_spec.hpp` (M14) | **REMOVED (M17)** | M16 unlocked it cleanly (`uncached=0`, `dyn_cb=3`, `45,051` dynamic CBs shadowed), proving Falcom compiles heavy shaders as static `.fxo` permutations: only `2` draws/f hit (`ready=2`, `temps_saved=0`, `insts_pruned=244`) while its 8 per-draw/bind hooks cost `+0.20 ms` CPU (`111.3 → 109.0 FPS`). Removed in M17; the 512-slot flat open-addressed CB cache stays in `opt_d3d11_vtable_filter.hpp`. |

---

## 4. Vetted Cross-Game Optimization Roadmap (Post-M18)

### Priority #1 (NEXT — Pending Post-M18 Tracy) — Above-ReShade `opt_d3d11_vtable_filter` + Remaining `addon64`/`dxgi.dll` CPU Hotspots
- **Target:** Even after M18 (`125.1 FPS` Kai, `117.2 FPS` Sora 2nd), both games remain CPU-limited at 1440p native without DLSS (`8.00 ms` CPU vs `7.93 ms` GPU in Kai; `8.53 ms` CPU vs `8.15 ms` GPU in Sora 2nd), and `7,580–11,336` redundant state/CB calls/frame still traverse ReShade (`dxgi.dll`) + `renodx::utils::pipeline` before `vtable_filter` elides them underneath ReShade.
- **Next step:** Capture fresh post-M18 Tracy traces (with `renodx-falcomengine-plus-tracy.pdb`) to verify exact remaining `addon64` / `dxgi.dll` / `d3d11.dll` percentages before moving `vtable_filter` above ReShade.

### Priority #2 (GPU — Naked-Eye-Clean Shader Wins)
- **Deferred Lighting (`PS 0x430ED091` `1.82 ms` Kai / `0xCA3D8596` `0.78 ms` Sora 2nd):** Investigate `NdotL <= 0` shadow-PCF skip (back-facing pixels already in 100% self-shadow) and sky early-out.
- **Shadow Stitch (`0x7EE16CCB` + `0xDB25D13E`, `0.71–0.92 ms/f` across all 3 games):** Inspect `4096²` post-shadow passes for redundant full-res work.

### Priority #3 (Closed — M16/M17) — `Map(WRITE_DISCARD)` Dynamic CB Shadowing
- **Outcome:** M16 implemented targeted `Map(WRITE_DISCARD)`/`Unmap` CB shadowing and the 512-slot flat CB cache, proving Falcom compiles heavy shaders as static `.fxo` permutations (`ready=2`, `temps_saved=0`, `insts_pruned=244`, `+0.20 ms` hook overhead). M17 removed `opt_shader_spec.hpp` and its exclusive dynamic-CB watch/`Unmap` path while keeping the flat CB cache in `opt_d3d11_vtable_filter.hpp`.

### Note on `instance_cull.fxo` (Corrected)
- Disassembling Kai's `asset/dx11/shader/instance_cull.fxo` proved Falcom **already** implements prev-frame Hi-Z occlusion culling (`t6` `hiz_texture` + `prevViewProj_g` + `viewProj_g`) inside `instance_cull.fxo`.

---

## 5. Permanently Rejected Approaches (Proven Bad by Testing / Tracy)

| Approach | Why Permanently Rejected |
|---|---|
| **Half-res / tiled shadow mask (`M4`, reverted)** | Violates zero visual regression (heavy soft-shadow noise even with IS-FAST + 32-tap Vogel + 3×3 bilateral). |
| **Immediate-context Z-prepass (`M8`/`M8.1`, removed)** | Reading `Map(WRITE_DISCARD)` WC memory caused micro-stutters; CB/dynamic-VB replay dropped opaque geometry & lighting; per-draw RTV swaps doubled G-buffer cost. |
| **Virtual RT Aliasing (`opt_rt_alias`, removed M13)** | `100%` of aliases (`25,194/25,194` Sora 1st, `2,534/2,534` Sora 2nd) were materialized anyway (`0` dead copies elided) while SRV format/sRGB mismatches darkened shading in Kai & Sora 2nd. |
| **G-Buffer Early-Z `discard` stripping (`opt_gbuffer`, removed M13)** | Violated zero visual regression (caused hair/mesh pop-in at close camera in Kai by breaking near-camera fade dither). |
| **Hardware Texture Copies (`opt_hardware_copies`, removed M13)** | Caused slowdowns in Sora 1st & Sora 2nd (`CopyResource` on compressed `D32F`/`RGBA16F` RTs forces NVIDIA DCC/Hi-Z decompression + pipeline flushes + per-blit CPU COM queries). |
| **Shadow Static-Cascade Cache (`opt_shadow_cache`, removed M13)** | Caused slowdowns in Sora 2nd even at `88%` hit rate (`CopySubresourceRegion` on `4096²` `D32F` copies `128 MB/cascade` + destroys Hi-Z + CPU FNV-1a hashing on `2,275` CB updates/f). |
| **Redundant Clear Dedup (`opt_state_cache`, removed M14)** | `0` redundant clears skipped across all 3 games (`total: redundant_clears_skipped=0`). |
| **D3D11 CB Ring (`Map(NO_OVERWRITE)` + `*SSetConstantBuffers1`) to replace `UpdateSubresource`** | D3D11 forbids drawing while mapped -> requires `Map`/`Unmap` around every draw, causing a net CPU regression vs. `vtable_filter` `memcmp` elision (`68–99%` elided!). |
| **Generic DXBC peephole / dead-UAV-store stripper** | `nvgpucomp64.dll` already runs full SSA DCE/CSE in SASS; stripping UAV stores without global liveness risks missing foliage/geometry. |
| **Async `Map(READ)` staging deferral** | Tracy proved `Map(READ)` is `0.000 ms/f` across all 3 games. |
