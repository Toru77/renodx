# Fate/EXTRA Record performance optimizations

This addon targets Fate/EXTRA Record (Unreal Engine 4.27.2, D3D12). The frame is CPU-bound. The GPU is busy for about 6.4 ms per frame, while the render thread and the RHI work together determine the frame time.

The main threads and work queues are:

- **Game thread**: runs game logic and ticks the engine. In the baseline trace it ran for 11.4 ms per frame and waited 7.8 ms in `FFrameEndSync` at the end of the frame.
- **Render thread**: builds the scene and records render work. It also queues object transform updates and waits for RHI fences and asynchronous jobs. In the baseline trace it was the critical path: 15.03 ms running plus 4.31 ms waiting. It can run a frame ahead of the RHI thread.
- **RHI thread**: translates submitted work and executes D3D12 command lists. Present also runs on this thread. It was busy for 97% of the render-thread stalls in the first trace.
- **Command translation workers**: parallel task workers that translate command lists for the RHI thread. The RHI thread waits for them. In a later trace they spent about 25 ms per frame in total, about 7 ms of it acquiring shared locks.

Because the render thread can run ahead, removing work from the render thread does not shorten a frame unless the render thread was the slowest part. It often just spends longer waiting for the RHI thread or for an asynchronous job. Work removed from one wait can also reappear in another: after the render target wait and the render thread stop were reduced, the RHI chain and the command translation workers became the limit, and buffer view updates on the RHI thread set the frame time. Read every change below together with the thread it helps.

With all optimizations on, the game thread is the limit in many frames when standing near the NPCs. Further savings there have to come from the game thread.

All RVAs in this document are offsets from the base of the current game executable and apply only to that executable. Code finds functions by byte pattern, not by RVA. RVAs are given for reference. Where an RVA was not recorded, the section says so.

## Shared rules

- **Game optimizations** each have one toggle in the `Performance` settings section in Tracy builds (`FATE_EXTRA_TRACY`). Each is on by default and hidden when its hooks are not installed. In other builds the section is hidden and every optimization is always on. Turning one off restores the original behaviour live: the original function runs through the detour trampoline, or the original engine setting value is restored. The exception is Large Upload Pool: it only affects pools created later, and it needs a game restart for the full effect.
- **Addon optimizations** have no toggle. They remove work done by this addon itself and stay on.
- **Targets**: game functions are located by unique byte patterns in the main module's `.text` section. Call targets and data addresses are read from the instructions (`ResolveCall`, `ResolveRelative`), never compared with fixed addresses or distances. Before a feature is installed, `ByteCheck` lists prove every structure field offset it uses from the game's own instructions. A mismatch logs one warning, installs nothing for that optimization, and the game runs unmodified. If detour installation throws, an error is logged and the hooks are cleared. These changes have partial fallbacks: the render target tidy-up wait, the cached light spheres, Parallel Material Updates, material result reuse, Split Subtitle Work, waiting for camera cuts, text rebuild deferral, folder package loading, Keep Render Textures, keeping one empty upload block, Hold Memory Cleanup In Cutscenes, Rebuild Only Changed Lighting, Add Lighting Part First and automatic upsampling. When a sub-part's check fails, one warning is logged and only that sub-part is left out; the main part still installs.
- **Scan time**: the pattern search uses SSE2. A full scan of the release build takes about 2.2 to 2.7 s in the test program on a busy Ryzen 7 5700X (about 38 s in the same program on a busy PC before the SSE2 search). In the game the addon is loaded three times per start; each load scanned for about 9.4 to 9.9 s before this change (`ReShade.log`). The new value in the game is not measured yet.
- **Lifetime**: the scan runs once per process. Detour hooks are installed at `init_device` and removed at `destroy_device`. ReShade event handlers are registered at addon attach and unregistered at detach. Targets are kept across device recreation.
- **Scope**: only files in `src/games/fate-extra/` are changed. Shared `src/utils` and `src/mods` code is not changed. The separate `renodx-ue-extended` addon is not changed, hooked or patched, and its behaviour must stay the same.
- **Measurement**: profiling plots, zones, messages and frame pictures exist only in builds with `FATE_EXTRA_TRACY` defined. Release builds contain none of them. The Tracy build also records script functions, component and actor updates, the game tick, the camera, map parts and map switches, lighting rebuilds, render scene and distance field updates, parallel material value evaluation, GPU passes and per-frame draw, dispatch and copy counts, the capture environment and settings changes, a 480x272 SDR picture of each presented frame 8 frames later, memory cleanup phases, reasons, hold and process memory, cutscene start and end, character file lists at begin play and at the request, character steps and floor corrections, and value changes and skips made by the event scripts. Names, counts, positions, paths and pictures only; no game behaviour change.
- **Logs**: logs report failures only, except the shader rule lines under Game updates and the one outline fade limit line on the first use of the fade in the process. In Tracy builds, normal-operation lines for slow loading, early loaded files and textures, and the early-load limits are kept.

## Game updates

After an update:

- A function whose bytes are unchanged and only moved is found again by its pattern and resolved references.
- A changed function or structure field turns that feature, or only the affected sub-part, off with one log line. The addon never guesses or reads a new offset from the changed code: field offsets stay constants and are only checked.
- No real game update was tested. The proof is the test program on the current exe, on an artificial exe with all code and data moved, and with each proven byte changed one at a time.

Proof tools in `E:\Falcom Engine Slop Fix\Tracy\update-check\`:

- `scan_test.cpp` includes the real addon headers. It maps an exe file into memory as data, sets its PEB image base so the addon's module queries see the mapping, and calls each feature's real `OnInitDevice` with a fake D3D12 device. It never runs game code. Per feature it records installed or available flags, log lines, patched RVAs in the mapped `.text` compared with a clean copy, and state pointers that point into the mapping. `--only`, `--patch rva:hexbytes`, `--live-data` and `--self-test` select features, patch mapped bytes, use live cvar data, or run helper and random differential tests of `FindUniquePattern` only.
- `make_shifted_exe.py <exe> <out> <map>` writes a copy in which functions and data sections moved by different amounts, with all call, jump and rip references, base relocations, `.pdata` and image-relative values corrected. `<map>` gives old RVA to new RVA. The file is only for scanning and is never started.
- `compare.py <baseline.json> <new.json> [<map>]` compares two scan results. With a map it translates RVAs and requires every feature to match; it merges patched places within 16 bytes of each other into one. Exit code 0 only if all match.
- `check_change.sh <work name> <header.hpp>...` builds the scan test from the last commit plus the named working files, runs it on the current exe and on `shifted.exe` when present, and compares with the baselines using `compare.py`.
- `refresh.sh [--force]` (shared build code in `scan_common.sh`) rebuilds both scan test programs from the committed code and regenerates the two live baselines; run it after a change to the addon's patterns or checks, otherwise `check_update.cmd` tests the old addon. It changes nothing if a build fails, a scan fails or an old installed feature is off, unless `--force` is given.
- `mutate_test.py` takes every `proof` and `covered` entry of the audit files, changes one operand of the game instruction with Capstone, runs `scan_test` with `--patch` on the current exe and checks that a feature of that entry turns off with a reason in the log, with no crash and no silent off in the other features run. It stops with an error before the patched runs if a needed feature is already off without a patch.
- `check_update.cmd [exe]` runs `check_update.py`. It uses `scan_test_release.exe --live-data` on the given exe, or the installed game by default, compares with `baseline_live_release.json` and prints 54 lines: one per release optimization plus seven separate menu settings that live in another feature's header. Each line says `works`, `works, code moved`, `works, but one part is off: <reason>`, or `OFF: <reason>`. It also prints a summary and whether TimeDateStamp and SizeOfImage are the known build. Exit code 0 when no optimization or part is `OFF` (a `works, but one part is off` line still returns 0), 1 when any line is `OFF`, 2 on input or scan errors.
- Last result (2026-12-23): 47 release / 56 Tracy features match on the current exe and on the shifted exe; in the 2026-12-22 run, 559 of 559 changed positions turned the right feature off in both builds.
- The male arm blend in Smooth Character Movement (`arm_blend.hpp`) adds one exe pattern (the blend space pose function) and one detour. The rest of Smooth Character Movement, Left Stick Dead Zone and Right Stick Dead Zone add no exe pattern and no scan-test feature; they read the game's reflection data through `game_objects` and run on the game thread in the engine tick hook.

Still not covered:

- `texture_unpacking.hpp`: the flag bit `0x200` has no proof. It only selects which texture blocks run on one core.
- Meaning changes that keep the same instructions cannot be detected.

### Shader recognition rules

The six shaders the addon uses are recognised by what they compute when a game update changes their CRC32 hash. `src/games/fate-extra/shader_rules.hpp` owns the six hashes (`UPSCALING_HASHES`, `FINAL_ENCODE_HASH`, `DEPTH_HASH`, `PORTRAIT_NORMAL_HASH`, `PORTRAIT_EFFECT_HASH`) and registers an `OnCreatePipeline` callback before `mods::shader::Use` at attach and removes it at detach. On D3D12 it looks at every pixel and compute shader subobject with code. `FindCandidate` first compares the shader stage, inputs, outputs and resources without walking the instructions; anything it rejects is skipped without hashing. Only for a candidate does it compute the CRC32. A known hash takes the existing path and is remembered as seen. An unknown hash is looked up in a result map; the first time only, the full `Check` runs and the result is acted on under one exclusive lock. This covers about 25 shaders per game.

- Hook rules (`upscaling`, `frame generation`): the calculation must be similar enough (0.85 for upscaling, 0.60 for frame generation). Only upscaling also checks that every constant buffer value and role the addon reads sits at the same place; frame generation has no relied buffer values (the addon reads none). A match registers a draw callback for the new hash. Upscaling allows every match because the game has two versions. Frame generation runs its callback only while exactly one unknown shader matched and the known frame generation shader was not seen; a second match turns it off with one extra log line. A `DATA_MOVED` result (upscaling) logs that its data moved and upscaling is not used.
- Replace rules (`depth`, `portrait normal`, `portrait effect`): the whole calculation, all numbers and all data places must be equal. A depth match writes our code into the pipeline's shader description for every pipeline with that hash (never through `AddShaderReplacement`, which frees memory owned by the game). A portrait match is remembered, and `portraits.hpp` turns the matched hash into the known portrait constant after its cheap blend and format rejects, before it takes its own lock. A `CALCULATION_CHANGED` result logs that the calculation changed and that part is not used. A real change to the depth or portrait shaders turns that part off until our version is updated.
- Limits: the upscaling camera rows in `cb1` 20-22, 32-35, 40-43 and 71 are not read by the shader and are only checked indirectly. No real game update has been tested.
- Log lines (one per shader hash; `DIFFERENT` logs nothing): `fate-extra shader rules: <feature> shader changed; found it as 0x........`; `fate-extra shader rules: shader 0x........ is close to the <feature> shader but its data moved; not used.`; `fate-extra shader rules: shader 0x........ is close to the <feature> shader but its calculation changed; not used.` On `destroy_device`, only for the D3D12 device that created pipelines, one line names which of upscaling, frame generation and depth were never seen and ends with `(normal if no scene was loaded)`; there is no line if all three were seen. Other devices, such as a short-lived test device, are ignored.
- Test switch: build with `FATE_EXTRA_TEST_CHANGED_HASHES` defined (for example `CL=/DFATE_EXTRA_TEST_CHANGED_HASHES`) so every known hash is XORed with `0x5A5A5A5A`. The game's real shaders then look like changed shaders to the whole addon: the rules find them, the draw callbacks, depth replacement and portrait constant mapping are exercised through the new path.
- Tools: `E:\Falcom Engine Slop Fix\Shaders\rules\` contains `sem.py`, `rules.py`, `variants.py`, `dump.py`, `mut.py`, `held.py` and `pos.py`, plus the C++ rule test program and runner script added with the rules.
- **Test numbers (final `recognize.hpp`):** the 21,610-shader dump has 0 differences and 6 matches; the 6,269 changed shader copies have 0 differences; the ASan damage test has 6 references in parallel, 20,000 random word changes each plus 421-3,343 truncations each, with no sanitizer report; the falsifier gives 2, 108, 3,061 and 37 changed cases for roles, places, whole and similarity. Timing on the dump: `FindCandidate` 471.106 ns/shader (10.1806 ms, 25 candidates), slowest `Check` 0.822125 ms (0x12301DF1), full addon path 15.0766 ms.

Saved lists and steps after an update:

- The learned texture list (`renodx-fate-extra-textures.txt`) is tied to the exe build: its header stores TimeDateStamp and SizeOfImage. A list from another build, or the old `v1` file, is dropped and learned again. This happens once after this change.
- A learned package in `renodx-fate-extra-files.txt` that no longer exists (the package is not found while the loader reports 0 packages in flight) is given up after 30 idle ticks and its line is removed from the saved list.
- After a game update, run `check_update.cmd` and then look for `unavailable` lines in `ReShade.log`.

## Summary

| Optimization | Game or addon | Thread it helps | Toggle label and config key | Applies live | File |
| --- | --- | --- | --- | --- | --- |
| Fast Bone Upload | Game | Render thread | Fast Bone Upload, `FastBoneUpload` | Yes | `bone_upload.hpp` |
| Skip Render Target Wait | Game | Render thread | Skip Render Target Wait, `SkipRenderTargetWait` | Yes | `render_target_wait.hpp` |
| Fast Light Interactions | Game | Task pool (light job) and render thread wait | Fast Light Interactions, `FastLightInteractions` | Yes | `light_interactions.hpp` |
| Fast Material Updates | Game | Render thread and worker threads | Fast Material Updates, `FastMaterialUpdates` | Yes | `material_updates.hpp` |
| Parallel Material Updates | Game | Render thread and task threads (material values evaluated on worker threads) | Parallel Material Updates, `ParallelMaterialUpdates` | Yes | `material_updates.hpp` |
| Fast Material Copies | Game | Game thread | Fast Material Copies, `FastMaterialCopies` | Yes | `material_copies.hpp` |
| Fast Buffer Updates | Game | RHI thread | Fast Buffer Updates, `FastBufferUpdates` | Yes | `buffer_updates.hpp` |
| Skip Unchanged Objects | Game | Render thread | Skip Unchanged Objects, `SkipUnchangedObjects` | Yes | `object_updates.hpp` |
| Reuse Feedback Buffer | Game | Render thread | Reuse Feedback Buffer, `ReuseFeedbackBuffer` | Yes | `feedback_buffer.hpp` |
| Skip Render Thread Stop | Game | Render thread (wait for RHI) | Skip Render Thread Stop, `SkipRenderThreadStop` | Yes | `render_thread_stop.hpp` |
| Large Upload Pool | Game | RHI thread (through buffer view updates; keeps one empty block) | Large Upload Pool, `LargeUploadPool` | Pool size: new pools only; kept empty block: live | `upload_pool.hpp` |
| Skip Hidden Skeletons | Game | Render thread and RHI thread (fewer buffer view updates) | Skip Hidden Skeletons, `SkipHiddenSkeletons` | Yes | `skeleton_updates.hpp` |
| Keep Scene Texture Size | Game | Render thread and RHI thread (no scene texture recreation) | Keep Scene Texture Size, `KeepSceneTextureSize` | Yes | `scene_texture_size.hpp` |
| Keep Atlas Room | Game | Render thread (no distance field atlas rebuild) | Keep Atlas Room, `KeepAtlasRoom` | Yes; a larger atlas stays until it is rebuilt | `distance_field_atlas.hpp` |
| Size Object List Once | Game | Render thread (no repeated growth of the distance field object list) | Size Object List Once, `SizeObjectListOnce` | Yes; capacity only grows | `distance_field_objects.hpp` |
| Pool Lighting Textures | Game | Render thread | Pool Lighting Textures, `PoolLightingTextures` | Yes; textures created later | `lighting_textures.hpp` |
| Split Object Setup | Game | Render thread and task threads | Split Object Setup, `SplitObjectSetup` | Yes | `split_object_setup.hpp` |
| Spread Battle Loading | Game | Game thread and render thread (spreads heavy battle start and area load steps over frames) | Spread Battle Loading, `SpreadBattleLoading` | Yes | `spread_loading.hpp` |
| Add Lighting Part First | Game | Game thread and render thread (moves the lighting map part to the end of the engine's part list before the update, so it is added before the other parts and they are not built twice) | Add Lighting Part First, `AddLightingPartFirst` | Yes | `lighting_part_first.hpp` |
| Delay Battle Start | Game | Game thread (defers the 8.6 ms battle-start callback by one frame) | Delay Battle Start, `DelayBattleStart` | Yes | `delay_battle_start.hpp` |
| Batch Lighting Updates | Game | Game thread and render thread (holds every lighting rebuild until the end of the frame, merges repeats of the same world, and batches object updates) | Batch Lighting Updates, `BatchLightingUpdates` | Yes | `lighting_updates.hpp` |
| Rebuild Only Changed Lighting | Game | Game thread and render thread (keeps unchanged objects in place during a batched rebuild, and drops a rebuild when the lighting state equals the last one) | Rebuild Only Changed Lighting, `RebuildOnlyChangedLighting` | Yes | `lighting_updates.hpp` |
| Remove Hidden Objects Early | Game | Game thread and render thread (plain game-thread loop, no ParallelFor; takes hidden map objects out of the scene right after the switch instead of at the end of the tick) | Remove Hidden Objects Early, `RemoveHiddenObjectsEarly` | Yes | `hidden_objects.hpp` |
| Spread Memory Cleanup | Game | Game thread | Spread Memory Cleanup, `SpreadMemoryCleanup` | Yes | `memory_cleanup.hpp` |
| Hold Memory Cleanup In Cutscenes | Game | Game thread | Hold Memory Cleanup In Cutscenes, `HoldMemoryCleanup` | Yes | `memory_cleanup.hpp` |
| Slow Event Scripts In Cutscenes | Game | Game thread | Slow Event Scripts In Cutscenes, `SlowEventScripts` | Yes | `event_scripts.hpp` |
| Restore Field Objects One By One | Game | Game thread | Restore Field Objects One By One, `RestoreFieldObjectsOneByOne` | Yes | `field_objects.hpp` |
| Create Textures Early | Game | Render thread | Create Textures Early, `CreateTexturesEarly` | Yes | `early_textures.hpp` |
| Create Light Textures Early | Game | Render thread | Create Light Textures Early, `CreateLightTexturesEarly` | Yes | `early_light_textures.hpp` |
| Limit Texture Loading | Game | Game thread and render thread (less texture unpacking per frame) | None | Always on | `texture_loading.hpp` |
| Engine Settings | Game | Game thread, render thread and worker threads (engine console variables taken from Ultra+) | Loading Settings `LoadingSettings`, Texture Streaming Settings `TextureStreamingSettings`, Memory Cleanup Settings `MemoryCleanupSettings`, Shader Precompile Settings `ShaderPrecompileSettings`, File Reading Settings `FileReadingSettings`, CPU And GPU Settings `CpuGpuSettings`, Motion Blur Settings `MotionBlurSettings`, Sky Settings `SkySettings`, Scene Color Settings `SceneColorSettings` (Tracy only; Release always on) | Yes | `engine_settings.hpp` |
| Keep Render Textures | Game | Render thread | Keep Render Textures, `KeepRenderTextures` | Yes | `render_texture_pool.hpp` |
| Keep Upload Memory | Game | Render thread and task threads (fewer upload page allocations under the allocator lock) | Keep Upload Memory, `KeepUploadMemory` | Yes | `upload_pages.hpp` |
| Load Files Early | Game | Game thread | Load Files Early, `LoadFilesEarly` | Yes | `early_files.hpp` |
| Build Menus Early | Game | Game thread | Build Menus Early, `BuildMenusEarly` | Yes | `early_menus.hpp` |
| Check Reflections First | Game | Render thread | Check Reflections First, `CheckReflectionsFirst` | Yes | `check_reflections.hpp` |
| Keep Screen Textures | Game | Render thread | Keep Screen Textures, `KeepScreenTextures` | Yes | `keep_screen_textures.hpp` |
| Skip Hidden Reflection Objects | Game | Render thread | Skip Hidden Reflection Objects, `SkipHiddenReflections` | Yes | `skip_hidden_reflections.hpp` |
| Skip Hidden Shadows | Game | Render thread | Skip Hidden Shadows, `SkipHiddenShadows` | Yes | `skip_hidden_shadows.hpp` |
| Create Character Shadows When Needed | Game | Render thread | Create Character Shadows When Needed, `CreateCharacterShadowsWhenNeeded` | Yes | `character_shadows.hpp` |
| Reuse Overlap Results | Game | Game thread | Reuse Overlap Results, `ReuseOverlapResults` | Yes | `overlap_cache.hpp` |
| Size Scene Textures Early | Game | Render thread | Size Scene Textures Early, `SizeSceneTexturesEarly` | Yes | `scene_texture_early.hpp` |
| Build Only Last Text | Game | Game thread | Build Only Last Text, `BuildOnlyLastText` | Yes | `last_text_only.hpp` |
| Prepare Fonts Once | Game | Game thread (main thread) | Prepare Fonts Once, `PrepareFontsOnce` | Yes | `font_setup.hpp` |
| Unpack Textures On One Core | Game | Game thread and task pool (texture block unpacking) | Unpack Textures On One Core, `UnpackTexturesOnOneCore` | Yes | `texture_unpacking.hpp` |
| Update Visible Characters First | Game | Game thread | Update Visible Characters First, `UpdateVisibleCharactersFirst` | Yes | `visible_characters.hpp` |
| Reuse Subtitle Letters | Game | Game thread | Reuse Subtitle Letters, `ReuseSubtitleLetters` | Yes | `letter_reuse.hpp` |
| Skip Unchanged Animation Values | Game | Game thread | Skip Unchanged Animation Values, `SkipUnchangedAnimationValues` | Yes | `animation_values.hpp` |
| Split Subtitle Work | Game | Game thread (spreads a subtitle line's cost over two frames) | Split Subtitle Work, `SplitSubtitleWork` | Yes | `last_text_only.hpp` |
| Local descriptor tracking | Addon | Command translation workers | None | Always on | `descriptor_tracking.hpp` |
| Per-thread descriptor heap cache | Addon | Command translation workers | None | Always on | `descriptor_tracking.hpp` |
| Keep buffer views out of resource view tracking | Addon | RHI thread | None | Always on | `resource_tracking.hpp` |
| No Streamline frame generation work while off | Addon | RHI thread (Present) and Streamline worker thread | None | Always on; startup setting decides | `streamline.hpp` |
| No vertex and index buffer tracking | Addon | Command translation workers | None | Always on | `addon.cpp` |

## Stutter results

Trace names changed on 2026-12-20: new fate2 = old fate20, fate3 = old fate21, fate4 = old fate30; old fate2-19 and 22-29 are deleted. fate5 is the first school hallway capture. This document uses the old numbers for everything before fate5.

Baseline is the first capture of these moments (fate22), with the earlier render and RHI optimizations already active, so it is not the unmodified game. Latest is fate30. Times are the longest frame of each moment.

| Moment | Baseline (fate22) | Latest (fate30) | Change | Extra time over a normal frame |
| --- | --- | --- | --- | --- |
| Tutorial pop-up | 39.5 ms (45.1 ms in fate23) | 12.4 ms | -69% | 22.8 -> 6.0 ms (-74%) |
| Battle scene load | 98.4 ms | 33.0 ms, next 22.6 and 17.5 ms | -66% | 81.7 -> 26.6 ms (-67%) |
| Battle menus built | 52.5 ms (52.9 ms in fate23) | 11.4 ms | -78% | 35.8 -> 5.0 ms (-86%) |

- Fate22 to fate25 ran with the game's 60 FPS limit, fate26 to fate30 without a limit. The limit adds waiting time to a slow frame, so the plain change is partly caused by the test setup. The last column subtracts a normal frame (16.7 ms with the limit, 6.34 ms without) and is the fairer comparison, but it is still an estimate.
- Captures without a limit, fate26 to fate30: pop-up 17.5, 11.9, 15.2, 10.5 and 12.4 ms; battle menus 9.7, 9.2, 8.9, 6.9 and 11.4 ms; battle scene load 73.3, 45.7, 44.3, 36.7 and 33.0 ms.
- The battle scene load is spread over several frames. Only these three frames of fate30 are above 16.67 ms (3 of 2309).
- Create Textures Early had no textures ready in fate30, because that was its learning battle. Its effect is not included.
- One run per capture; the release build after fate30 was not captured.

School hallway, turning at one spot: baseline fate5, latest fate6. First stutter 76.8 -> 15.2 ms (longest frame), repeated stutters 25-38 -> 10-13 ms. Both captures ran without a frame limit and with call stack recording on.

All toggled game optimizations off (fate12) versus all on (fate13), one run each, same route, addon optimizations active in both, about 5 % estimated Tracy overhead removed: average 100.6 -> 128.4 fps (9.94 -> 7.79 ms); 1 % low 30.5 -> 60.8 fps; worst frame 54.7 -> 21.1 ms; frames over 16.67 ms 80 of 1310 -> 5 of 1672; over 20 ms 34 -> 1; over 33.3 ms 5 -> 0.

Church cutscene, same scene in fate51, fate52 and fate53 (fate53 captured 2026-12-22), one run each, Tracy overhead included. Visible scene windows: fate51 2.87-20.86 s, fate52 2.45-27.40 s, fate53 2.19-20.40 s. Shots were shown for different lengths, so averages are not an exact like-for-like comparison. Fate52 added Skip Unchanged Animation Values; fate53 added the repaired Split Subtitle Work, Hold Memory Cleanup In Cutscenes and Slow Event Scripts In Cutscenes. About 0.4 ms of the 0.6 ms average gain from fate52 to fate53 is measured script time; the rest cannot be assigned. All 6 frames over 25 ms in fate53 are at camera cuts and the extra time is on the render thread; its cause is not fully traced. 7 of the 29 slow frames (8.0-8.2 s, 17-20 ms) were a slowdown of all game threads at once while Tracy's own symbol thread used a full core, not extra game work.

| Church cutscene, visible scene | fate51 | fate52 | fate53 |
| --- | --- | --- | --- |
| Screen frames | 1429 | 2001 | 1533 |
| Average | 12.58 ms | 12.46 ms | 11.87 ms |
| 95th percentile | 15.80 ms | 15.00 ms | 14.70 ms |
| 99th percentile | 18.72 ms | 17.50 ms | 18.87 ms |
| Longest | 42.8 ms | 39.8 ms | 36.4 ms |
| Over 16.67 ms | 43 (3.0 %) | 37 (1.8 %) | 29 (1.9 %) |
| Over 20 ms | 13 | 9 | 11 |
| Over 25 ms | 6 | 5 | 6 |

## Game optimizations

### Fast Bone Upload

**What the game does**

Skeletal meshes upload transformed bone matrices to a GPU upload buffer for skinning. The skin vertex factory's `UpdateBoneData` calls the ISPC-compiled `UpdateBoneData_CopyBones` (ISPC is an ahead-of-time SIMD compiler; the game has several SIMD variants behind one dispatcher). For each bone it reads a 4x4 float matrix `reference_to_local + 16 * bone_map[i]`, transposes it to three rows of 4 floats, 12 floats per bone, and writes them to `bones + 12 * i`. It ends each bone with masked stores (`vmaskmovps`) into write-combined upload memory. Write-combined memory is CPU-writable GPU upload memory where full, ordered stores combine efficiently and partial or masked stores are slow.

The copy cost 3.43 ms per frame in the baseline trace. About 22,000 bones are uploaded per frame in 570 to 850 upload pieces. Running the game's own copy code in a benchmark took 117 ns per bone on write-combined memory.

**What we do**

`bone_upload.hpp` hooks the dispatcher `UpdateBoneData_CopyBones`, so every SIMD target is replaced. For each bone up to `count`, the hook loads the four matrix rows with `_mm_loadu_ps`, transposes with `_MM_TRANSPOSE4_PS`, and writes the first three rows with three `_mm_storeu_ps` calls in ascending address order. It uses no masked stores and never reads the destination. For `count <= 0` it writes nothing.

The dispatcher is resolved from the call at `UpdateBoneData + 0x11`, and the copy function is resolved from the call at dispatcher `+0x8C`. Before installation, `ByteCheck` lists prove the dispatcher prologue and the copy function's instructions and fields (bone map lookup, matrix stride, row load and store offsets). A mismatch logs one warning and turns Fast Bone Upload off.

**Why it is safe**

The writes cover the same 12 floats per bone as the original, in the same order and with the same values. The output is byte-identical, as verified by the benchmark. Unaligned loads are used, the destination is never read, and the bone order is unchanged. The only difference is the store instruction sequence.

**When it steps aside**

- The option is off: the original dispatcher runs through the trampoline.
- The device is not D3D12: nothing is installed and the setting stays hidden.
- The call-site pattern, resolved call targets, dispatcher bytes or copy function field checks fail: one warning, no hook, the game runs the original function.
- Detour installation throws: one error, the hook state is cleared.

**Measured effect**

- The original copy cost 3.43 ms per frame.
- The game's own code benchmark ran at 117 ns per bone with masked stores on write-combined memory and 1.8 ns per bone with plain SSE stores, with byte-identical output.
- The standalone frame-time change in the game is not measured separately.

**Code**

- File: `src/games/fate-extra/bone_upload.hpp`
- Main functions: `HookCopyBones`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: `0x4FD870` (`UpdateBoneData_CopyBones` dispatcher; resolved from its caller `UpdateBoneData` at `0x3651F50`)

### Skip Render Target Wait

**What the game does**

The engine's render target pool reuses render targets. `TransitionTargetsWritable(pool, command_list)` first calls `WaitForTransitionFence(pool)`, which blocks the render thread until the RHI thread has passed the previous fence, and then releases the targets in the pool's deferred delete array. The wait exists only so those targets outlive the GPU transitions that still name them. The pool stores its target array at offsets `+0x30` (data pointer), `+0x38` (count), `+0x3C` (capacity), and its `FGraphEvent` fence pointer at `+0x58`. A fence is complete when bit 26 of the 64-bit value at `fence + 8` is set; the game's own test uses that bit.

The render thread also waits once per frame in the pool tidy-up, `TickPoolElements`, through a call to `WaitForTransitionFence`. That wait only exists so the deferred targets can be released; nothing later in the tidy-up needs them released.

The render thread waited 2.92 ms per frame in `TransitionTargetsWritable` in the second baseline trace. A later baseline showed 1.0 ms per frame left in the tidy-up wait after the transition wait was gone.

**What we do**

The option keeps the same release guarantee but delays the release instead of blocking. It uses a ring of 32 pending slot pools. Each slot is a zeroed, 16-byte-aligned stand-in with the pool fields above. The stand-in keeps its target array allocation across swaps, so nothing leaks per frame. All of this runs on the render thread only; there are no locks around game calls.

In the `TransitionTargetsWritable` hook:

1. Release pending slots oldest first while their fence is complete. Release means calling the original `WaitForTransitionFence` on the stand-in, which waits if needed, drops the fence reference, and releases the targets. Stop at the first incomplete fence.
2. If the option is on, the pool has a non-null incomplete fence, and a slot is free, move the fence into the slot, clear the pool fence, and swap the pool's target array fields with the slot's empty array. Mark that the next original call is deferring.
3. Call the original `TransitionTargetsWritable`. Its internal `WaitForTransitionFence` call goes through our hook. While deferring, the hook skips draining the pending ring and runs only the original on the pool, which now has no fence and no targets, so it returns without blocking. Without deferring, the hook drains all pending slots and waits as before.
4. Clear the deferring flag. If the pool's fence is null afterwards and slots are still pending, wait on all pending slots immediately; later frees would otherwise have no fence protecting them.

In the `WaitForTransitionFence` hook, first check the tidy-up call site. If the option is on, the return address equals the recorded tidy-up call return address, the pool fence is non-null and incomplete, and the ring has a free slot, return without waiting. This leaves both the fence and the targets in the pool; the next `TransitionTargetsWritable` moves both into a slot as usual. Otherwise, if not deferring, the hook drains all pending slots oldest first and clears the ring, then calls the original on the pool.

The tidy-up wait skip is part of the same option. An earlier version used four slots. It was measured as exactly 4.00 skipped waits per frame followed by a full blocking drain of 3.48 ms per frame because the game needs at least five deferrals per frame; the ring was raised to 32.

**Why it is safe**

- Targets are only released through the game's own wait function, after the fence that protects the transitions naming them is complete.
- If the ring is full, or if the original path leaves a null pool fence with pending slots, the hook falls back to the original blocking wait. Other callers of `WaitForTransitionFence`, such as pool shutdown and release, see the hook drain all pending slots before running the original.
- The tidy-up skip leaves the fence and targets in place instead of freeing them early. Elements freed directly by the tidy-up release their textures through the game's pending delete list, which keeps them for more than three further flushes, so in-flight transitions remain valid. If the tidy-up call site or its resolved call target does not match, one warning is logged and the two main hooks still install with tidy-up waiting unchanged.
- Before installation, `ByteCheck` lists prove the pool fields read in `WaitForTransitionFence`, the fence field in `TransitionTargetsWritable`, the event reference count and complete-bit test in the function called at `WaitForTransitionFence + 0x1D`, and that the calls at `TransitionTargetsWritable + 0x2D` and the tidy-up call site resolve to `WaitForTransitionFence`.
- On `destroy_device`, the hooks are removed and the ring is reset. The pool's own shutdown has already drained through the hook. No game targets are touched after removal.
- The fence test is the game's own bit test, read with an atomic acquire load.

**When it steps aside**

- Option off: pending slots from before the toggle are still drained, no new deferral happens, and the original functions run.
- The pool fence is null or already complete: the original path runs without deferral.
- The ring is full: the original path runs and waits.
- The pool or wait pattern is missing, or a field or call check fails: one warning, no hooks, original behaviour.
- The tidy-up pattern is missing or its resolved call target is not `WaitForTransitionFence`: one warning, the two main hooks still install, and tidy-up waits are not skipped.
- A non-D3D12 device or a failed detour install: nothing is installed.

**Measured effect**

- Baseline render-thread wait in `TransitionTargetsWritable`: 2.92 ms per frame.
- With four slots: 4.00 skipped waits per frame, followed by a full blocking drain of 3.48 ms per frame. The ring size was raised to 32.
- A later baseline with the earlier optimizations on still showed a 1.0 ms per frame wait in the tidy-up (`TickPoolElements`), which led to the tidy-up wait skip. The final effect of the tidy-up skip is not measured separately.
- After the tidy-up wait was removed, a wait of about 2.1 to 2.3 ms appeared in the engine's one-frame-ahead limiter at the end of viewport drawing. This shows the RHI chain had become the limit, as the introduction describes.
- Combined with Fast Light Interactions: in one capture at the same spot, the typical frame was 15.2 ms with both on and 18.6 ms with both off. This is their combined effect.

**Code**

- File: `src/games/fate-extra/render_target_wait.hpp`
- Main functions: `HookTransitionTargetsWritable`, `HookWaitForTransitionFence`, `IsFenceComplete`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x2EA5BA0` (`TransitionTargetsWritable`), `0x2EA6620` (`WaitForTransitionFence`), tidy-up call at `0x2EA5841` inside `TickPoolElements` at `0x2EA57F0`
- Setting: label `Skip Render Target Wait`, key `SkipRenderTargetWait`

### Fast Light Interactions

**What the game does**

For moved objects, the game's asynchronous light interaction job finds the lights that affect each object. It recursively walks the light octree (a tree that splits space into eight children per node). For every light in a visited node, the original calls the virtual `GetBoundingSphere` on the light's proxy, builds a 4-float vector with 4-byte stores followed by 16-byte loads, tests the sphere against the object's box with SIMD, and calls a per-light callback when the light overlaps. The store-then-load pattern stalls on every light; it accounted for 43% of the original walk's samples. The walk runs on pool threads or inline on the render thread, and the render thread waits for the job.

Baseline traces showed render-thread waits of 1.95 ms, 1.93 ms and later 1.56 ms for the job. The last baseline spent about 1.04 ms of the job re-reading every light's bounding sphere for each of about 300 moved objects.

**What we do**

`light_interactions.hpp` replaces the recursive walk with one `FastWalk` function. It keeps the original arithmetic, comparison predicates (including NaN behaviour), operand order, callback order, and the piecewise load of the sphere exactly. It loads the box center and extent once, builds each sphere center and radius directly in XMM registers with `_mm_load_ss`, `_mm_unpacklo_ps`, `_mm_movelh_ps` and `_mm_shuffle_ps`, tests four lanes with `_mm_cmplt_ps` and `_mm_movemask_ps`, and visits child nodes in the same order. The per-light callback is not hooked; its address is found by pattern and called directly.

The later part adds cached bounding spheres for one job. The job function is hooked with a thread-local raw pointer to a local cache on the hook stack. The cache holds, per octree node, the live elements pointer, element count, and an offset into one vector of cached `{center, radius}` spheres. A node is filled on its first visit by calling each light's virtual `GetBoundingSphere` as the original does. On every visit the live elements pointer and count are compared with the stored ones; if either changed, the node is refilled and the new spheres are appended. The node is never read through stale data. Other callers of the walk have no active cache and read spheres directly as before. The hook restores the previous thread-local pointer for nesting; there is no shared mutable state and no lock.

**Why it is safe**

- The replacement walk was checked against the game's own walk: 24,000 random walks, 280,547 callbacks, 0 mismatches, and from 1.1 to 0.4 microseconds per walk.
- The original callback is called with the same arguments in the same order. The sphere is still obtained through the virtual call, not read from a cached field in the element, so overridden implementations behave the same.
- The cache exists only for one job invocation. A fresh cache is built each job, and a changed elements pointer or count refills the node.
- The callback can in theory run a nested walk and grow the vectors. The code indexes into the vectors on each use and does not hold references across a callback.
- The job can run on any pool thread or inline on the render thread. The active cache pointer is `thread_local`, and the cache object is local to the hook.
- Before installation, `ByteCheck` lists prove the walk's fields and the two sphere constants (0.5 and 1.0625, read with `ResolveRelative`), the calls at walk `+0x122` to the callback and `+0x281` back to the walk resolve to the found functions, and the walk is reached from the call at `+0x15`. A mismatch logs one warning and turns Fast Light Interactions off.
- If the job function check fails, one warning is logged, the walk hook still installs without cached spheres, and the walk still behaves as today.

**When it steps aside**

- Option off: the original job runs without a cache, and the walk calls the original.
- No active cache (other callers of the walk): `FastWalk` still uses the faster register path but reads each sphere directly.
- A node's elements pointer or count changes: the node is refilled.
- The walk call-site pattern, its target check, a walk field check, the walk calls or the callback pattern fails: one warning, no hooks, original walk.
- The job pattern check fails: one warning, the walk hook installs without cached spheres.
- A non-D3D12 device or a failed detour install: nothing is installed.

**Measured effect**

- Reference check: 24,000 walks, 280,547 callbacks, 0 mismatches; from 1.1 to 0.4 microseconds per walk.
- Render-thread wait for the light job: 1.95 ms and 1.93 ms in early traces, 1.56 ms in the last baseline.
- About 1.04 ms of the last job was re-reading bounding spheres for about 300 moved objects.
- The render thread's wait for the job fell from 1.57 to 1.02 ms per frame when cached spheres were added (two captures).
- Combined with Skip Render Target Wait: in one capture at the same spot, the typical frame was 15.2 ms with both on and 18.6 ms with both off. This is their combined effect.

**Code**

- File: `src/games/fate-extra/light_interactions.hpp`
- Main functions: `FastWalk`, `HookWalk`, `HookJob`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x2594010` (light octree walk, resolved from its unique call site because a twin exists at `0x2593D30`), `0x25B75B0` (light interaction job), `0x23A5720` (per-light callback, called by address and not hooked)
- Setting: label `Fast Light Interactions`, key `FastLightInteractions`

### Fast Material Updates

**What the game does**

A material render proxy keeps a uniform buffer (constant buffer) with the material parameters used by its shaders. When a parameter is set, `SetScalar` or `SetVector` records the change and `Invalidate` marks the proxy. At render time, `FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions` calls `FillUniformBuffer`. That function evaluates the material's vector expressions (16 bytes each) and scalar expressions (4 bytes each) in order through `EvaluateExpression`, writes the results into the numeric part of a fresh scratch uniform buffer, fills the texture and sampler pointers and the remaining padding, and uploads the buffer.

Parameters that are set on the proxy but are not present in the material's expression tables still invalidate the proxy and cause a full update. A measurement capture around NPCs showed 197 updates per frame, 134 of them (2.22 of 3.24 ms per frame) triggered only by parameters the material does not use. There were 400,930 such updates in the capture and 0 changed results. However, 8 changed results had been logged before the capture, all in the texture pointer part of the buffer. Expression evaluation is about 90% of the update cost. The material update path cost 2.64 ms per frame in the first baseline.

**What we do**

`material_updates.hpp` records what changed and reuses the numeric expression results when only unused parameters changed, and now also evaluates only the expressions whose parameters changed. It hooks `SetScalar`, `SetVector`, `Invalidate`, `FillUniformBuffer` and `EvaluateExpression`. One `shared_mutex` guards the records; all current accesses take it exclusively, and it is never held while calling game code. Records are cleared when either proxy or cache map exceeds 8192 entries or the dependency map exceeds 4096 entries. When the option is off, every hook clears all maps if they are not empty and calls only the original.

State:

- Per proxy: pending scalar and vector parameters since the last fill (deduplicated; more than 64 entries sets an `other` flag), the `other` flag, the tick of its last change, and the tick when its pending list was last cleared.
- Per cache pointer: expression set, shader map, uniform buffer pointer, a copy of the last buffer bytes, the tick of the last fill, and a shared pointer to the expression set's dependencies.
- Per expression set pointer: a copy of the vector and scalar header arrays and the program bytes, the counts, an `always` bitset, and flat reverse lists from each scalar and vector parameter table entry to the expressions that read it.

Each expression is a short program without jumps. Header arrays at `expression_set + 0x00` (vectors, count `+0x08`) and `+0x10` (scalars, count `+0x18`) hold `{uint32 offset, uint32 size}` ranges into the program bytes at `+0xB0` (byte count `+0xB8`). The opcode and operand sizes are 1: none, 2: 16 bytes, 3: `uint16` scalar table index (`+0x20`, count `+0x28`, stride `0x18`), 4: `uint16` vector table index (`+0x30`, count `+0x38`, stride `0x24`), 5-19, 22, 24-34: none, 20 and 21: 1 byte, 35: 5 bytes, 36: 1 byte. Opcodes 0, 23, 37-41 (texture values), above 41, unknown opcodes, truncated operands, out-of-range table indices and programs outside the byte count are always evaluated. Counts outside 0..4096 or program bytes outside 0..1 MB give no dependencies. Dependencies are built or looked up after the original fill under the lock, using the header arrays and program bytes to recognise the same expression set again; sets with nonzero virtual texture counts get none. The data is not copied per fill.

The `SetScalar` and `SetVector` hooks append the command's parameter info to the proxy's pending list and advance the tick, then call the original with a thread-local `inside_setter` flag set. The original `SetScalar`/`SetVector` ends in `Invalidate`. The `Invalidate` hook marks `other` and advances the tick only when not inside a setter.

The `EvaluateExpression` hook does not read the maps or take a lock. With an active replay it checks the call's bit in the thread-local dirty bitset: when set it calls the original, otherwise it copies the next vector (16 bytes) or scalar (4 bytes) from the previous buffer into `result`. The call index advances in both cases. If a call arrives after the expected number, it calls the original and marks the replay as failed. Without an active replay it calls only the original.

The `FillUniformBuffer` hook:

1. Under the lock, read the cache record and the proxy state, decide whether reuse is allowed, move the previous bytes into a local, take and clear the proxy's pending list and `other` (recording the fill tick as `cleared_tick`), and remember the tick. Release the lock. Reuse requires all of:
   - cache and context are non-null; `size > 0`; a record exists with bytes of this size; the uniform buffer pointer at `cache + 0` is non-null and equals the record's; the expression set and shader map equal the record's; the expression set is non-null.
   - the virtual texture uniform count at `expression_set + 0x88` and the virtual texture stack count at `expression_set + 0xC8` are both 0.
   - the vector count at `expression_set + 0x08` and the scalar count at `expression_set + 0x18` are non-negative and at most 4096, and `vector_count * 16 + scalar_count * 4` is greater than 0 and at most `size`; the scalar table count at `+0x28` and vector table count at `+0x38` equal the dependency counts; the record has dependencies whose expression counts equal the live ones.
   - the proxy has state, `other` is not set, and the pending list is not empty.
   - the record's last fill tick is at least the proxy's `cleared_tick`, so a change consumed by another cache of the same proxy is not missed.
   - result reuse is available and the proxy's vtable equals the material instance vtable found and proven at scan time. If result reuse is not available, reuse is refused.
   - the parent chain has no change newer than the record's last fill tick. Starting at `proxy + 0x90`, walk while the vtable is the material instance vtable, up to 16 steps. Check the last parent's tick even when its vtable differs, and stop at a null parent. More than 16 non-null steps refuses reuse.
   - the dirty set (`always` plus every expression reached from every table entry equal to each pending parameter; matching does not stop at the first equal entry) is not every expression. Table pointers are decoded from `+0x20` and `+0x30` with the encoded-pointer rule (bit 0 set means relative to the field address, otherwise a direct pointer); entries are compared by `name_index` first, then the four real `ParameterInfo` fields (`name_index`, `name_number`, `layer_index`, `association`; the unused field is ignored). The dirty bitset is reused thread-local storage.

2. Zero `buffer[0, size)`. This is fresh scratch memory and zeroing makes unwritten padding comparable.
3. If reusing, activate the thread-local replay over the numeric part of the previous bytes and the dirty bitset, call the original `FillUniformBuffer`, and deactivate the replay through a guard that resets it on return. The original still runs the expression evaluation call sites, texture lookups, bookkeeping, and uniform upload; each `EvaluateExpression` call either evaluates a dirty value or returns the previous value. Afterwards, check that the replay was not marked failed, that the call count equals the expected vector plus scalar count, and that `buffer[numeric_size, size)` equals the previous bytes. If any check fails, zero the buffer and call the original once more without replay. If not reusing, call the original once.
4. Under the lock, store the record with the expression set, shader map and uniform buffer pointer read before the original ran, a copy of the final buffer bytes, and the tick remembered in step 1. The moved vector is reused to avoid an allocation. Changes made while the original ran therefore count as newer than the record. If the expression set, shader map and uniform buffer are unchanged and the record already has dependencies (and virtual texture counts are 0), the dependencies are kept; otherwise they are looked up or built and stored.
5. In Tracy builds only, every 16th reused fill, and every 16th fill that used worker results from Parallel Material Updates, also runs the original without replay into a thread-local zeroed 16-byte-aligned buffer of the same size and compares all bytes. On a difference it counts a mismatch, copies the correct bytes into the buffer and logs at most 10 times per session the expression index, whether it is a vector, and the pending parameter name indices. Tracy plots `Material fills`, `Material fills reused`, `Material values evaluated`, `Material values copied`, `Material values parallel` and the running `Material reuse mismatches`, reset each frame (mismatches are not reset).

**Why it is safe**

- Only the expression evaluation is replaced. Texture lookups, uniform upload, padding and all bookkeeping still run in the game's own code. Updates are never skipped as a whole, because the 8 changed results in the texture pointer part showed that skipping the full update is unsafe.
- Each expression's parameter dependencies come from the captured program bytes. Any texture value, unknown opcode, truncated operand, out-of-range table index or out-of-range program is marked always evaluated, and every dirty expression runs the original. Only expressions whose parameters did not change are copied from the previous buffer.
- The dependency source must match the live header arrays and program bytes, the counts must match, no parent material may have changed since the last fill, the virtual texture layout must be the simple numeric-first one, the proxy must be a material instance, and a change consumed by another cache forces that cache to refill before reusing.
- The padding check, the exact expression-call count check and the every-16th full comparison in Tracy verify that the reused result produced the same buffer as the original. On any mismatch the hook zeroes the buffer and reruns the original without replay; the Tracy check copies the correct bytes into the live buffer.
- Zeroing the scratch buffer first makes unwritten padding deterministic for comparison.
- The record is stored under the lock and the replay state cannot remain active when the hook returns.

**When it steps aside**

- Option off: all five hooks clear all maps if needed and call only the original. `EvaluateExpression` has no active replay and calls the original.
- Any reuse condition fails: record missing, wrong size, pointer difference, nonzero virtual texture counts, non-material-instance vtable, empty or `other` proxy state, missing or mismatched dependencies, counts or program bytes outside the limits, a changed parent, a change consumed by another cache, or every expression dirty: the original runs once.
- Replay fails, consumes the wrong number of calls, or padding differs: zero the buffer and call the original once more without replay.
- A Tracy check finds a difference: counts it, copies the original bytes into the buffer and logs the expression and pending parameter name indices (at most 10 logs per session).
- Before installation, `ByteCheck` lists prove the setter, fill and expression fields, the opcode handler table entries at the checked handlers, the `FillUniformBuffer` calls at `+0x2ED` and `+0x38F` resolve to `EvaluateExpression`, and the call at `UpdateDeferredCachedUniformExpressions + 0x1C3` resolves to `EvaluateUniformExpressions`.
- The result reuse vtable is resolved with `ResolveRelative`; its parent getter slot `+0x40`, parameter-info slot `+0x60` and the `EvaluateExpression` slot `+0x60` call are checked. If that check fails, one warning says Result Reuse is unavailable and the five hooks still install without reuse.
- Any required pattern is missing, a field/call check fails, or either `FillUniformBuffer` call does not resolve to `EvaluateExpression`: one warning, none of the five hooks installs.
- A failed detour install logs an error and clears all hook targets. On `destroy_device`, the hooks are removed and records are cleared because parameter changes while the hooks were absent were not recorded.
- Maps are cleared when either proxy or cache map exceeds 8192 entries or the dependency map exceeds 4096 entries.

**Measured effect**

- Earlier: around NPCs 197 material updates per frame; 134 updates (2.22 of 3.24 ms per frame) were triggered only by parameters the material does not use; 400,930 such updates in the capture, 0 with a changed result; 8 changed results before the capture, all in the texture pointer part; expression evaluation about 90% of the update cost; material update path 2.64 ms per frame in the first baseline.
- At a camera switch (fate24): the game writes the new FOVScale into the materials of every cutscene character. That parameter is used, so the previous version refused reuse and evaluated every value of all these materials: 9-17 ms on the render thread in 9 of 11 switch frames, 85% in `EvaluateExpression`, mostly parameter lookup by name.
- Fate25: 0 mismatches. In Tracy builds, `Material reuse mismatches` must stay 0; `Material values evaluated` and `Material values copied` show the split per frame.

**Code**

- File: `src/games/fate-extra/material_updates.hpp`
- Main functions: `BuildDependencies`, `FindOrBuildDependencies`, `DecideFillLocked`, `HookSetScalar`, `HookSetVector`, `HookInvalidate`, `HookFillUniformBuffer`, `HookEvaluateExpression`, `HookUpdateDeferred`, `EvaluatePreparedFill`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs (reference): `0x3734FD0` (`FillUniformBuffer`), `0x3732140` (`EvaluateExpression`), `0x3724180` (`UpdateDeferredCachedUniformExpressions`); the material instance vtable is resolved from its pattern. The RVAs of the other three hooked functions were not recorded in the design notes; they are found by unique patterns.
- Setting: label `Fast Material Updates`, key `FastMaterialUpdates`

### Parallel Material Updates

**What the game does**

At a battle start the render thread spent 12.0 ms in `UpdateDeferredCachedUniformExpressions` in the fate44 frame (3.588-3.629 s), 8.6 ms of it in `EvaluateExpression` (3.2 ms scalar and 2.5 ms vector name search). That frame had 458 fills, 378 of them full, about 230 values each and about 87,000 values. Normal frames have 25-31 fills. The same work was the main part of 8.7-17 ms render-thread time in 9 of 11 cutscene camera-cut frames.

Each value is a small program without jumps that reads the expression set and the proxy's parameter arrays and writes one result. The values are independent, and the render thread waits in this function, so the inputs do not change while it runs.

**What we do**

`material_updates.hpp` hooks `UpdateDeferredCachedUniformExpressions` and evaluates the pure numeric values on the engine's own worker threads before the original function runs. The original function still runs and still does all resource, texture and uniform-buffer work.

When both Fast Material Updates and Parallel Material Updates are on, `HookUpdateDeferred` runs the steps below. If the allocation bit count is 0, it calls only the original before any Tracy zone or preparation. The Tracy zone `Update materials` covers the whole function when work is prepared, with text `<fills> materials, <values> values`; the inner zone `Evaluate materials in parallel` covers only the `ParallelFor` call.

1. Computes `(1 << level) | extra` from the feature level global and the extra feature-level mask. If the mask does not have exactly one bit, it calls only the original.
2. Iterates the set bits of the sparse set's allocation bits (the heap allocation bits pointer when non-null, otherwise the inline allocation bits; bit count at the operand). Each element is 16 bytes and its first qword is the proxy pointer. For each proxy it calls `proxy->vtable[0x40](proxy, level)` outside the records lock, then reads `shader_map = [material + 0x28]`, `expression_set = [shader_map + 0x28] + 0x70`, `size = int32 [expression_set + 0xE0]` and `cache = proxy + 0x10`. Null material/shader map/expression set, a malformed size, and sets with nonzero counts at `+0x88` or `+0xC8` are skipped.
3. Under the records lock, calls `DecideFillLocked`, the shared decision function used by both this hook and `HookFillUniformBuffer`. It is the same reuse decision as before, with the shader map and uniform buffer passed in because the engine writes the new shader map to `cache + 0x50` only just before the fill. It resolves or builds the expression dependencies there as well. A fill that cannot reuse gets all expressions marked to evaluate. Expressions in the `always` bitset are never evaluated on a worker because they can read textures and stay on the render thread. The decision takes and clears the proxy's pending parameters, so a prepared fill's dependencies are passed to the record store later and the source comparison is not done twice.
4. Counts the non-`always` dirty values to evaluate on workers. Below 2048 values the workers are skipped; the prepared decisions are still consumed by the fills.
5. Otherwise calls the engine's `ParallelFor` once with the prepared fills as indices. Each worker callback starts from the previous bytes for a reuse or zeroes, calls the original `evaluate_expression` trampoline for each selected value into a zeroed 16-byte-aligned `float[4]`, and stores 16 bytes for a vector or 4 bytes for a scalar. The data reader is `{begin, end, names, name_count}` with the value's program range and the names pointer/count from `expression_set + 0xA0 / +0xA8`. The stack argument is a 16-byte-aligned `thread_local` 0x410-byte object (0x400 inline storage, heap pointer at `+0x400`, count at `+0x408`, capacity `0x40` at `+0x40C`), so a heap block it grows is reused and never freed by us. The context argument is the 24-byte engine context: proxy at `+0`, material at `+8`, zero byte at `+0x10`. Worker threads open no Tracy zones.
6. Calls the original. `HookFillUniformBuffer` finds its prepared fill by cache pointer and uses it only when expression set, proxy, shader map, uniform buffer and size all match, consuming it once. The search starts at the entry after the last consumed one and moves forward only, matching the original's set order. It then replays with the prepared bytes where only values not evaluated on workers are dirty; the padding check against previous bytes applies only to a reuse. After the original returns, all prepared fills are dropped. A prepared fill that was not consumed has its cache record bytes cleared and last fill tick zeroed, so its already-taken pending changes cannot later reuse a stale record.

Prepared storage is owned by the render thread in flat reusable arrays: one array of fill descriptors, one byte array and one bit array. There is no allocation per material in the prepared path. The virtual material call happens outside the records lock and the records lock is never held while running game code.

With Fast Material Updates off or Parallel Material Updates off, the hook calls only the original. If any parallel pattern, field or operand check fails, one warning is logged and the existing Fast Material Updates hooks install and work without this part.

**Why it is safe**

- Only pure numeric expression evaluation moves to workers. The original `FillUniformBuffer` still runs for each fill: texture lookups, uniform upload, padding and all bookkeeping are unchanged.
- Workers evaluate the same expression programs with the engine's own `EvaluateExpression` and the data reader, stack and context layouts the engine uses. They never evaluate `always` expressions, which can read textures. Results are stored in the same numeric layout as the normal buffer.
- The dirty bitset is the same as before for reuse; for a fill that cannot reuse, every expression is dirty, then worker-evaluated bits are cleared. Values that remain dirty are evaluated by the original on the render thread during replay.
- The replay path, fallback to zeroing and running the original once more, call-count check and Tracy full comparison are the same as Fast Material Updates; the full comparison now also covers fills that used worker results.
- Prepared fills are matched by cache, expression set, proxy, shader map, uniform buffer and size and consumed once. A prepared fill that the original never consumes leaves its cache record unable to reuse, because its pending changes were already taken.
- Patterns, fields and operands are checked before installing: `ByteCheck` lists for `UpdateDeferredCachedUniformExpressions`, `EvaluateUniformExpressions` and `ParallelFor`; the global operands read with `ResolveRelative` must be aligned, inside the main module, and the allocation-bit, heap-bit and bit-count globals must sit at `material_set + 0x10`, `+0x20` and `+0x28`; and the call at `EvaluateUniformExpressions + 0x2F7` must resolve to `FillUniformBuffer`. A mismatch logs one warning and leaves Fast Material Updates working.

**When it steps aside**

- Fast Material Updates off or Parallel Material Updates off: calls only the original.
- Parallel pattern, field or operand check fails: one warning, no parallel hook installed, Fast Material Updates still works.
- Mask has not exactly one bit, level out of range, or no sparse set elements: calls only the original.
- Null proxy/material/shader map/expression set, skipped virtual-texture set, non-positive size, or invalid expression metadata: that fill is not prepared or falls back to the original path.
- Fewer than 2048 worker values: workers are skipped; prepared reuse decisions are still used.
- Prepared fill does not match or is not consumed: normal fill path or record marked unable to reuse.
- Replay fails, consumes the wrong number of calls, or padding differs on a reuse: zero the buffer and call the original without replay.
- `destroy_device`: hooks are removed, `parallel_available` is cleared, and records are cleared because parameter changes while hooks were absent were not recorded.

**Measured effect**

- With Batch Lighting Updates, Rebuild Only Changed Lighting, Parallel Material Updates and Keep Atlas Room active together: battle entry slowest frame 80.7 ms (fate44) -> 77.1 ms (fate46), battle end slowest frame 80.4 ms (fate43) -> 50.3 ms (fate47). One trace each, Tracy overhead included. This is the effect of these changes together, not of one alone.
- Baseline: fate44 battle entry 12.0 ms in `UpdateDeferredCachedUniformExpressions`, about 87,000 values in 458 fills; 8.7-17 ms render-thread time in 9 of 11 cutscene cut frames.
- Expected in Tracy: zone `Update materials` with text `<fills> materials, <values> values`, inner zone `Evaluate materials in parallel` around the `ParallelFor` call, plot `Material values parallel`; `Material reuse mismatches` must stay 0.

**Code**

- File: `src/games/fate-extra/material_updates.hpp`
- Main functions: `DecideFillLocked`, `EvaluatePreparedFill`, `HookFillUniformBuffer`, `HookUpdateDeferred`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs (reference): `0x3724180` (`UpdateDeferredCachedUniformExpressions`, hooked), `0x370FB80` (`EvaluateUniformExpressions`, operand and `+0x2F7` call check), `0xA5C340` (`ParallelFor`, called only, not hooked), `0x3734FD0` (`FillUniformBuffer`), `0x3732140` (`EvaluateExpression`); the operand globals are read from the instructions with `ResolveRelative`
- Setting: label `Parallel Material Updates`, key `ParallelMaterialUpdates`

### Keep Atlas Room

**What the game does**

The global distance field is built from the distance field atlas when the view flag `bUsesGlobalDistanceField` (view `+0x5DAC`, bit `0x80`) is set; the flag is written at `0x25FC6A3` from the materials of visible objects. At the first battle end after a launch, `UpdateAllocations` makes a new 512x512x192 atlas texture (3.0 ms), a 96 MB upload buffer (15.4 ms, which Windows clears) and copies all meshes again (the rest of 32.6 ms). The texture freed right after is also 96 MB, so the contents did not really outgrow the texture. The engine adds new meshes into the gaps; when that needs more layers than the texture has, it empties the layout, sorts everything and packs it again, which gives the same size. That last part is inferred from memory numbers and the code, not recorded directly; the Tracy message settles it.

**What we do**

`distance_field_atlas.hpp` hooks `UpdateAllocations` (`0x35C3630`) and the D3D12 create-3D-texture function (`0x21E0020`). The first hook sets a `thread_local` atlas pointer around the original call. The second hook, when that atlas pointer is set and Keep Atlas Room is on, passes `size_z + 64` layers instead of `size_z`, capped at the layout's largest depth (a `uint16` at `+0x12` of `[atlas + 0xB0]`, or of `atlas + 0x38` when that pointer is null) and never less than `size_z`. Otherwise all arguments pass through unchanged.

The engine already supports a texture larger than its contents (`r.DistanceFields.ForceMaxAtlasSize`, `0x35C4113`). It takes the upload region from the layout size (`atlas + 0x28`, `+0x2C`, `+0x30`) and compares the layout with the texture's own size (`texture + 0x80`, `+0x84`, `+0x88`) to decide whether to remake it. Cost: 64 layers of 512x512 at 2 bytes = 32 MB video memory.

**Why it is safe**

- With the option off, the create hook passes every argument unchanged.
- The larger depth is only applied to the atlas texture created while `UpdateAllocations` is running, is capped by the layout's largest depth, and is never smaller than the requested size.
- The engine's own comparison uses the texture's own size, and its upload region uses the layout size, so the spare layers are not uploaded or filled.
- Before installation, `ByteCheck` proves the atlas layout pointer and largest-depth fields read in `UpdateAllocations`. If either pattern is missing or that field check fails, one warning is logged and the feature is unavailable; no hook is installed.

**When it steps aside**

- Option off: all arguments pass through unchanged.
- Not inside `UpdateAllocations`: all arguments pass through unchanged.
- Layout largest depth is not larger than the requested size: passes the requested size.
- Pattern missing or field check mismatch: one warning, feature unavailable.
- Non-D3D12 device or failed detour install: nothing is installed.

**Measured effect**

- With Batch Lighting Updates, Rebuild Only Changed Lighting, Parallel Material Updates and Keep Atlas Room active together: battle entry slowest frame 80.7 ms (fate44) -> 77.1 ms (fate46), battle end slowest frame 80.4 ms (fate43) -> 50.3 ms (fate47). One trace each, Tracy overhead included. This is the effect of these changes together, not of one alone.
- Baseline: first battle end after launch rebuilds a 512x512x192 atlas (3.0 ms texture, 15.4 ms upload buffer, rest of 32.6 ms) and frees a 96 MB texture. Cost: 32 MB video memory.

**Code**

- File: `src/games/fate-extra/distance_field_atlas.hpp`; include and device events in `src/games/fate-extra/addon.cpp`
- Main functions: `HookUpdateAllocations`, `HookCreateTexture3D`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x35C3630` (`UpdateAllocations`, hooked), `0x21E0020` (D3D12 create 3D texture, hooked; evidence `ForceMaxAtlasSize` at `0x35C4113`)
- Setting: label `Keep Atlas Room`, key `KeepAtlasRoom`

### Size Object List Once

**What the game does**

At a battle end, `0x2278E70` fills the distance field upload arrays. In fate47 it took 6.0 ms, and 2.7-3.1 ms of that was only growing the data array (copying and page faults of new memory). `0x228DC20` reserves one entry per object, but an instanced mesh writes one entry per instance, so the array grows in steps of 3/8.

**What we do**

`distance_field_objects.hpp` hooks `0x2278E70` on the render thread with the signature `bool(bool is_add, void* command_list, uint8_t* scene, uint8_t* object, int32_t original_count, const void* inverse_size, bool prepare, void* transforms, UploadArray* indices, UploadArray* data)`, where `UploadArray` is `{void* data; int32_t count; int32_t capacity;}` (16 bytes). `scene_data` is `[scene + 8]`; the pending adds are at `scene_data + 0x2360` (pointer) and `scene_data + 0x2368` (int32 count), and the pending updates are `int32 [scene_data + 0x2388] - int32 [scene_data + 0x23B4]`.

When the option is on, `is_add` is true, the pending adds count is above 0 and `adds[0] == object` (the first call of the add loop, so the sum is made once per update), it counts the instances. For each add, proxy = `[object + 8]`; if `[[proxy] + 0x88]` is the instanced mesh get instances function (`0x3670120`), render data = `[proxy + 0x788]`, buffer = `[render data + 0x28]`, n = `int32 [buffer + 0x40]`, otherwise 1; null pointers or n < 1 count as 1. The sum is in int64. Pending updates add 1 each. The wanted index capacity is the instance count; the wanted data capacity is instances times entries per object, read at run time from the int32 at `0x6079EB8`. It skips when entries <= 0 or the product exceeds 16M elements. It calls the game's resize function for the data array (`0x891FD0`, 16-byte elements) or the index array (`0x8A4B20`, 4-byte elements) only when the wanted capacity is larger than the current capacity. Then it calls the original with all arguments unchanged and returns its result. Capacity only changes, never contents or count.

In Tracy builds, a `Size object list` zone surrounds the resize with the text `<objects> objects, <instances> instances`.

**Why it is safe**

- The hook changes capacity only, never contents or count, and calls the original with all arguments unchanged. The engine's reserve already uses one entry per object; the hook reserves the extra entries instanced meshes write before the add loop fills the arrays, once per update.
- The reserve runs only on the first call of the add loop, skips entries <= 0 and products above 16M elements, and only grows capacity.
- Before installation, `ByteCheck` lists prove the fill, reserve and instanced-mesh fields (scene data, pending add and update counts, object proxy and render data offsets, object list fields, element sizes), the calls at reserve `+0x31` and `+0x48` resolve to the two resize functions, the call at `+0x141` resolves to the fill function, and the entries-per-object global is resolved with `ResolveRelative`.
- If a pattern is missing or a field or call check fails, one warning is logged and the feature is unavailable; no hook is installed.

**When it steps aside**

- Option off, `is_add` false, `scene`, `object`, `indices` or `data` null, scene data or adds pointer null, no pending adds, or not the first call of the add loop (`adds[0] != object`): all arguments pass through unchanged.
- Entries per object <= 0 or the product exceeds 16M elements: all arguments pass through unchanged.
- Wanted capacity is not larger than the current capacity: no resize; the original runs unchanged.
- Pattern, field or call check fails: one warning, feature unavailable.
- Non-D3D12 device or failed detour install: nothing is installed. Device destroy removes the hooks.

**Measured effect**

- Fate49 (battle end, with M91 and M92 active together): 3179 objects, 10897 instances; `UpdateObjectBuffers` 7.9 -> 5.6 ms and fill 7.0 -> 3.5 ms; battle-end slowest frame 50.2 ms (fate47) -> 47.3 ms. Baseline (fate47, battle end): `0x2278E70` fills the upload arrays in 6.0 ms, 2.7-3.1 ms of it only growing the data array (copying and page faults of new memory).

**Code**

- File: `src/games/fate-extra/distance_field_objects.hpp`; include and device events in `src/games/fate-extra/addon.cpp`
- Main functions: `HookFillObjectData`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x2278E70` (fills the upload arrays, hooked); reserve site in `0x228DC20` (address `0x228DFB5`); entries per object `0x6079EB8`; data array resize `0x891FD0` (called); index array resize `0x8A4B20` (called); instanced mesh get instances `0x3670120` (compared by address)
- Setting: label `Size Object List Once`, key `SizeObjectListOnce`

### Fast Material Copies

**What the game does**

When a character appears, the game makes a new material instance for each material and copies every value from the old instance (`0x370C220`, called through `0x371BF80`). `0x1508060` picks another variant of a material and copies the old values into it, so the destination and source usually end in different base materials. In fate25, 240 samples took about 29.5 ms in the trace, all on the main thread from `0x1508060`: about 25.6 ms in the 199 ms start frame and 3.6 ms at 28.12 s. The copy empties the destination's five arrays through `0x370BE50(dest, 1)` (which also sends `0x3717230`), lists each type's parameters from the destination's layer table and the destination base material's table, reads each value from the source chain, and sends `0x3717230(dest)` at the end. Most values are not overridden on the source instance. The getter searches the instance's own array, then its parent's array, then hashes the parameter's name (`0x1C9B2F0`) and binary-searches the source base material's table (`0x36FAA90`, 6 ms by itself). If the source base material has no entry with that name hash, association 2 and layer index, the parameter is left out and the list gets shorter. This repeats for every value. About 3.3 ms of `0x3717230`, which sends the finished instance to the render thread, stays.

**What we do**

`material_copies.hpp` hooks `0x370C220(dest, source)`. The copy is needed, because each build copies from the previous instance and later code sets single values on top; the name searches are not, because the list of parameters comes from the base material's table and its values sit in parallel arrays with the same index. The hook keeps that index and writes the result in list order. One path handles equal and different base materials: the parameter list and output order come from the destination's base material, each value comes from the source chain, else from the source's base material, else the parameter is left out.

Info layout is 16 bytes: name index int32 at `+0`, name number int32 at `+4`, association uint8 at `+8`, padding at `+9..+0xB`, layer index int32 at `+0xC`. Association 2 is global. Entries are 0x24 bytes for scalar (`+0xE8`, value 4 bytes at `+0x10`), 0x30 for vector (`+0xF8`, value 16 bytes), and 0x28 for texture (`+0x108`, value 8 bytes); each entry is info, value, then 16 zero bytes. An array is data pointer `+0`, count int32 `+8`, capacity int32 `+0xC`. The base material's value arrays are at `+0x378`, `+0x388` and `+0x398`; protecting the instance chain uses the parent pointer at `+0xD8`. Parameter tables are at base material `+0x288 + type * 0x30` and instance layer table `+0x190 + type * 0x30`; each table has a sorted uint64 hash array (pointer `+0`, count `+8`) and info array (pointer `+0x10`, count `+0x18`). Fonts are type 3 and runtime virtual textures type 4.

The option-off, null-source and source-equals-destination cases run the original. Before installation, `ByteCheck` lists prove the copy, clear, notify and three resize functions, the instance and base material constructors and their vtable fields, the shared vtable slots, the six getter functions and the parameter table search; the four material instance vtables and the base material vtable are resolved from their constructors with `ResolveRelative`. At run time the hook compares against those stored vtable pointers: destination must be an instance; every instance in both chains must use an instance vtable; no chain may exceed 16 levels or contain a null parent; and the destination must not be in the source chain. The destination's layer tables for types 0-4 and the source chain's for types 0-2 must be empty, and the destination base material's tables for types 3 and 4 must be empty. For types 0-2, both base materials' hash, info and value counts must be equal and within 0 to 4096, with no null data pointer at a count above 0, and both tables must be in ascending order by hash, association and layer index. Any failure logs one warning in Tracy builds and runs the original with nothing touched.

The hook resolves into thread-local reusable scratch. For each type it lists the destination base table entries with association 2 in table order and builds an open-addressing map from `(name index, name number, layer index)` to list position, at least twice the list size; the same key twice sends the copy to the original. It walks the destination table and the source base table side by side: the source position moves forward while its key `(hash, association, layer index)` is smaller than the destination entry's key (hash unsigned, association as an unsigned byte, layer index signed); an equal key gives the source value at that position, and the position does not move on a match, so equal destination keys get the same first source entry. It walks the source chain from source upwards; each own entry with association 2 probes the map once and sets the value pointer only if the position is unset. The first match in an array wins, then the parent, then the source base material. A null texture in an own entry counts as found. Entries with neither an own entry nor a source base match are left out; the others keep the destination table's order and the written count is the number kept. Chain walking stops when all list positions are set by own entries. It then calls `0x370BE50(dest, 1)`, resizes each non-empty array to the number of kept entries through the game's own scalar (`0x8A4F40`), vector (`0x891DE0`) or texture (`0x891D60`) resize function, writes info, value and the 16 zero bytes, sets the count after the entries, and calls `0x3717230(dest)`.

In Tracy builds, `Copy material values` surrounds the hook and `Check material copy` surrounds a check every eighth fast copy: the hook keeps the destination's three arrays, runs the original on the same destination and source, compares counts and every entry except the three info padding bytes and capacity, and leaves the original's result in the destination. A difference increments `Material copy mismatches` and logs the type, position and name index at most 10 times. The per-frame plots are `Material copies` and `Material copies fast`, and the running total is `Material copy mismatches`; the first fallback of each reason logs one line. Release builds contain none of the check code, zones, counters or measurement strings.

**Why it is safe**

- The fast path only runs after every chain, table, sort and count check passes; if anything fails, the original runs with the destination untouched.
- The destination's values are the source base material values matched to each destination table entry by hash, association and layer index, overridden by the first matching own entry along the source chain, in the destination table's order. Equal destination keys reuse the same first source entry, matching the original's base search; parameters missing from both the source chain and the source base material are left out, as the original does.
- Own entries match on name index, name number, layer index and association; the three padding bytes are never compared or used in a key. The same key twice in one type's list falls back to the original. Both base tables are checked in ascending order before anything changes, so the side-by-side walk can stop at the first equal key.
- The destination arrays are cleared and resized with the game's own functions; each count is set only after all kept entries are written. Scratch is thread-local and retained only for reuse; no pointers survive the call.
- The Tracy check runs the game's original copy on the same destination and source every eighth fast copy and leaves its result in place, proving equality except for ignored padding and capacity.
- Patterns, resolved call targets, constructor vtable pointers, shared vtable slots and getter fields are proven before installation; any mismatch logs one warning and installs nothing.
- Limits: the fast path requires the destination's layer tables and the source chain's layer tables for types 0-2 to be empty, the destination base material's types 3 and 4 to be empty, and valid, sorted, equal counts in both base materials' tables for types 0-2; otherwise it uses the original.

**When it steps aside**

- Option off, source null, or source equals destination: calls only the original.
- Chain vtable, null parent, 16-level limit, destination in the source chain, non-empty destination/source layer tables, non-empty destination base types 3/4, invalid base table counts or null count data in either base material, an unsorted base table, or a duplicate key: one log line per reason in Tracy builds and calls only the original.
- Main module `.text` unavailable, main module unavailable, pattern missing/not unique, a resolved call or constructor check failing, or any vtable slot or getter field check failing: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook and keeps the scan targets for the next device.
- A Tracy check mismatch increments the mismatch counter, logs at most 10 times, and the destination then holds the original's result.

**Measured effect**

- Fate30/fate31: 683 of 683 copies fast, 0 mismatches; zone total about 27 -> 11.5-13.1 ms, including 4-4.5 ms for the Tracy-only check.
- Earlier evidence, fate25: 240 samples, about 29.5 ms in the trace; about 25.6 ms in the 199 ms start frame and 3.6 ms at 28.12 s; about 3.3 ms is the final `0x3717230`; the base material search is 6 ms by itself. Fate28 and fate29: only 22 of 611 copies in the start frame were fast and `0x370C220` still took 25.3-25.6 ms, because the M64 first version refused copies between different base materials; only that reason was logged.
- Material dump from the running game: the resolver matched a plain search on all 3138 valid pairs, 1872 with different base materials and 1266 with the same one. The other 182 pairs were refused because a chain ends in an unknown parent kind; the one base material with a font table is not part of these pairs.
- Expected: name lookup and most of the start frame's copy work removed; in-game check expects `0x370C220` work in the start frame to fall from about 25 ms to 10 ms or less with the check excluded, `Material copy mismatches` 0, and `Material copies fast` at least 95% of `Material copies` in the start frame.
- Limits: destination layer tables, source chain type 0-2 layer tables and destination base types 3/4 must be empty, and both base tables for types 0-2 must be valid, sorted and have equal counts; each copy still clears and rewrites the arrays and sends both render-thread notifications.

**Code**

- File: `src/games/fate-extra/material_copies.hpp`; edits to `options.hpp`, `addon.cpp`, `profiling.hpp`
- Main functions: `ResolveCopy`, `HookCopyMaterialValues`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs (reference): copy `0x370C220`; clear `0x370BE50`; notify `0x3717230`; scalar resize `0x8A4F40`; vector resize `0x891DE0`; texture resize `0x891D60`; hash `0x1C9B2F0` and base search `0x36FAA90` (evidence); instance vtables `0x4F15E60`, `0x5221D40`, `0x5222240`, `0x5222740` and base material vtable `0x5215278` (resolved from constructors)
- Setting: label `Fast Material Copies`, key `FastMaterialCopies`

### Fast Buffer Updates

**What the game does**

Unreal Engine moves dynamic buffers to new upload memory and rewrites their shader resource views (SRVs). `RenameBuffer` calls `UpdateSrv`, which tail-jumps to a `CreateView` thunk that calls `ID3D12Device::CreateShaderResourceView` through ReShade. ReShade then notifies addons through resource view events. A measurement capture counted 3.53 million rewritten views, 0 descriptions changed by an addon, and 0 destroyed-and-recreated resources. 52% of rewritten views in the NPC area and 62% in the second area kept the same D3D12 resource; only the view's first element changed. ReShade plus addons spent about 2.7 of 3.4 ms per frame on these rewrites. A later baseline had 1,100 view updates per frame on the RHI thread, with a fast one costing 0.83 microseconds and a slow one 2.37 microseconds; about 614 per frame were slow because the buffer had moved to another D3D12 resource.

**What we do**

`buffer_updates.hpp` hooks the game's `CreateView` thunk. The thunk is found from the unique `RenameBuffer` pattern: an `E8` call at match `+0x7B` targets `UpdateSrv`, and an `E9` jump at `UpdateSrv + 0x271` targets the thunk. The return address of that call, match `+0x80`, identifies views rewritten by a rename. Inside the hook, `_ReturnAddress()` is the caller of `UpdateSrv`, so it equals that address only for rename rewrites.

The hook tracks one entry per view handle with the resource handle, resource generation, native handle, native device, API device, the game's full `D3D12_SHADER_RESOURCE_VIEW_DESC`, and the final API `resource_view_desc`. A second map stores a generation per resource, incremented when the resource is destroyed and never erased until device destroy.

For buffer views created from a rename, if an entry exists for the same handle, the resource handle is the same, the resource generation is current, and the new description matches the entry in `Format`, `ViewDimension`, `Shader4ComponentMapping`, `Buffer.NumElements`, `Buffer.StructureByteStride` and `Buffer.Flags` (only `FirstElement` may differ), the hook copies the entry fields under the lock, releases the lock, and calls `native_device->CreateShaderResourceView(resource, desc, {native_handle})` directly. It does not notify ReShade or other addons; they keep the resource, handle, format and size they already have, and only the recorded byte offset is old. Everything else takes the normal path.

On the normal path, the hook remembers or creates the resource generation under the lock, activates a thread-local capture, calls the original once, and deactivates the capture. The addon's `create_resource_view` handler returns false always and records the description the game passed while a capture is active; the addon's `init_resource_view` handler records the resource, view handle, API device and final description and increments a count while a capture is active. An entry is stored only if exactly one view event was captured, its resource matches, its API device is the device the hook was installed for, its view handle is not zero, its final description is a buffer, its format matches the game description's format, and its type, format, buffer offset and buffer size match the description seen by `create_resource_view`. Otherwise the handle's entry is erased. The generation stored is the one remembered before the original call.

If the option is off, the hook clears the entry map if not empty and calls only the original. Null descriptions, null resources and non-buffer dimensions erase the handle's entry and call the original. On `destroy_device`, the hook is removed and both maps are cleared.

**Why it is safe**

- The fast path only runs for a rename call, for an existing entry of the same resource and live generation, and only when every descriptor field except `FirstElement` is unchanged. Writing the descriptor through the native device produces the same descriptor content; ReShade and addons already hold the unchanged resource, handle, format and size.
- The measurements showed 0 addon description changes and 0 destroyed-and-recreated resources on these rewrites.
- The normal path does not convert the D3D12 description itself. Installed ReShade and the repository's copy convert buffer descriptions differently, so the hook learns the final API description from the real event and only records an entry when that description matches what the game passed. In doubt, the normal path runs and any inconsistent entry is erased.
- Resource destruction increments the generation, so an address reused for a new resource cannot match an old entry. Native devices are not add-ref'd, and entries are cleared on device destroy.
- The mutex is never held while calling D3D12, ReShade or the original.

**When it steps aside**

- Option off: clears the entry map and calls the original only.
- Null description, null resource, or a view dimension other than buffer: erase that handle's entry and call the original.
- Not a rename call, no entry, resource or generation mismatch, or any compared descriptor field differs: normal path.
- The normal path's capture criteria are not all met: erase the entry and keep the original result.
- The resource is destroyed: generation changes, so the fast path refuses old entries.
- `RenameBuffer` pattern, the `E8` call, `UpdateSrv` layout, the `E9` jump, or the `CreateView` thunk bytes do not match: one warning, no hook installed.
- A non-D3D12 device or a failed detour install: nothing is installed.

**Measured effect**

- 3.53 million rewritten views in the capture, 0 descriptions changed by an addon, 0 destroyed-and-recreated resources.
- 52% (NPC area) and 62% (second area) of rewritten views kept the same D3D12 resource.
- ReShade plus addons spent about 2.7 of 3.4 ms per frame on the rewrites before the fast path.
- Later baseline: 1,100 view updates per frame on the RHI thread; fast path 0.83 microseconds, slow path 2.37 microseconds; about 614 per frame slow because the buffer moved to another resource.
- The standalone saving of Fast Buffer Updates alone is not measured separately; the combined result with Large Upload Pool is under that section.

**Code**

- File: `src/games/fate-extra/buffer_updates.hpp`
- Main functions: `HookCreateView`, `OnCreateResourceView`, `OnInitResourceView`, `OnDestroyResource`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: the hooked `CreateView` thunk RVA was not recorded in the design notes; it is resolved from the `RenameBuffer` pattern (`RenameBuffer` is the dynamic buffer SRV rename function at `0x21991B0` in the trace notes)
- Setting: label `Fast Buffer Updates`, key `FastBufferUpdates`

### Skip Unchanged Objects

**What the game does**

The render thread queues every object transform update. The next scene update removes the object from the scene, adds it again and recalculates its lights even when nothing changed. `UpdateTransform` receives the scene, the proxy, world bounds, local bounds, the local-to-world matrix, the attachment position and a previous-transform pointer. The proxy already stores the current local-to-world matrix at `+0x90` (64 bytes), world bounds at `+0xD0` (28 bytes), local bounds at `+0xEC` (28 bytes) and attachment position at `+0x108` (12 bytes). The engine has no redundant-update check enabled by default.

A baseline capture standing near the NPCs showed 307 object updates per frame: 69 fully identical, and 222 at the same place with only bounds changed.

**What we do**

`object_updates.hpp` hooks `UpdateTransform`. Before deciding, it compares the four input buffers byte-for-byte with what the proxy already holds. An update is fully identical only if all four are equal. `previous_transform` is considered unset when the pointer is null or the byte at `previous_transform + 0x30` is 0.

The notification check reads the proxy's vtable and its `OnTransformChanged` slot at `+0xC0`. The notification is accepted as having no effect only if:

- the function's first byte is `0xC3`, or its first three bytes are `C2 00 00` (an empty function), or
- it is `SkeletalTransformChanged`, the mesh object at `proxy + 0x1C8` is non-null, and the mesh vtable slot at `+0xB8` is an empty function, or is `RefreshClothTransforms` and the mesh has no cloth. For the cloth check, the LOD array pointer is at `mesh_object + 0x118`, the LOD count is an `int32` at `+0x120`, stride is `0x140`, and for every LOD the `int32` at `lod + 0x128` (cloth vertex factories) must be 0. A null array, a null mesh object, or a LOD count outside 1 to 8 is not accepted.

State is kept per proxy under one mutex: scene pointer, scene info pointer at `proxy + 0x120`, settled count, last scene velocity frame index, and whether a last frame exists. An entry whose scene or scene info differs is reset, because those addresses can be reused. The scene velocity frame index is the 64-bit value at `scene + 0x2800`.

The original update is skipped only when the option is on, scene and proxy are non-null, `previous_transform` is unset, all four buffers are identical, the notification has no effect, and the entry's settled count is at least 4. When an update is forwarded, an identical update with `previous_transform` unset increases the settled count only when it arrives at a new scene frame index; the same frame index leaves it unchanged. Any other update resets the settled count to 0 and clears the last frame. The map is cleared when it exceeds 65536 entries, once when the option is switched off, and on device destroy. If in doubt, the original is forwarded.

**Why it is safe**

- The original is only skipped when all four input buffers already equal what the proxy stores, so the byte comparison proves the update would write the same values.
- The notification is only accepted when it is provably empty or is the cloth-free skeletal path. Cloth simulation needs the call every frame even for an unchanged transform, so any cloth LOD keeps the update.
- An update with a previous transform is always forwarded. The four-settled-update rule requires four identical updates at different scene frame indices with nothing else forwarded in between. This lets the engine finish the update after a movement and produce previous transforms for motion vectors. The rule is never dropped.
- Scene and scene-info changes reset the entry, so a reused proxy address cannot inherit old state.
- Forwarding is always safe; every uncertain case forwards.

**When it steps aside**

- Option off: clears the object map once and forwards every update.
- Any of the four buffers differs, or `previous_transform` is set: forward and reset the settled count.
- The notification is not proven to have no effect: forward.
- Fewer than four settled updates: forward and advance or reset the count.
- Scene or proxy is null: forward without changing state.
- Before installation, `ByteCheck` lists prove the fields of `UpdateTransform`, the compare function resolved from `UpdateTransform + 0x63`, `SkeletalTransformChanged`, `RefreshClothTransforms`, the transform setter and the mesh object release function; three additional patterns locate the setter, release and scene velocity frame code. If a pattern is missing or a field or call check fails, one warning is logged and nothing installed. Only `UpdateTransform` is hooked; the other two are compared by address.
- Object map exceeds 65536 entries: cleared.
- Non-D3D12 device or failed detour install: nothing installed.

**Measured effect**

- Baseline standing near the NPCs: 307 object updates per frame, 69 identical, 222 at the same place with only bounds changed.
- The number of updates actually skipped after the settle and notification rules is not measured separately.

**Code**

- File: `src/games/fate-extra/object_updates.hpp`
- Main functions: `HookUpdateTransform`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x25D2AC0` (`UpdateTransform`), `0x3929EE0` (`SkeletalTransformChanged`, compared by address), `0x395EC20` (`RefreshClothTransforms`, compared by address)
- Setting: label `Skip Unchanged Objects`, key `SkipUnchangedObjects`

### Reuse Feedback Buffer

**What the game does**

The scene renderer creates a virtual texture feedback buffer: a small GPU buffer with an unordered access view (UAV) where virtual textures record which pages they need. The main view clears it before writing and reads it back. `CreateFeedbackBuffer` stores the buffer pointer at `scene_targets + 0x178`, its UAV at `+0x180`, and the scene extent as two `int32` values at `+0x1B8` and `+0x1BC`. Hair shadow views also call `CreateFeedbackBuffer`, but they never clear, read back or use the result; the main view then creates its own buffer again. A baseline capture showed 8 feedback buffers created per frame, always the same size, with about 7 belonging to hair shadow views.

**What we do**

`feedback_buffer.hpp` hooks `RenderHairShadowView` to set a thread-local flag for the duration of the original call. The previous flag value is saved and restored, so nesting works. It also hooks `CreateFeedbackBuffer`.

For a call to `CreateFeedbackBuffer`, if the option is on, the hair shadow flag is set, `scene_targets` is non-null, the current buffer at `+0x178` and UAV at `+0x180` are both non-null, and the buffer pointer and two extents equal the record stored after the last creation for the same `scene_targets`, the original is skipped. Otherwise the original runs and the buffer pointer and two extents are recorded for that `scene_targets`, both with the option on and off and in any context. The record map is cleared above 65536 entries and on device destroy.

**Why it is safe**

- Only the hair shadow view's creation is skipped, and that view never clears, reads or uses the buffer. The main view is never inside the hair shadow flag, so it always creates a fresh buffer exactly as before.
- The skip only happens when the existing buffer and UAV are live and the recorded buffer pointer and extent match the current scene target. On any mismatch, including a null buffer or UAV, the original runs and the record is updated.

**When it steps aside**

- Option off: the original always runs; the record is still updated.
- Not inside a hair shadow view: the original runs and records.
- `scene_targets` is null, buffer or UAV is null, no record exists, or buffer or extent differs: the original runs and records.
- Either pattern is missing or the `CreateFeedbackBuffer` or `ComputeDesiredSize` field checks fail: one warning, neither hook installs.
- Non-D3D12 device, failed install, or device destroy: hooks are not present or are removed and the map is cleared.

**Measured effect**

- Baseline: 8 feedback buffers created per frame, always the same size; about 7 belonged to hair shadow views.
- Post-change counts are not measured separately.

**Code**

- File: `src/games/fate-extra/feedback_buffer.hpp`
- Main functions: `HookCreateFeedbackBuffer`, `HookRenderHairShadowView`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x237A650` (`RenderHairShadowView`), `0x2530AC0` (`CreateFeedbackBuffer`)
- Setting: label `Reuse Feedback Buffer`, key `ReuseFeedbackBuffer`

### Skip Render Thread Stop

**What the game does**

The scene renderer stops the render thread once per call until the RHI thread has executed everything. The stop site calls, in order:

1. `WaitForDispatch(command_list)`
2. `WaitForRhiThread(command_list)`
3. `WaitForTasks` (not hooked, always runs)
4. `FlushPipelineCaches()`
5. `FlushPendingDeletes(bool flush_deferred)`

`FlushPendingDeletes` itself calls the first two waits at its start (`+0x4A` and `+0x5F`). The stop exists only to free deleted resources and tidy the pipeline caches. It cost 1.9 to 2.9 ms per frame near the NPCs and was 100% RHI work.

The game's D3D12 `FlushPendingDeletes` keeps a released resource for more than three further calls before deleting it (two flags are set to 1 by the D3D12 init function at `0x21D99D0`). Waiting for the fence of the previous stop therefore covers every command that can still use a resource deleted now. The destructors that run there take the rename listener, descriptor heap and allocator locks, and the RHI buffer rename takes the same listener lock. The per-frame RHI callback inside it (vtable `+0x448`) is empty on D3D12. Pipeline cache consolidation, on the other hand, walks other threads' caches without a lock and needs a real stop, so it only runs in a full stop. `CreateRhiFence` creates a fence for a command list; its output is null when there is no RHI thread.

**What we do**

`render_thread_stop.hpp` hooks `WaitForDispatch`, `WaitForRhiThread`, `FlushPipelineCaches` and `FlushPendingDeletes`. It installs only if `render_target_wait` is installed, because it releases a held fence through `render_target_wait`'s original wait function on a zeroed pool stand-in with the held fence. Only return addresses from the stop site or the two inner `FlushPendingDeletes` calls can change behaviour. Every other caller of the four functions is forwarded untouched; a single "inside" flag is not enough for the inner waits because a destructor may legitimately flush.

The render-thread-only state holds the held fence from the previous skipped stop, whether the previous site pass was a full stop, the skipping flag, the stored command list, a count of skipped passes and an atomic `pipeline_created` flag. The `init_pipeline` event handler sets `pipeline_created` in both build types; new pipelines need a full stop for cache consolidation. The first pass is always a full stop because `previous_complete` starts false.

On `WaitForDispatch` at the stop site:

- Skip if the option is on, a fence is held or the previous pass was a full stop, no pipeline was created, and fewer than 240 passes have been skipped. Wait for and release the held fence, set `skipping`, store the command list, increment the skipped-pass count, set `previous_complete` false, and return without the original.
- Otherwise do a full stop: clear `skipping`, exchange `pipeline_created` to false before the original, call the original, and reset the skipped-pass count to 0.

On `WaitForRhiThread` at the stop site: if skipping, return. Otherwise call the original; the RHI thread is now idle, so release a held fence through the same wait and set `previous_complete` true.

On `FlushPipelineCaches` at the stop site: return if skipping, otherwise call the original.

On `FlushPendingDeletes` at the stop site: call the original always. Its two inner waits are dropped by return address while skipping. If skipping, create a new fence on the stored command list with `lock_fence` false and store it; a null result leaves the fence null and makes the next pass a full stop. Then clear `skipping`. The fence is created after the cleanup, so it covers every command recorded before this pass, and the next pass's cleanup waits for it first.

The two inner waits, recognized by the return addresses +0x4A and +0x5F, return without running the original only while skipping. On `destroy_device`, the hooks are removed, the state is reset, and a held fence is dropped without calling into the game because the device is being destroyed.

**Why it is safe**

- The checks above show the previous stop's fence covers the resources deleted in the current pass, the destructors take the same locks as the RHI path, the per-frame callback is empty on D3D12, and pipeline cache consolidation only ever runs in a full stop.
- `FlushPendingDeletes` still runs on every pass, so cleanup is not skipped. The new fence is created after it, and the next pass waits for that fence before deleting again.
- Only the stop site's return addresses and the two inner waits can skip work; other callers of all four functions run the original.
- A full stop happens on the first pass, after any pipeline creation, after 240 skipped passes, whenever no fence is held and the previous pass was not complete, and when there is no RHI thread (null fence). The option off always takes the full-stop path.
- `pipeline_created` is atomic because pipeline creation can happen on another thread. The held fence is released using the original wait function, never the hooked entry.
- Before installation, `ByteCheck` proves the `CreateRhiFence` returned-reference field; `ResolveCall` resolves the five stop-site calls and the two inner waits of `FlushPendingDeletes`; the stop-site and transition-function checks tie those targets to `CreateRhiFence`. A mismatch logs one warning and installs nothing.

**When it steps aside**

- Option off: `WaitForDispatch` and `WaitForRhiThread` take the full-stop path, `FlushPipelineCaches` and `FlushPendingDeletes` run normally, and a held fence is released by the wait.
- Any pipeline is created: next site pass is a full stop.
- 240 skipped passes have elapsed: next pass is a full stop.
- No fence and previous pass not complete: full stop.
- `render_target_wait` is not installed: this optimization does not install.
- Stop site pattern or resolved calls, FlushPendingDeletes inner wait calls, `CreateRhiFence` field check, transition fence call resolution or `.text` bounds fail: one warning, nothing installed.
- Failed detour install logs an error and clears all hook targets. On device destroy, the held fence is dropped and the state is reset.

**Measured effect**

- Stop cost: 1.9 to 2.9 ms per frame near the NPCs, all RHI work.
- Model without the stop (a calculation from a capture, not a measurement): frames above 16.67 ms fell from 29 to 65% of frames to 1 to 2%.
- A later capture with the option on had 14.8 ms frames.
- A separate A/B frame-time result for this change alone is not measured separately.

**Code**

- File: `src/games/fate-extra/render_thread_stop.hpp`
- Main functions: `HookWaitForDispatch`, `HookWaitForRhiThread`, `HookFlushPipelineCaches`, `HookFlushPendingDeletes`, `WaitForHeldFence`, `OnInitPipeline`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: stop site `0x227AF53` in the scene renderer `0x227A890`; `WaitForDispatch` `0x2E55500`; `WaitForRhiThread` `0x2E55710`; `WaitForTasks` `0x2E55B60` (not hooked); `FlushPipelineCaches` `0x2E37780`; `FlushPendingDeletes` `0x2E37160`; `CreateRhiFence` `0x2E49610`; D3D12 init function `0x21D99D0` (evidence)
- Setting: label `Skip Render Thread Stop`, key `SkipRenderThreadStop`

### Large Upload Pool

**What the game does**

The D3D12 upload allocator creates pool resources that hold CPU-written upload data. `CreatePool(allocator, minimum_size)` is called under the allocator's own critical section; its only caller is at `0x219C8B0`. The engine spreads upload data over several 8 MB pools, one resource each. When a dynamic buffer moves to another pool resource, its SRV points to a new D3D12 resource, so the Fast Buffer Updates fast path cannot apply and the slow ReShade/addon view path runs. The upload allocator is identified by fields: `uint32` at `+0x10` is 2 (upload heap), `+0x34` is `0x400000` (largest allocation), `+0x7C` is `0x100` (smallest block), and `+0x80` is the pool size, either `0x800000` or `0x4000000`.

With the option's 64 MB pools, the game deletes a block two frames after it becomes empty and creates it again when needed. `Cleanup(multi, uint64 lag)` at `0x2181850` deletes a block when it is completely free and `last_used + lag <= finished fence`. The game calls it with lag 2 every frame on the RHI thread (callers `0x21937E1` and `0x2193B41`), and with lag 0 inside an allocation (`0x217FACB`) and the device destructor (`0x217CBA2`). In fate27 there were 17 block creations on the RHI thread, 14 of 1.3 to 2 ms and three of 36 to 40 ms in frames of 47, 52 and 55 ms; fate25 had two (8.8 and 8.4 ms), fate24 and fate26 had none.

**What we do**

`upload_pool.hpp` hooks `CreatePool`. If the allocator is non-null and all four upload allocator fields match, it writes `0x4000000` (64 MB) at `+0x80` when the option is on, or `0x800000` (8 MB) when the option is off, then calls the original once with unchanged arguments and returns its result. The original derives the rest of the pool from that field.

It also hooks `Cleanup`. With the option on and the upload allocator, the hook enters the allocator's critical section at `+0x38`, then calls the original with lag `2^62` so it returns finished frees and deletes nothing. It counts the completely free blocks in the allocator's block array (`+0x88` pointer, `+0x90` count). A block is completely free when the list of its highest order (`+0xC0`) at `+0xA8`, `0x50` bytes per order, has `int32` at `+8` minus `int32` at `+0x34` equal to 1. With zero or one completely free block it leaves both the list and the blocks alone. Otherwise it enters the critical section of the completely free block with the lowest index, saves its `last_used` at `+0xB8`, sets it to `2^62`, calls the original with the real lag and restores `last_used`, then leaves both critical sections. The kept block cannot be deleted in that call, so its pointer stays valid even though its index may change as other blocks are deleted. Blocks exactly as the game would delete them still go; at most one emptied block stays, so at most 64 MB more system memory and no video memory. Both hooks are installed in one transaction and share the four-field allocator check.

The hooks must be installed at `init_device` because the engine creates its first pool soon after device creation; no later point works. They are removed at `destroy_device`. The allocator field needs no restoring. Existing pools are not changed, so the setting tooltip says that a change fully applies after a game restart.

**Why it is safe**

- Only the pool size field of the exact upload allocator is changed. All identifying fields are checked first; any other allocator only gets the original call.
- Before installation, `ByteCheck` lists prove the upload allocate, create pool and block start fields, and the call chain resolves `upload_allocate + 0x72` to multi allocate, its `+0x64` to block allocate, `+0xDC` to block inner, `+0x3A` to block start, multi allocate `+0x85` to `CreatePool`, and upload allocate `+0x5B` to `Cleanup` when it is present.
- The function already runs under the allocator's critical section, so writing the field there uses the existing lock.
- The original is called once with unchanged arguments and its result is returned. The engine derives allocation layout from the pool size field, so a larger pool only changes how many allocations share one resource.
- The cleanup hook keeps only a completely free block, so blocks in use are untouched. It holds the allocator's critical section and, for the kept block, the block's critical section in the same order as the original; the original enters both recursively. The lock order and restored `last_used` leave the block list and every block unchanged except for deletions the original already makes.
- The kept block exists only for the duration of the call: no block pointer or other state is retained between calls. With the option off, the hook calls only the original with unchanged arguments, so cleanup behaves as before.

**When it steps aside**

- Allocator is null or any of the four identifying fields differs: only the original runs, with unchanged arguments.
- Option off: future pools are created with 8 MB again; existing 64 MB pools stay in use until the engine frees them or the game restarts. Cleanup calls only the original and keeps no empty block.
- Upload allocate pattern, call chain or main field check failing: one warning, nothing installed. Cleanup pattern missing or its field check failing: one warning, the create pool hook still installs and Large Upload Pool works as before without keeping a block.
- Non-D3D12 device or failed detour install: nothing installed.
- Device destroy removes both hooks. The pool size field left on the allocator is not restored; it is rewritten on the next pool creation.

**Measured effect**

- Buffer view updates on the fast path rose from about 60% to practically 100%.
- Measured cost of buffer view updates fell from about 1.5 to 1.9 ms per frame to 0.5 to 0.6 ms per frame on the RHI thread.
- 0 check failures in the buffer view check that ran during measurement.
- Expected from keeping one empty block: the repeated 36-40 ms upload block creations in cutscenes disappear; the first creation of a block remains.

**Code**

- File: `src/games/fate-extra/upload_pool.hpp`
- Main functions: `IsUploadAllocator`, `HookCreatePool`, `HookCleanup`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x21854E0` (`CreatePool`; only caller at `0x219C8B0`), `0x2181850` (`Cleanup`; callers `0x21937E1`, `0x2193B41`, `0x217FACB`, `0x217CBA2`)
- Setting: label `Large Upload Pool`, key `LargeUploadPool`

### Skip Hidden Skeletons

**What the game does**

Engine 4.27 has a built-in deferred skeletal dynamic data path behind the cvar `r.DeferSkeletalDynamicDataUpdateUntilGDME`, off by default. When the render-thread value is 1, the skeleton update is marked pending instead of uploaded immediately. The update runs when the mesh is first gathered for drawing by the main view, shadows or a scene capture, before its elements are collected. The cvar data holds the game-thread value at `+0` and the render-thread value at `+4`. In a baseline capture, 58 of 226 skinned mesh updates per frame were for meshes drawn nowhere, representing 120 of 875 bone uploads.

**What we do**

`skeleton_updates.hpp` does not install a function hook. It uses the shared cvar scan and render-thread write in `console_variable.hpp` and finds a unique byte pattern at RVA `0x3965262`. The `mov rax, [rip + disp32]` at match `+6` has its displacement at `+9` and its next instruction at `+13`; the resolved address is the main module's pointer to the cvar data. At scan time it checks that the target lies inside the main module image, that the pointer is non-null, and that both `int32` values are 0 or 1. It remembers the original render-thread value.

`ApplySetting` writes the render-thread value (`values[1]`) with `std::atomic_ref<int32_t>` relaxed only when it differs from the wanted value: 1 when the option is on, the original value when the option is off. It never writes the game-thread value at `+0`. `ApplySetting` runs once at install and once per present on the owning device through the addon's `OnPresent` handler. On `destroy_device`, the original render-thread value is restored.

**Why it is safe**

- This uses the engine's own supported deferred update path instead of changing game code. Pending updates are still run by the draw path, which checks the mesh's own flag rather than the cvar, so turning the option off live is safe.
- The cvar pointer and both shadow values are validated before use. The game-thread value is never written.
- All incoming and outgoing values are 0 or 1. On device destroy the original value is restored.
- Expected from the engine code, not observed in a test: when a character is drawn again after several skipped updates, the engine uses the current bones as the previous ones, so its motion vectors can lack the animation part for one frame.

**When it steps aside**

- Option off: writes the original render-thread value through the same once-per-present check.
- Pattern missing, main module unavailable, decoded target outside the image, null cvar data pointer, or a value other than 0 or 1: one warning, setting hidden, cvar untouched.
- Non-D3D12 device: nothing installed.
- Present from another device: ignored.
- Device destroy restores the original render-thread value.

**Measured effect**

- Baseline: 58 of 226 skinned mesh updates per frame were for meshes drawn nowhere, representing 120 of 875 bone uploads.
- About 8% fewer skeleton uploads while standing near the NPCs.
- About 25% fewer skeleton uploads while running.

**Code**

- Files: `src/games/fate-extra/skeleton_updates.hpp`, `src/games/fate-extra/console_variable.hpp`
- Main functions: `ApplySetting`, `OnPresent`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: pattern at `0x3965262` in the render-thread skeleton update path (`UpdateDynamicData_RenderThread` is at `0x3965090`)
- Setting: label `Skip Hidden Skeletons`, key `SkipHiddenSkeletons`

### Keep Scene Texture Size

**What the game does**

The dialogue portrait is a scene capture that needs a 1400x1440 scene buffer while the main view needs 1280x720. `FSceneRenderTargets::ComputeDesiredSize` at RVA `0x2532470` resizes the shared scene render textures to the largest request of the last 3 frames, so they grow when a portrait appears and shrink when it disappears. Each resize releases them and every unused pool texture, and recreates all in one frame: when a portrait appears, about 404 MB and 25 ms of creation (40 to 42 ms frames); when it disappears, about 275 MB and 20 ms of creation (35 to 36 ms frames). The engine's own setting `r.SceneRenderTargetResizeMethod` (0 = requested size, 1 = screen, 2 = grow only) is read only there, from its render thread value.

**What we do**

`scene_texture_size.hpp` does not install a function hook. It uses the shared cvar scan and render-thread write in `console_variable.hpp` and finds a unique byte pattern at RVA `0x253259e`. The `mov rcx, [rip + disp32]` at match `+0` has its displacement at `+3` and its next instruction at `+7`; the resolved address is the main module's pointer to the cvar data. At scan time it checks that the target lies inside the main module image, that the pointer is non-null, and that both `int32` values are 0, 1 or 2. It remembers the original render-thread value.

`ApplySetting` writes the render-thread value (`values[1]`) with `std::atomic_ref<int32_t>` relaxed only when it differs from the wanted value: 2 when the option is on, the original value when the option is off. It never writes the game-thread value at `+0`. `ApplySetting` runs once at install and once per present on the owning device through the addon's `OnPresent` handler. On `destroy_device`, the original render-thread value is restored.

**Why it is safe**

- This uses the engine's own grow-only resize mode instead of changing game code. The shared scene textures stay at the largest size requested, while the view rect still follows the current size.
- The cvar pointer and both shadow values are validated before use. The game-thread value is never written.
- All incoming and outgoing values are 0, 1 or 2. On device destroy the original value is restored.
- Limits: the first portrait of a session still stutters once, and so does a later larger size. The textures stay large after lowering the render scale or resolution, until the option is turned off or the game restarts. Turning the option off live restores the requested-size behaviour and causes one more resize.

**When it steps aside**

- Option off: writes the original render-thread value through the same once-per-present check.
- Pattern missing, main module unavailable, decoded target outside the image, null cvar data pointer, or a value outside 0..2: one warning, setting hidden, cvar untouched.
- Non-D3D12 device: nothing installed.
- Present from another device: ignored.
- Device destroy restores the original render-thread value.

**Measured effect**

- The user confirmed the portrait stutter is gone.
- Baseline evidence: a portrait appearing costs about 404 MB and 25 ms of creation (40 to 42 ms frames); a portrait disappearing costs about 275 MB and 20 ms of creation (35 to 36 ms frames).

**Code**

- Files: `src/games/fate-extra/scene_texture_size.hpp`, `src/games/fate-extra/console_variable.hpp`
- Main functions: `ApplySetting`, `OnPresent`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: pattern at `0x253259e`; `ComputeDesiredSize` at `0x2532470`
- Setting: label `Keep Scene Texture Size`, key `KeepSceneTextureSize`

The larger scene texture size exposed a rounding bug in the game's occlusion depth shader; see [Correct Occlusion Depth](#correct-occlusion-depth).

### Pool Lighting Textures

**What the game does**

At a battle start, one frame took 98.4 ms in a capture. The render thread created 64 volumetric lightmap textures in that frame, about 0.32 ms each (~21 ms total), as committed resources. Textures the engine places in its own read-only texture pool cost 0.01 to 0.05 ms each. The pool allocation function at RVA `0x2180E30` rejects these lighting textures only because their descriptor has the unordered-access flag; its heaps hold non-render-target textures, which includes unordered-access textures.

**What we do**

`lighting_textures.hpp` finds seven unique byte patterns and installs one batch of detours for the two layer texture creators and the allocation function. The layer texture creators are at RVAs `0x387F670` and `0x387FBA0`. Both create the texture synchronously on the render thread, so each hook sets a thread-local flag around the original and restores its previous value. In the allocation hook at RVA `0x2180E30`, when the option is on, the flag is set, the feature is not disabled, the resource is a 3D texture, its flags are exactly `ALLOW_UNORDERED_ACCESS`, its sample count is 1 and its clear value is null, the hook repeats the original pooled read-only texture path instead of creating a committed resource. It uses four called-only functions found by pattern: pool allocate at `0x2180040`, create placed resource at `0x21B0620`, reset location at `0x21AC440` and set location resource at `0x21C1040`. Allocation info and placement use the existing pool allocator and heaps.

When pool allocation succeeds, the hook writes the location fields and calls set location resource, releases the temporary heap reference and returns the create result. If resource allocation info returns `UINT64_MAX`, if pool allocate returns `0xFFFFFFFF` (too large for the pool) or if create placed resource fails, the heap reference is released, the descriptor alignment is restored to 0 and the original function is called unchanged. A failed resource allocation info or create placed resource logs one warning and disables pooling until the process ends; pool allocation returning `0xFFFFFFFF` falls back without disabling. The option is live and affects textures created later.

**Why it is safe**

- Only 3D textures created inside the two layer texture creators with exactly the unordered-access flag, sample count 1 and no clear value are pooled. All other textures get the original call unchanged.
- Before installation, `ByteCheck` proves 12 fields of the allocation function and the calls at `+0x56`, `+0x145`, `+0x194` and `+0x1CA` resolve to reset location, pool allocate, create placed resource and set location resource.
- The pool placement uses the same allocator, allocation info, location fields and heap release path as the engine's read-only pooled textures. The engine frees these like its other pooled textures (location type 2 with that allocator) after the GPU is done with them.
- The textures are either filled from initial data or bricks are copied into them before use, and unused bricks are never addressed, so memory that is not zeroed is fine.
- A pool allocation that is too large falls back to the original without disabling pooling. A failed resource allocation or placement logs one warning and disables the feature until the process exits, while the original still allocates the texture.
- Turning the option off live sends textures created later through the original unchanged. Textures already placed stay in the pool until the engine frees them.
- Limits: helps only when a map with this lighting loads; portraits and render targets are not affected.

**When it steps aside**

- Option off: textures created later go through the original allocation path unchanged.
- Not inside either layer texture creator, not a 3D texture, flags other than exactly `ALLOW_UNORDERED_ACCESS`, sample count not 1, or a non-null clear value: only the original runs.
- Pool allocate returns `0xFFFFFFFF`: releases any heap reference, resets alignment to 0 and calls the original without disabling.
- Resource allocation info returns `UINT64_MAX` or create placed resource fails: one warning, pooling disabled until the process ends, original called.
- Main module `.text` unavailable, any of the seven patterns missing, a field or call check failing, non-D3D12 device, or failed detour install: one warning or error, nothing installed.
- Device destroy removes the hooks and needs no cleanup of already placed textures. Pattern targets are kept for the next device.

**Measured effect**

- Battle start frame: 98.4 ms to 71.8 ms between two captures.
- Texture creation: 20.5 ms to 3.6 ms; 69 textures pooled and 0 not pooled.
- The rest of the frame difference is partly capture load.
- Limits: helps only when a map with this lighting loads; portraits and render targets are not affected.

**Code**

- File: `src/games/fate-extra/lighting_textures.hpp`
- Main functions: `HookCreateLayerTextureA`, `HookCreateLayerTextureB`, `HookAllocateTexture`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: layer texture A `0x387F670`; layer texture B `0x387FBA0`; allocate texture `0x2180E30`; pool allocate `0x2180040` (called only); create placed resource `0x21B0620` (called only); reset location `0x21AC440` (called only); set location resource `0x21C1040` (called only)
- Setting: label `Pool Lighting Textures`, key `PoolLightingTextures`

### Split Object Setup

**What the game does**

`FPrimitiveSceneInfo::CacheMeshDrawCommands` at RVA `0x25316e0` computes `ceil(count / 64)` groups and calls `ParallelFor` at RVA `0x2512e10` with a 24-byte work item. `ParallelFor` copies the item, calls the worker at RVA `0x2520cc0(item, index)` for every index on task threads and on the calling thread, and returns only when all calls finished. The worker handles objects `[index * 64, min(index * 64 + 64, count))`. With up to 64 objects it is one call on the render thread. Workers already run concurrently in the original for larger counts: each draw list has its own critical section (`scene + 0xB8`, stride `0x28`). In the fate25 baseline the battle start is one 72.9 ms frame; about 5 ms on the render thread goes to caching draw commands for new objects in groups of 64 on one core.

**What we do**

`split_object_setup.hpp` finds both functions by unique byte pattern. Before installation, `ByteCheck` lists prove six fields of the worker (groups of 64, count, group limit, object list and index) and two fields of `ParallelFor`, and `ResolveCall` proves that the calls at `ParallelFor + 0x2EE` and `ParallelFor + 0x415` both resolve to the worker. It then installs detours for `ParallelFor` and the worker.

The work item layout is `void* scene`, `void** objects`, `int32_t count`, `int32_t padding`, 24 bytes, with compile-time checks of its size and offsets. `HookParallelFor` calls the original unchanged unless the option is on, `item` and `item->objects` are non-null, `count > 4`, and `group_count == (count + 63) / 64`. Then `group_size = clamp((count + 7) / 8, 4, 64)`. A group size of 64 uses the original grouping. Otherwise the hook claims the single split slot with an atomic flag, publishes `split_group_size`, then publishes `split_objects = item->objects` with release ordering, and calls the original with `(count + group_size - 1) / group_size` groups, the same item and flags. After the original returns it clears `split_objects` and then the flag. If the claim fails, the original runs with the original group count.

`HookWorker` reads `split_objects` with acquire ordering. If it is non-null and equals `item->objects` (the original `ParallelFor` copies the item, so the item address differs but the objects pointer matches), it builds a local `WorkItem` `{scene, objects + index * group_size, min(group_size, count - index * group_size), 0}` and calls the original worker with it and index 0; a count of 0 or less does nothing. Otherwise it calls the original worker with the same arguments. The worker hook uses no locks, allocation or logging. No other engine state is touched; the split path creates at most 8 groups.

In Tracy builds, `HookParallelFor` has a `Set up objects` zone with text `<count> objects, <groups> groups`, including when the original path is used.

**Why it is safe**

- Each object is still processed once by the same original worker function with the same scene, objects array and object count; only the way the object range is divided between worker calls changes. Every call receives objects `[start, start + min(group_size, count - start))`, and the union of the calls is the original `[0, count)`.
- The single slot is claimed by one `ParallelFor` call at a time. Writing `split_group_size` before the release store of `split_objects` and reading `split_objects` with acquire makes sure a worker sees the matching group size. `ParallelFor` returns only after all worker calls finish, so the slot is cleared after no worker can read it. A failed claim falls back to the original grouping.
- The worker hook compares `item->objects`, not the item address, because `ParallelFor` passes a copy of the work item.
- Only `ParallelFor` and its worker are hooked; no other engine state is touched.

**When it steps aside**

- Option off: the original `ParallelFor` runs unchanged with the original group count.
- Null item or objects, `count <= 4`, or `group_count` not equal to `(count + 63) / 64`: original grouping.
- Computed group size 64, or another call holds the split slot: original grouping.
- Main module `.text` unavailable, either pattern missing, a worker or `ParallelFor` field check failing, or either call not resolving to the worker: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed.
- Device destroy removes both hooks; pattern targets are kept for the next device.

**Measured effect**

- Fate26: 155 objects in 8 groups took 0.54 ms, before about 5 ms for this work.
- Baseline: battle start frame 72.9 ms in fate25, about 5 ms of it caching draw commands for new objects on the render thread.

**Code**

- File: `src/games/fate-extra/split_object_setup.hpp`
- Main functions: `HookParallelFor`, `HookWorker`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `FPrimitiveSceneInfo::CacheMeshDrawCommands` `0x25316e0`; `ParallelFor` `0x2512e10`; worker `0x2520cc0`; worker and `ParallelFor` field checks; worker call sites at `ParallelFor + 0x2EE` and `ParallelFor + 0x415`
- Setting: label `Split Object Setup`, key `SplitObjectSetup`

### Spread Battle Loading

**What the game does**

At a battle start or area load, the engine does several heavy steps in one game tick. In the fate26 capture the battle start frame took 73.3 ms: the game started the battle (~17 ms game thread), captured the sky light (~23 ms render thread), showed the battle map (7.5 ms game thread, ~15-20 ms render thread) and drew. The world is hidden behind the "BATTLE START" screen during these steps. The sky capture and the map streaming are work lists that the game retries on the next tick: a time-limited sky capture leaves its list for next time, and a map part that is still visible keeps its state so `UpdateLevelStreaming` tries again next tick.

**What we do**

`spread_loading.hpp` finds all four functions and the four allowed call sites by unique byte patterns. Before installation, `ByteCheck` proves the UWorld streaming level list and count in the first engine-tick call, the `HideMap` fields (world level slot, visible bit and streaming level slot), `ResolveCall` resolves each allowed call site to its function, the three globals in `CaptureSky` at `+0x1F`, `+0x177` and `+0x1AC` are resolved with `ResolveRelative` (the recapture-every-frame variable and the two capture list counts), and the flag at `engine_tick_update_maps + 2` resolves inside the image. It installs one batch of detours:

- `WaitForFrame` (`UEngine::UpdateTimeAndHandleMaxTickRate`, RVA `0x3a33120`): calls the original, then stores the thread id and `tick_start = now`, sets `tick_active`, clears `sky_ran` and `sky_waiting`, increments `tick_number` and drops map delay entries not seen for more than 2 ticks. The time is taken after the original returned, so the frame limiter's sleep is not counted as tick time.
- `CaptureSky` (RVA `0x354ef10`): delays the call (returns without the original) only when the return address is the engine tick call site, a capture list has work (first or second count > 0), the recapture-every-frame variable is 0, the tick is at least 8 ms old and fewer than 3 sky delays have happened. A delay increments the sky delay count and sets `sky_waiting`. Otherwise it remembers both counts, calls the original, resets the sky delay count and sets `sky_ran` when a count went down while work was pending.
- `UpdateMaps` (`UWorld::UpdateLevelStreaming`, RVA `0x3a89f90`): saves `map_delay_allowed`, sets it to whether the return address is one of the two allowed call sites (engine tick or viewport draw), calls the original and restores the saved value. Nesting works because the old value is restored, and callers that wait for a map, such as `FlushLevelStreaming`, are never delayed.
- `HideMap` (`UWorld::RemoveFromWorld`, RVA `0x3a802b0`, called from the map state machine `0x36d6c00` at `0x36d6d5d` for a part that is being hidden; `world + 0xD8` is the part being hidden; bit `0x20` of `level + 0x1F4` is visible): delays the call only when map delaying is allowed, the return address is the allowed call site, the level is non-null, bit `0x20` of `level + 0x1F4` is set (still visible), `world + 0xD0` is null, `world + 0xD8` is not this level (not already in progress), the tick is heavy or sky work ran or is waiting, and this level was delayed fewer than 4 times. A delay increments the level's count and returns without the original. Otherwise it forgets the level's count and calls the original with `time_limited` unchanged.

The `CaptureSky`, `UpdateMaps` and `HideMap` hooks first check for option off, a different thread or no tick yet and call only the original in those cases; option off also clears the delay state, so a step waiting for a delay simply runs on its next call. Without a stored tick start and matching thread id, including the first call of the process and other threads, only the original runs. Apart from the two delay conditions above, the original is called exactly once with unchanged arguments; if in doubt, it is called.

In Tracy builds, a `Capture sky` zone surrounds the original capture when pending, a `Hide map part` zone with text `delayed N, time limited 0/1` surrounds every original `HideMap` call, and messages `Sky capture delayed` and `Map part delayed` are sent for each delay. These exist only under `FATE_EXTRA_TRACY`.

**Why it is safe**

- Both delayed steps are work lists the game itself retries next frame. A delayed sky capture leaves its list untouched; a delayed map part leaves its state unchanged so `UpdateLevelStreaming` tries again next tick. `time_limited` is passed on unchanged.
- Skipping happens only for the exact allowed call sites. Other callers, nested `UpdateMaps` calls and callers that wait for a map keep the original behaviour.
- Delay limits (3 for the sky capture, 4 for a map part) bound the number of skipped ticks. Map delay entries are dropped after 2 unseen ticks, so a reused level pointer cannot inherit an old count.
- Option off clears the delay state and runs only the original, so turning it off while a step waits lets the next call run. Without a stored tick start or on another thread, only the original runs.
- Limits: total work is the same or slightly more; a map part can stay visible up to a few frames longer, and a sky light can appear up to a few frames later.

**When it steps aside**

- Option off: clears the delay counters and calls only the original.
- Not on the game thread that ran `WaitForFrame`, or no tick stored yet: calls only the original.
- `CaptureSky`: return address not the allowed one, no pending capture work, recapture-every-frame variable not 0, tick under 8 ms, or already 3 sky delays: original runs.
- `HideMap`: delaying not allowed, return address not the allowed one, null level, bit `0x20` (visible) not set, `world + 0xD0` not null, `world + 0xD8` is this level, tick not heavy and no sky work ran or waits, or level already delayed 4 times: original runs and the level's count is forgotten.
- Main module `.text` unavailable, any of the eight patterns missing, a call-site target or field check failing, or a capture sky global resolving outside the image: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes all four hooks, resets the runtime state and keeps the targets for the next device.

**Measured effect**

- Baseline: battle start frame 73.3 ms in fate26.
- Fate27: the 73.3 ms frame became 46, 24 and 16 ms.
- Expected: three frames of about 25-40 ms.

**Code**

- File: `src/games/fate-extra/spread_loading.hpp`
- Main functions: `HookWaitForFrame`, `HookCaptureSky`, `HookUpdateMaps`, `HookHideMap`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `WaitForFrame` `0x3a33120`; `CaptureSky` `0x354ef10`; `HideMap` (`UWorld::RemoveFromWorld`) `0x3a802b0`; `UpdateMaps` `0x3a89f90`; capture sky internal checks at `+0x1F`, `+0x177`, `+0x1AC`; allowed call sites: engine tick to `CaptureSky`, engine tick to `UpdateMaps`, viewport draw to `UpdateMaps`, map state update (`0x36d6c00`) to `HideMap`
- Setting: label `Spread Battle Loading`, key `SpreadBattleLoading`

### Add Lighting Part First

**What the game does**

The baked light data of all map parts is found through the active lighting part: the first level in `world + 0x138` / `world + 0x140` with bit 0 of `level + 0x1F4` set (the lighting part) and bit 5 set (visible); the lookup function is `0x36e3420`. The game adds the lighting part after the big parts, so those parts are built without light data, and `OnLevelAddedToWorld` (`0x25c4690`) then rebuilds everything (`RebuildLighting`, `0x36eb0f0`). At battle entry fate36 had BIG at 3.6244-3.6337 then the lighting part then a 5.9 ms rebuild; fate38 had small, BIG at 3.5654-3.5739 then the lighting part then an 8.7 ms rebuild. The render thread's second build took 11.4 ms in fate36 and 20.4 ms in fate38. At battle end the field parts return over about 45 frames, the lighting part arrives near the end, and the rebuild takes 13.2 ms on the main thread in fate37 (5.6431) and 21.9 ms in fate39 (4.5552, with our counting), plus 20-30 ms on the render thread in one frame.

`UpdateLevelStreaming` (`0x3a89f90`) raises the int32 lock counter at `world + 0xB8`, walks the pending part list at `world + 0x98` (8-byte pointers, int32 count at `world + 0xA0`, null entries allowed) from the last entry to the first, and lowers the lock again. While it is raised, additions and removals are only noted or set to null. The part holding the slot at `world + 0xD0` is always the first unfinished part in list order. Search in the list is linear (`0x3a7fbc0`, `0x3a6b100`); the order (priority at `+0xB4`, then pointer) is only used to place a new entry.

**What we do**

`lighting_part_first.hpp` has no detour. `spread_loading::HookUpdateMaps` calls `MoveLightingPartFirst(world)` directly before every original `state.update_maps(world)` call (engine tick, viewport draw and every flush caller) when the option is on. It returns without changing anything when `world` is null, `world + 0xD0` is not null (a part is being added and must stay the first), the int32 lock counter at `world + 0xB8` is not 0, the list at `world + 0x98` is null or its count at `world + 0xA0` is below 2, or any level in `world + 0x138` / `world + 0x140` has bits 0 and 5 both set in `level + 0x1F4` (an active lighting part).

Otherwise it walks the list from the last entry to the first and finds the coming lighting part: a streaming level `s` whose state byte `s + 0xB8` is 4 or 5, target byte `s + 0xB9` is 3, loaded level `*(s + 0x128)` is non-null, and that level has bit 0 set and bit 5 clear in `level + 0x1F4`. When two qualify, the one nearer to the end wins. If it is not already the last entry, `std::rotate` moves that pointer to the last place and shifts the entries behind it one place down on the same memory: no allocation, the count stays the same and every other relative order stays unchanged. The engine's own loop then adds the lighting part first and all other parts after it, so the slot holder is again the first unfinished part in list order.

In Tracy builds a move sends the message `Lighting part moved first: <level name>`.

**Why it is safe**

- Ordering the engine's own list uses the engine's loop and streaming states; nothing is refused or retried by the hook. The slot rule stays intact, so a flush cannot end with a part left out.
- The list is changed only while the lock is lowered, the slot is free and no lighting part is active, so the engine is not walking the list and no part is half added.
- The move keeps the count and every other relative order; the search is linear and a moved entry can only change the order of later work, never lose a part.
- Only proven fields of the list and streaming entries are read and only the pointer list is written, and only when all conditions hold. Option off or any failed condition leaves the list untouched.
- Before enabling, `CheckPatterns` checks the `HideMap` and `UpdateLevelStreaming` fields, the streaming level fields, the resolved calls from `RebuildLighting + 0xAF` to the light-volume function and its `+0x7A` to the world traversal, the `UpdateLevelStreaming + 0x9D` call to the streaming-level function, and the lighting world fields. A mismatch logs one warning, sets `available` false, hides the setting and leaves Spread Battle Loading installed.
- Risk: the lighting part's actors start before the other parts' actors. The order already differs between fate36 and fate38, but scripts depending on it cannot be ruled out from the code.

**When it steps aside**

- Option off: `HookUpdateMaps` calls only the original, list untouched.
- Null `world`, slot `world + 0xD0` busy, lock `world + 0xB8` not 0, list null or count below 2, an active lighting part exists (bits 0 and 5 set), no coming lighting part (no entry with current state 4 or 5, target state 3, loaded level with bit 0 set and bit 5 clear), or the coming lighting part is already last: nothing moved, no message.
- Spread Battle Loading off or off-tick: still called before the original; it does not depend on that option.
- No detour or device state of its own; when `available` is false, `MoveLightingPartFirst` returns without changes and the setting is hidden. If Spread Battle Loading is not installed, `HookUpdateMaps` is not installed and the setting is hidden.

**Measured effect**

- Not measured yet after the repair.
- The earlier build of this option (M85, `728a2b4d4`) broke battle entry: 5 parts were turned away in fate40 and `FlushLevelStreaming` ended with the big battle part left out, so the battle map was missing for about 0.1 s (field hidden 3.7578, flush over 3.7654, big part starts 3.7702, visible about 3.86). M86 orders the engine's list instead and refuses nothing.
- Baselines: at battle entry the lighting rebuild costs 5.9 ms (fate36) and 8.7 ms (fate38) on the main thread, with a second render-thread build of 11.4 ms and 20.4 ms. At battle end the rebuild costs 13.2 ms (fate37) and 21.9 ms (fate39) on the main thread plus 20-30 ms on the render thread in one frame.
- Expected: at entry about 3-5 ms less on the main thread and 8-10 ms less on the render thread (upper estimate). At battle end the gain is uncertain and can be up to the whole 13-22 ms main-thread and 20-30 ms render-thread rebuild frame, but only if the lighting part is loaded before the big field parts begin (load finishes were seen at 5.4447 and 5.5208 in fate37, so probably only part of it is removed).

**Code**

- Files: `src/games/fate-extra/lighting_part_first.hpp`; call in `spread_loading.hpp`; `options.hpp`, `addon.cpp`
- Main functions: `MoveLightingPartFirst`; `spread_loading::HookUpdateMaps`
- Target RVAs: active lighting lookup `0x36e3420`; `UpdateLevelStreaming` `0x3a89f90`; pending list `+0x98` / `+0xa0`; lock `+0xb8`; world slot `+0xd0`; world levels `+0x138` / `+0x140`; streaming state bytes `+0xb8` / `+0xb9`; loaded level `+0x128`; level flags `+0x1F4` bits 0 and 5; linear search `0x3a7fbc0`, `0x3a6b100`
- Setting: label `Add Lighting Part First`, key `AddLightingPartFirst`

### Delay Battle Start

**What the game does**

At a battle start where the characters load through the manager's job queue, `URecBattleLoadManager` runs loading jobs on the game thread. `RunJobs` takes the last job from the job array at manager `+0xB0` (count `int32` at `+0xB8`), copies it to the stack, runs it, subtracts its time from the remaining budget at `+0xC0` and repeats while the budget is positive and jobs remain. The manager tick at `0x17d7ae0` refills the budget from `+0xC4`. The last character loading job spawns the character (~4 ms) and finishes with `FinishLoad`, which calls the bound "loaded" callback that starts the battle (8.6 ms). Earlier loads' callbacks cost about 0.1 ms. In fate27 the battle start frame took 46 ms. The game only uses this queue when the "character files are loaded" callback takes the job path; battles that create the characters directly do not call `RunJobs`, so this optimization does not act in them.

**What we do**

`delay_battle_start.hpp` finds `FinishLoad`, `RunJobs`, `AddJob`, `MakeDelegate` and two call sites by unique byte patterns. Before installation, `ByteCheck` proves the `RunJobs` fields (running flag and remaining job count) and the `MakeDelegate` fields (delegate pointer and size); `ResolveCall` resolves the call at the AddJob call site `+0x20` to `AddJob`, the call at the FinishLoad call site `+0x05` to `FinishLoad` with allowed return address `match + 0x0A`, and the call at `+0x12` to `MakeDelegate` inside `.text`. It installs detours for `RunJobs` and `FinishLoad`.

The `RunJobs` hook saves `current_manager`, sets it and the thread id to the current call, runs the original, and restores both, so nested calls restore correctly. The `FinishLoad` hook reads `_ReturnAddress()` directly and delays only when the option is on, the return address is the allowed one, `current_manager` is non-null, the thread id matches, the running flag byte at manager `+0xC8` is 1 and the job count at `+0xB8` is 0 (no other job waits). It zeroes a 16-byte stack delegate and calls `MakeDelegate(delegate, loader, finish_load_address)`. `finish_load_address` is the game address of `FinishLoad`, kept in its own field because the hook trampoline overwrites `state.finish_load`. When the delegate's weak object pointer is non-null, it calls `AddJob(current_manager, loader, delegate)`, which takes over the delegate, sets the float budget at manager `+0xC0` to 0 so the job loop stops after this job, remembers the loader pointer, sends the Tracy message, and returns without calling the original. If the delegate's pointer is null, the original `FinishLoad` runs. The next manager tick refills the budget and runs the delayed job; its return address is not the allowed one, so `FinishLoad` goes straight to the original and clears the remembered loader. At most one delay happens per load. Otherwise the original runs unchanged. All state is game thread only; there are no locks, and fields are accessed with `memcpy`.

In Tracy builds, a `Finish character load` zone surrounds every original `FinishLoad` call with text `delayed 0/1`, and the delay sends the message `Battle start delayed`.

**Why it is safe**

- The game already runs `FinishLoad` from a delegate in its asynchronous mode, and the manager tick refills the budget to run queued jobs. Skipping the original only passes the same `FinishLoad` and loader through that existing job queue one frame later.
- The manager's job count is 0 at that point, so no other job waits; setting the budget to 0 stops the loop after the current job. `AddJob` copies the delegate into the manager's job array, so the stack delegate is not used after the hook returns.
- A new loader is spawned for every request and can start only once, so nothing overwrites its character between the delay and the next tick.
- The delayed call has a different return address, so it cannot be delayed again. Turning the option off while a job waits is harmless because the game runs it on the next tick.
- If the delegate's pointer is null, the original runs immediately.

**When it steps aside**

- Option off: calls only the original.
- Return address not the allowed one, no active `RunJobs` call, other thread, or manager running flag/count not 1/0: calls only the original.
- Delegate pointer null: calls the original `FinishLoad`.
- Main module `.text` unavailable, any of the five patterns missing, or a call-target or field check failing: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes both hooks, resets the runtime state and keeps the pattern targets for the next device.

**Measured effect**

- Fate28: 45.7 -> 44.3 ms worst battle start frame; delayed start ran 6.1 ms later, no visual error seen.
- Baseline: 46 ms worst battle start frame in fate27.
- Expected: about 46 -> 40 ms plus one extra short frame.
- Limit: the last character can exist for one frame before the battle sets it up.
- Limit: only acts when the game loads the characters through its own job queue; after Create Battle Characters One By One was removed, normal battles that create the characters directly do not delay the start.

**Code**

- File: `src/games/fate-extra/delay_battle_start.hpp`
- Main functions: `HookRunJobs`, `HookFinishLoad`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `RunJobs` `0x17d9040`; `FinishLoad` `0x17c5a00`; `AddJob` `0x179e3d0` (called only); `MakeDelegate` `0xd83f30` (called only); manager tick `0x17d7ae0` (evidence); `LoadCharacter` `0x17ae260` with the `FinishLoad` call at `0x17ae95c` (return address `0x17ae961`, evidence)
- Setting: label `Delay Battle Start`, key `DelayBattleStart`

### Batch Lighting Updates

**What the game does**

At a battle start, the script calls `HideActorAndVisibleLevel` for the old map and then `ShowActorAndVisibleLevel` for the battle map. Each ends in `UWorld::PropagateLightingScenarioChange` (`RebuildLighting`), which rebuilds the whole world: for every level it releases and inits its light volumes, runs every component's virtual at `vt + 0x540`, and at the end calls `vt + 0x90` of the streaming manager (`0x356a970 -> 0x39ccc20 -> 0x39ce900`), which throws away the texture streaming data of every level and adds them again. The next tick processes every actor of every level again (`0x39c9290`). Each update was sent for one object. The two calls give the render thread 282 updates with one object each (~7-9 ms); one batch of 155 objects took 0.53 ms. A third rebuild runs two frames later when the battle map is added (157 single updates). Same in fate26 and fate27. Every path that draws the world first calls `UWorld::SendAllEndOfFrameUpdates` (`SendRenderState`), which sends the frame's render state.

The request callers are `HideMap` (`0x17bce7d`, clears bit 0 of `level + 0x1F4` first), `ShowActors` (`0x17d0844`, sets bit 0 first), scene `OnLevelAdded` (`0x25c46a8`, after `AddToWorld` finished: bit 5 and `Init` are already done, so the added part is already active) and scene `OnLevelRemoved` (`0x25c4788`). What a rebuild computes depends only on the active lighting level (the first level in `world + 0x138`/`+0x140` with bits 0 and 5 of `+0x1F4`), its data pointer (`level + 0x1E0`) and whether light volumes are present. At 3.2249 in fate42 the battle lighting part is added (first of 10 parts) and requests a rebuild, which runs at once (5.3 ms); the other parts then bring the light volumes. At 3.3240 the old field lighting part is removed; `ShowActors` has just put its bit 0 back, so the scene requests another rebuild although that part lit nothing since 3.2249. The active level and data are the same as at 3.2249. Its cost is 8.3 ms on the main thread, 1629 objects removed and added again in 9.3 ms on the render thread, then 11.6 ms texture streaming in the same tick (5.7 ms of that in `0x39ce7c0`, a linear search in the list of pending objects; other captures 0-1.2 ms).

**What we do**

`lighting_updates.hpp` finds `RebuildLighting`, `UpdateScene`, `StartBattle` and `SendRenderState` by unique byte patterns and installs detours for them. For Rebuild Only Changed Lighting it also runs the patterns, field checks and resolved call checks described in that section. No HideMap pattern is used. `StartBattle` only increments an atomic `battle_starts` counter and calls the original; the counter is never reset, and Create Textures Early reads it to know when a battle starts.

Every `RebuildLighting` request is held until the frame's render state is sent. When Batch Lighting Updates is on, the hook first reads the lighting state through `ReadLightingState(world)` (`{volumes, active_level, active_data}`): if the world has an entry and the active level or data differs, it sets the entry's `lighting_changed` flag. It then merges the request: with nothing pending, or the same world already pending, `pending_world` is set to the world and the thread id recorded, and the original is not called; the same world already pending sends the message `Lighting rebuild merged`. If another world is pending, this world's rebuild runs immediately through `RunRebuild` and the pending world stays. A pending world is only compared by pointer, never dereferenced; the stored active level and data pointers are also only compared, never dereferenced. With the option off, a pending rebuild of the same world is cleared and sends `Lighting rebuild skipped`, then `RunRebuild` calls the original at once.

In the `SendRenderState` hook, when `pending_world` is non-null, equals the world passed in and the thread is the recorded one, the pending world is cleared and the request is either dropped or rebuilt. If Rebuild Only Changed Lighting is on and available, the world has an entry, neither `mixed` nor `lighting_changed` is set, and the current three values equal the entry, the request is dropped with the message `Lighting rebuild not needed`. Otherwise `RunRebuild` rebuilds the world as before. A sampled entry starts with `lighting_changed` set, so a request is only dropped against a recorded rebuild. The original `SendRenderState` then runs; when the option was just turned off, the pending request still runs here. The `game_thread_id` is recorded and, when Rebuild Only Changed Lighting is available, `SampleLightVolumes` samples the lighting state at frame end. A `SendRenderState` of another world or on another thread only calls the original and leaves the pending request pending.

`RunRebuild` calls the original only when Batch Lighting Updates is off or another rebuild is already batching (nested); it erases the world's entry in that case because the rebuild was not recorded. Otherwise it sets the thread id, sets `batch_world` to the world and clears `batch_component`, then calls the original `RebuildLighting`. In the `UpdateScene` hook, when a batch is active, the call is on the same thread, `scenes` is null, the component is non-null and the component's world pointer at `+0xA8` equals `batch_world`, the hook remembers the component without calling the original. After the original rebuild returns, `RunRebuild` compares the new lighting state with the entry (volumes decide whether kept components are rebuilt, see Rebuild Only Changed Lighting), stores the new entry with both flags false, clears `kept`, clears the batch state, and calls the original `UpdateScene(component, null)` once for the remembered component. With `scenes` null, `UpdateScene` sends one "update all scene objects" command for the scene of the component's world, so one call covers every component of the rebuild. All state is game thread only, no locks.

In Tracy builds, a `Rebuild lighting` zone surrounds the original rebuild in `RunRebuild` with text `<n> updates batched, <k> objects kept, <r> rebuilt, <x> not drawn, light volumes <before> -> <after>, mixed <0/1>, active <same|changed>`, where `<k>` is the number of objects set aside before the check, also when they are rebuilt after all, `<x>` counts components skipped because Remove Hidden Objects Early is on and they have no scene proxy, and `active changed` means the active level or data differed at a sample or request since the last rebuild (or the world had no entry and now has an active level or data). Requests send `Lighting rebuild merged` or `Lighting rebuild not needed`, the option-off path sends `Lighting rebuild skipped`, and a light volume change within a frame sends `Light volumes changed during a frame: <a> -> <b> by <frame end|object update>`.

**Why it is safe**

- The engine's normal path for changed components (end-of-frame updates) also destroys and creates render state without an update in between.
- The update command handles removed and added objects together, and every scene draw sends it anyway.
- Lights release their static shadow map between the two updates, but lights are removed by their own render command, and destroying a light component does the same without an update.
- Components cannot be freed during the rebuild.
- Render commands sent between keep their order.
- Every request is held until the frame's render state is sent, when all parts are in place and nothing has been drawn in between. A request is replaced or merged by later requests of the same world, and the pending world runs at the end of the frame before the world is drawn, so the newer world state is always used. A pending world is only compared by pointer; only the world passed as the current argument is ever passed to the rebuild.
- A request is dropped only when the current lighting state equals the state recorded by the last rebuild, with no volume sample mixed and no active level or data change since (including any observed at a request before merging), so a rebuild would compute the same state. A sampled entry starts with `lighting_changed` set, so a sample cannot make a request look unchanged.
- An unrecorded rebuild (option off or nested) erases the world's entry, so a later request is not dropped against a rebuild that did not record its state.
- Objects can be drawn without their "part visible" command after a rebuild: the rebuild at 3.3240 in fate42 recreated the objects of parts visible for 80 ms and the pictures after it are complete.

**When it steps aside**

- Batch Lighting Updates off: every `RebuildLighting` runs `RunRebuild` at once and erases the world's entry. A request already pending still runs at the next `SendRenderState` of the same world and thread, unless the Rebuild Only Changed Lighting drop rule applies. With Rebuild Only Changed Lighting also off, it always runs.
- Rebuild Only Changed Lighting off: pending requests are not dropped; unchanged objects are not kept.
- Another world is pending when a request arrives: this world's rebuild runs immediately and the pending world stays pending.
- `SendRenderState` with another world pending, a null pending world, or on another thread: only the original runs; the pending rebuild stays pending.
- Drop rule fails (no entry for the world, `mixed` or `lighting_changed` set, or any of volumes, active level, active data differs from the entry): `RunRebuild` runs as before.
- Nested `RunRebuild` (a batch is already active): only the original runs and the world's entry is erased.
- `UpdateScene` not matching an active batch: only the original runs.
- Main module `.text` unavailable or any of the main patterns missing: one warning, nothing installed. If the Rebuild Only Changed Lighting patterns, fields or call checks fail, one warning is logged and Batch Lighting Updates still installs as before.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes all hooks, resets the runtime state and keeps the pattern targets for the next device.

**Measured effect**

- Not measured separately. With Batch Lighting Updates, Rebuild Only Changed Lighting, Parallel Material Updates and Keep Atlas Room active together: battle entry slowest frame 80.7 ms (fate44) -> 77.1 ms (fate46), battle end slowest frame 80.4 ms (fate43) -> 50.3 ms (fate47). One trace each, Tracy overhead included. This is the effect of these changes together, not of one alone.
- Fate38/fate39 (Create Battle Characters One By One, since removed, was active in these measurements): the HideMap rebuild merge works. Entry ticks changed from one 80.5 ms tick to 45.2 + 46.9 + 18.4 + 60.1 ms. The screen gap at entry did not get better (79 -> 83 ms, then 53 ms): the main thread was spread, but the render thread is the limit, busy about 80 ms in both traces (scene update 29, volumetric lightmap 9-11, first draw of the new objects 15-20, light octree 5). The 60.1 ms entry tick was one Present blocked for 40.8 ms on the RHI thread with no CPU use; it looks like the known outside-program/driver block (~40 ms), but fate38 has no context switch data so it is not provable, and it was not seen in fate36/37/39.
- Baseline (fate42): the request at 3.2249 (battle lighting part added, first of 10 parts) runs at once, 5.3 ms. The request at 3.3240 (old field lighting part removed, active level and data the same as at 3.2249) costs 8.3 ms main, 1629 objects removed and added again in 9.3 ms on the render thread, then 11.6 ms texture streaming (5.7 ms in `0x39ce7c0`).
- Battle-end return: screen gaps 45 -> 62 and 82 -> 83 ms, then 5 x 19-28 ms, not better. The lighting rebuild on return still took 21.9 ms on the main thread (part of it our own counting) plus about 30 ms on the render thread.
- Lighting counts (lookups, unique per LOD): entry 625 same / 450 changed; late entry rebuild 1171 same / 0 changed, active map same (a completely useless 17-21 ms frame); end 739 same / 58 changed; end return 6276 same / 7295 changed, 3582 components. These counts led to Rebuild Only Changed Lighting.
- Baseline (fate36/fate37): lighting rebuilds at battle entry take 5.2 ms (`HideActorAndVisibleLevel`), 5.9 ms (`FlushLevelStreaming` map add) and 6.5 ms (four frames later), recreating 3651, 4980 and 3031 static components. At battle end a rebuild of 2358 components takes 13 ms on the main thread and about 20 ms on the render thread.
- Earlier version (deferral inside `StartBattle` only), fate29: worst battle start frame 44.3 -> 36.7 ms, next frame 23.4 -> 22.1 ms; object update work about 9 -> 2.3 ms; one rebuild skipped; 1882 + 1620 updates sent as one each; no visual error seen.
- Earlier baseline: 44.3 ms worst battle start frame in fate28; 282 + 157 single object updates per battle start; one batch of 155 objects took 0.53 ms.

**Code**

- File: `src/games/fate-extra/lighting_updates.hpp`
- Main functions: `HookStartBattle`, `HookRebuildLighting`, `HookSendRenderState`, `HookUpdateScene`, `RunRebuild`, `ReadLightingState`, `SampleLightVolumes`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `RebuildLighting` `0x36eb0f0`; `UpdateScene` `0x34ceae0`; `StartBattle` `0x17c42e0`; `SendRenderState` `0x36d0f50`
- Setting: label `Batch Lighting Updates`, key `BatchLightingUpdates`

### Rebuild Only Changed Lighting

**What the game does**

During a batched rebuild, `RebuildLighting` calls a virtual function on every component of the world; for static mesh components that is `RebuildComponent`. `RebuildComponent` destroys and recreates plain static mesh scene proxies, about 75% of the rebuild. The component's existing scene proxy at `+0x4D8` holds the baked light data pointers it was created with, and `LightDataLookup` (`UStaticMeshComponent::GetMeshMapBuildData`) returns the light data the game would use now. In fate38/fate39, 625 of 1075, 1171 of 1171 and 6276 of 13571 light data lookups returned the same result as before. Light volumes also choose an object's shader variant when it enters the scene, and the active lighting level and its data pointer select the lighting state; all three can change with map part requests.

**What we do**

`lighting_updates.hpp` adds patterns for `RebuildComponent` (`0x2ecfeb0`, whole-function form, with the `UpdateScene` call at `+0x24`), `CreateProxy` (`0x39a1c70`, `E8` at `+0x73` to `ProxyConstructor` `0x3999050`; `ProxyConstructor +0x36` gives the proxy vtable `0x5286478` and `+0x40` gives the LOD array offset `4C 8D B6 D0 01 00 00`), the `LightDataLookup` call site (`0x39980d8`) and `ADD_TO_SCENE_PATTERN`. Before installation, `ByteCheck` lists prove the `CreateProxy`, proxy constructor, LOD constructor, rebuild-lighting light-volume and lighting-world fields; `ResolveCall` resolves the `RebuildComponent` call to `UpdateScene`, the `CreateProxy` call to the proxy constructor, the proxy constructor call at `+0x4DC` to the LOD constructor, the `RebuildLighting + 0xAF` call to the light-volume function and its `+0x7A` to the world traversal, and the `LightDataLookup` call site; the proxy vtable is resolved from its constructor with `ResolveRelative`. The `LightDataLookup` call site must lie at the LOD constructor `+0x118`. The old Tracy-only `LightDataLookup` hook, `LIGHT_DATA_LOOKUP_PATTERN`, `LightDataKey`, `LightDataKeyHash`, all `light_data_*` state, the mutex and map, `GetActiveMap` and `last_active_map` are removed. Keeping unchanged components needs a batched rebuild, so that part needs Batch Lighting Updates; the drop rule acts on requests that Batch Lighting Updates held.

`HookRebuildComponent` calls the original unless the option is on, a batch is active, the thread matches, the component's world at `+0xA8` equals `batch_world`, and `LightDataUnchanged` returns true. In that case the component is appended to `state.kept` and the original is skipped. When Remove Hidden Objects Early is on, a component in the active batch with no scene proxy at `+0x4D8` returns before this check without being added to `kept`, independent of this option.

`LightDataUnchanged(component)` asks the game what it would use now and compares it with the existing proxy's light data pointers:

- `*(component + 0x0)` vtable slot `+0x6E8` must be `CreateProxy`; other classes (instanced meshes, landscape) rebuild as before.
- The proxy at `component + 0x4D8` must be non-null and its vtable must be the proxy vtable.
- `lod_data = *(component + 0x578)`, `lod_count = int32(component + 0x580)`, stride `0x90`; proxy infos `*(proxy + 0x1D0)`, `info_count = int32(proxy + 0x1D8)`, stride `0x90`; `min_lod = int32(proxy + 0x754)`. If `lod_count > 0 && min_lod > 0`, return false.
- `mode = byte(component + 0x2BB)`; `share = byte(*(proxy + 0x1C0) + 0x5C) != 0 || byte(component + 0x538) != 0`.
- For every info `i`, expected is three null pointers. If `mode != 2`, `i < lod_count`, and `LightDataLookup(component, lod_data + i * 0x90, true)` returns data, expected becomes that data's `+0x00`, `+0x08` and `+0x30`. Then if `i > 0`, `share` is set, `lod_count > 0`, and the LOD 0 lookup `LightDataLookup(component, lod_data, true)` returns data (done once per component), expected becomes that data's three pointers instead, matching the game's constructor `0x3997fc0`. The info holds them at `+0x10`, `+0x18` and `+0x20`; any difference returns false, all equal returns true.

Light volumes choose an object's shader variant when it enters the scene, so an object may only be kept if that choice has not changed since it entered. `ReadLightingState(world)` does one pass over the level array at `world + 0x138` and count at `world + 0x140`, skipping null levels, and returns `{volumes, active_level, active_data}`: bit 0 is set when any level's `+0x140` volume is non-null with byte `+0x08` non-zero, bit 1 is the same for `+0x148`; the active level is the first such level whose byte `+0x1F4` has bits 0 and 5 (`0x21`) set, and the active data is its pointer at `+0x1E0`. A map keyed by world stores `{volumes, active_level, active_data, mixed, lighting_changed}`; an unknown world sampled inserts the current three with `mixed` false and `lighting_changed` true, because only `RunRebuild` records a finished rebuild; a known world whose volumes differ sets `mixed`, whose active level or data differs sets `lighting_changed`, and a mixed entry stays mixed. `SampleLightVolumes` returns before reading the levels once both `mixed` and `lighting_changed` are already set. The stored active level and data pointers are only compared, never dereferenced later. `SampleLightVolumes(world)` runs in `HookSendRenderState` after the original (where `game_thread_id` is set) and in `HookUpdateScene` when a call passes on unbatched with a non-null component world on the game thread, whether the option is on or not. In `HookRebuildLighting` with Batch Lighting Updates on, every request reads the current state first and sets `lighting_changed` if the active level or data differs from the entry, before merging or queueing the request. In `RunRebuild`, after the original returns and while `batch_world` is still set, the new state is compared by volumes: if the world is unknown, mixed, or its volumes differ, the original `RebuildComponent` is called for every kept component. Then the entry is set to the current three values with both flags false and `kept` is cleared. `RunRebuild`'s early return (Batch Lighting Updates off or nested) erases the world's entry because that rebuild was not recorded. The rule for kept components depends only on volumes, not on `lighting_changed`. In `HookSendRenderState`, a pending request is dropped before `RunRebuild` when this option is on and available, the world has an entry, neither flag is set, and the current three values equal the entry; the message is `Lighting rebuild not needed`.

In Tracy builds the `Rebuild lighting` zone text is `<n> updates batched, <k> objects kept, <r> rebuilt, <x> not drawn, light volumes <before> -> <after>, mixed <0/1>, active <same|changed>`, where `<k>` is the number of objects set aside before the check, also when they are rebuilt after all; `<x>` counts components skipped because Remove Hidden Objects Early is on and they have no scene proxy; `r` counts original `RebuildComponent` calls during the batch. If one of the new patterns or checks fails, one warning says Rebuild Only Changed Lighting is unavailable, the file keeps working as before without it (`RebuildComponent` is not hooked), and `state.keep_unchanged_available` hides the setting.

**Why it is safe**

- Nothing is remembered about objects. The existing proxy already holds the light data pointers it was made with, and the game's own lookup is asked what it would use now for every LOD, including the shared LOD 0 fallback. Keeping an object is only allowed when every pointer is equal, so a rebuild would make an equivalent object.
- Only plain static mesh components whose `CreateProxy` vtable slot and proxy vtable match are considered; a missing proxy, `min_lod > 0` with LODs, or any other class returns false and rebuilds as before.
- Light volumes select the shader variant of cached draws, so they are sampled whenever objects enter the scene and at the end of every batch. If they changed, were mixed, or the world is unknown, every kept component runs through the original `RebuildComponent` once inside the batch. `lighting_changed` does not affect that rule.
- A pending request is dropped only when none of volumes, active level or active data changed since the last recorded rebuild, no volume sample was mixed, and the entry came from `RunRebuild` (a sampled entry starts with `lighting_changed` set), so running it would leave the same lighting state; the entry's active level and data pointers are only compared, never dereferenced.
- `kept` is cleared after each batch and on device destroy; the light volume map and `game_thread_id` are cleared on destroy. `kept` keeps its vector capacity. Unrecorded rebuilds erase the world's entry, and recorded rebuilds store both flags false.

**When it steps aside**

- Option off, Batch Lighting Updates off (no `batch_world`), another thread, or another world: calls only the original `RebuildComponent`.
- Component vtable slot is not `CreateProxy`, proxy is null or has another vtable, `lod_count > 0 && min_lod > 0`, or any LOD light data pointer differs: calls only the original.
- Light volumes unknown, mixed, or changed at the end of the batch: every kept component is rebuilt through the original before the batch ends.
- Drop rule fails (no entry, `mixed`, `lighting_changed`, or any of volumes, active level, active data differs): the pending request runs through `RunRebuild` as before.
- Main module `.text` unavailable or any of the new patterns, field or call checks failing: one warning, Rebuild Only Changed Lighting unavailable, `keep_unchanged_available` false, Batch Lighting Updates still installs. Other `lighting_updates` main patterns failing: the existing warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook, clears kept objects, the volume map and the thread id, and keeps pattern targets for the next device.

**Measured effect**

- Not measured separately. With Batch Lighting Updates, Rebuild Only Changed Lighting, Parallel Material Updates and Keep Atlas Room active together: battle entry slowest frame 80.7 ms (fate44) -> 77.1 ms (fate46), battle end slowest frame 80.4 ms (fate43) -> 50.3 ms (fate47). One trace each, Tracy overhead included. This is the effect of these changes together, not of one alone.
- Fate46 rebuild: 3365 rebuilt, 1392 kept, 5.95 ms.
- Baseline (fate42): the 3.3240 rebuild after removing the old field lighting part, with active level and data the same as at 3.2249, costs 8.3 ms main, 1629 objects removed and added again in 9.3 ms on the render thread, then 11.6 ms texture streaming.
- Baseline (fate38/fate39): 75% of a rebuild is destroying and creating plain static mesh objects. Light data lookups: entry 625 same / 450 changed; late entry rebuild 1171 same / 0 changed, active map same (a completely useless 17-21 ms frame); end 739 same / 58 changed; end return 6276 same / 7295 changed, 3582 components, 21.9 ms main (part of it our own counting) plus about 30 ms render.
- Expected: objects whose baked light data pointers did not change are left in place, removing their destroy/create work; any object that would get other light data or a changed light volume state is rebuilt as before, and an unchanged pending rebuild is dropped.
- Limits: needs Batch Lighting Updates; everything other than plain static meshes (instanced meshes, landscape, lights) and components with `min_lod > 0` are rebuilt as before.

**Code**

- Files: `src/games/fate-extra/lighting_updates.hpp`; edits to `options.hpp`, `addon.cpp`
- Main functions: `LightDataUnchanged`, `ReadLightingState`, `SampleLightVolumes`, `HookRebuildLighting`, `HookRebuildComponent`, `HookSendRenderState`, `HookUpdateScene`, `RunRebuild`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs (reference): `RebuildComponent` `0x2ecfeb0`; `CreateProxy` `0x39a1c70`; `ProxyConstructor` `0x3999050`; proxy vtable `0x5286478` (resolved from the displacement at `ProxyConstructor +0x36`); LOD offset bytes at `ProxyConstructor +0x40`; `LightDataLookup` `0x353aed0` (called, not hooked) with call site `0x39980d8`
- Setting: label `Rebuild Only Changed Lighting`, key `RebuildOnlyChangedLighting`

### Remove Hidden Objects Early

**What the game does**

In fate46 the field parts are hidden at 3.6785-3.6797. Their 3266 objects leave the render scene only at 3.7356, in one 12.79 ms scene update (7.5 ms of it removal) that the whole frame waits for; the render thread is idle for about 24 ms before that. Hiding an actor only marks its components (`MarkRenderStateDirty`, `0x34B4420`, sets bit `0x20` at component `+0x88`); the marks are worked off at the end of the tick by `0x34A9D60`.

**What we do**

`hidden_objects.hpp` hooks `0x17BCB00` (`HideActorAndVisibleLevel`, the native body; its only caller is the script entry `0x1A73D20`) and calls the original first. It returns unless the option is on, `streaming_level` is non-null, and `lighting_updates` is installed with a non-null `update_scene` and `rebuild_component_code`. The level is `[streaming_level + 0x128]`, and a null level returns.

It collects components from the level's actors (pointer array at `level + 0x98`, int32 count at `level + 0xA0`, entries can be null). For each actor, its components are a TSet at `actor + 0x1A0`: element array pointer at `+0x00`, elements 0x10 bytes with the component pointer first; allocation bits have an int32 bit count at `+0x28` and words at the heap pointer `+0x20` when it is non-null, otherwise inline at `+0x10`; only slots whose bit is set are valid. A component is taken only if it is non-null, `(byte[+0x88] & 0x23) == 0x23` (registered, has render state, render state dirty), `(byte[+0x8B] & 0x30) == 0x20` (the game marked it for its game thread list), and its vtable slot `+0x540` equals one of three functions: `lighting_updates::state.rebuild_component_code` (static mesh), the instanced mesh rebuild override (`0x367EC50`), or the hierarchical instanced mesh rebuild override (`0x3643FA0`). The two overrides are each found by one unique pattern; a missing one only leaves its family to the game's own pass and logs one warning, it does not disable the feature.

The `+0x8B` bits mark the game's two lists: `0x10` is the parallel list and `0x20` the game thread list. `RequiresGameThreadEndOfFrameRecreate` (vtable `+0x390`) returns true for every primitive component (`0x882D90` is `mov al,1; ret`), so `MarkRenderStateDirty` always puts these components on the game thread list, mark `0x20`. The first version checked `0x10` and matched 0 objects in fate48.

If none are found the hook returns. Otherwise it runs `0x34A9D60` on all of them in a plain loop on the game thread (no `ParallelFor`, because the game itself recreates these components on the game thread only), then calls `lighting_updates::state.update_scene(component, nullptr)` once with the first component. The component vector is kept in `State` and cleared (keeping capacity); it is used on the game thread only.

During a batched lighting rebuild, `HookRebuildComponent` also skips a component with no scene proxy (pointer at `+0x4D8` is null) without adding it to `kept` when the option is on, independent of Rebuild Only Changed Lighting. Such an object is not drawn; its last `CreateRenderState` made no proxy, the lighting change does not decide that, and any change that would make it drawable marks it dirty, so the game's end-of-tick pass creates it.

The game's end-of-tick pass still visits these components, finds the dirty bit cleared and does nothing. If a part is shown again in the same tick, the game marks it dirty again.

In Tracy builds, a `Remove hidden objects early` zone surrounds this part with the text `<n> objects of <m> changed`, where `<m>` counts components with `(byte[+0x88] & 0x23) == 0x23` before the mark and class filters.

**Why it is safe**

- Only components with the dirty bits (`(byte[+0x88] & 0x23) == 0x23`), the game's own game thread list mark (`(byte[+0x8B] & 0x30) == 0x20`) and a matching `+0x540` rebuild override (static mesh, instanced mesh or hierarchical instanced mesh) are handled; the parallel list mark (`0x10`) is not used, and characters, effects and lights stay with the game's own end-of-tick pass.
- The game itself recreates these components on the game thread only, so a plain loop on the game thread matches its own execution model; no `ParallelFor` is used.
- The scene update goes through the `lighting_updates` trampoline directly (`state.update_scene(component, nullptr)`), not `HookUpdateScene`, because no object is created here and the light sampling is not wanted.
- The game's end-of-tick pass still visits these components and finds the dirty bit cleared, so it does nothing; if a part is shown again in the same tick, the game marks it dirty again.
- During a batched rebuild, a component with no scene proxy at `+0x4D8` was not drawn; its last `CreateRenderState` made no proxy, and the lighting change does not decide that. Rebuilding it would only add work for an object that is not drawn. Any change that would make it drawable marks it dirty, so the game's end-of-tick pass creates it. The skip does not depend on Rebuild Only Changed Lighting.
- `lighting_updates::OnInitDevice` is registered before this hook's, so its scan targets exist when this hook installs. `0x17BCD20` is not hooked (`map_part_stats.hpp` hooks it).
- Before installation, `ByteCheck` lists prove the actor list fields in the function reached from `HideActorAndVisibleLevel + 0x5E`, the component TSet fields reached through `spread_loading::state.hide_map_code + 0x1A5` and `+0xED`, the end-of-tick mark fields and the `+0x540` rebuild slot call in the `RebuildLighting` code. It also needs `lighting_updates::state.rebuild_component_code` from Rebuild Only Changed Lighting. If that is empty, a main pattern is missing or a field check fails, one warning is logged and the feature is unavailable; no hook is installed. If the instanced or hierarchical instanced mesh pattern is missing, one warning is logged for that pattern and only that family stays with the game's own end-of-tick pass; the feature still installs.

**When it steps aside**

- Option off, `streaming_level` null, `lighting_updates` not installed, or `update_scene`/`rebuild_component_code` null: calls only the original.
- Level null, actors null or count <= 0, or no matching component: returns.
- Component mark is `0x10` (parallel list) instead of `0x20` (game thread list), no dirty bits, or `+0x540` matches none of the three rebuild overrides (including a family whose pattern was missing): skipped.
- During a batched rebuild with the option on, a component with no scene proxy at `+0x4D8`: returns without rebuilding and without adding it to `kept`.
- Main pattern missing, a field check failing or `lighting_updates::state.rebuild_component_code` empty: one warning, feature unavailable. Instanced or hierarchical instanced mesh pattern missing: one warning for that pattern, that family stays with the game's end-of-tick pass, and the feature still installs.
- Non-D3D12 device or failed detour install: nothing is installed. Device destroy removes the hook.

**Measured effect**

- Fate48: the first version checked the parallel list mark `0x10` and matched 0 objects in every call; the end-of-tick scene update still removed 3266 objects in 12.56 ms. Battle-entry slowest frame was 77.1 ms (fate46) -> 72.7 ms, not because of this feature. Fate50, repaired version: slowest entry frame 72.7 -> 64.8 ms; 3046 objects leave at the switch; end-of-tick update 12.56 -> 3.02 ms; Rebuild lighting 5.65 -> 3.44 ms; about 1.7 ms of early work on the main thread.
- Baseline (fate46): the field parts are hidden at 3.6785-3.6797; their 3266 objects leave the render scene only at 3.7356 in one 12.79 ms scene update (7.5 ms of it removal) that the whole frame waits for; the render thread is idle for about 24 ms before that.

**Code**

- Files: `src/games/fate-extra/hidden_objects.hpp`; `rebuild_component_code` and the no-proxy skip in `HookRebuildComponent` in `src/games/fate-extra/lighting_updates.hpp`; include and device events in `src/games/fate-extra/addon.cpp`
- Main functions: `HookHideActorAndVisibleLevel`, `HookRebuildComponent` (in `lighting_updates.hpp`), `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x17BCB00` (`HideActorAndVisibleLevel`, hooked; only caller `0x1A73D20`); `0x34A9D60` (apply a component's pending render changes, called); `0x367EC50` (instanced mesh rebuild override, compared by address); `0x3643FA0` (hierarchical instanced mesh rebuild override, compared by address); vtable slot `+0x540`; scene proxy field `+0x4D8`
- Setting: label `Remove Hidden Objects Early`, key `RemoveHiddenObjectsEarly`

### Spread Memory Cleanup

**What the game does**

At battle end a full garbage collection runs in one tick of about 63 ms, about 51 ms of it in the collection: mark 8 ms, unhash 12.3 ms, purge 21.4 ms, table shrink 10.9 ms and trim 4 ms. `UEngine::ForceGarbageCollection(engine, full)` sets the elapsed time at engine `+0xA48` and, when `full` is true, sets the full flag at engine `+0xA4C`; it then starts the cleanup. The script path `ScriptCleanup` (`0x184c530`) loads the engine, sets `full = true` and tail-jumps into it, so its return address is not usable. The level call site `0x3a8a115` also passes `full = true`; travel and loading callers (`0x35923d0`, `0x10534f0`) pass it too. The exact requester in the traced battle end was not proven.

**What we do**

`memory_cleanup.hpp` finds `RequestCleanup` (`UEngine::ForceGarbageCollection`) at `0x3a1e3a0`, `ScriptCleanup` at `0x184c530` and the level call site at `0x3a8a115` by unique byte patterns. `ResolveCall` requires the `E9` at `ScriptCleanup + 0x09` and the `E8` at the level call site `+0x12` both to target `RequestCleanup`, and sets the allowed return address to the level call site `+ 0x17`. A mismatch logs one warning and installs nothing. It hooks `RequestCleanup` and `ScriptCleanup`.

The `ScriptCleanup` hook sets a flag while its original runs and restores the previous value afterwards. The `RequestCleanup` hook calls the original with `full = false` instead of `true` when the option is on, `full` is true, and the call came from `ScriptCleanup` or its return address is the allowed level call-site return address. Everything else, including non-full calls and travel and loading callers, passes `full` unchanged.

In Tracy builds the hook sends the message `Memory cleanup spread` when it changed the request, and `Full memory cleanup requested` when a full request passes unchanged.

**Why it is safe**

- With `full = false` the engine sets only the elapsed time (`+0xA48`) and starts a normal cleanup on the next tick; if the full flag at `+0xA4C` was already set by someone else it stays set.
- Unhash and purge then run at 2 ms per tick (`gc.TimePerFrame`), the path the engine uses for its timed cleanups.
- Travel and loading callers (`0x35923d0`, `0x10534f0`) therefore stay full.
- The script path tail-jumps into `RequestCleanup`, so the flag and the separate hook cover it without relying on the unusable return address.

**When it steps aside**

- Option off: both hooks call only the original.
- `full` is false: the original runs with `false` and nothing changes.
- Any other caller (not `ScriptCleanup` and not the allowed level return address), including travel and loading: a full request passes unchanged.
- Main module `.text` unavailable, a pattern missing or not unique, or a call-target check failing: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes both hooks and clears the flag; the pattern targets are kept for the next device.

**Measured effect**

- Fate39 (M79-M81 active): the battle-end cleanup tick fell from 63.0 to 18.8 ms. Cleanup on the main thread fell from about 51 to 6.2 ms, of which 2.1 ms is the executable's python37 plugin; no slow purge ticks followed.
- Baseline (fate36/fate37): the full garbage collection takes about 51 ms of the 63 ms tick at battle end: mark 8 ms, unhash 12.3 ms, purge 21.4 ms, table shrink 10.9 ms and trim 4 ms. Unhash and purge run at 2 ms per tick when spread.

**Code**

- File: `src/games/fate-extra/memory_cleanup.hpp`
- Main functions: `HookRequestCleanup`, `HookScriptCleanup`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x3a1e3a0` (`UEngine::ForceGarbageCollection`), `0x184c530` (`ScriptCleanup`), level call site at `0x3a8a115` (allowed return address `0x3a8a12c`)
- Setting: label `Spread Memory Cleanup`, key `SpreadMemoryCleanup`

### Hold Memory Cleanup In Cutscenes

**What the game does**

`UEngine::ConditionalCollectGarbage` at RVA `0x3A15C20` (one caller, `UWorld::Tick` at `0x36D6088`) takes the engine pointer and returns nothing. It runs: (1) if the full flag at `engine + 0xA4C` is set, a full cleanup at once; (2) adds the frame time to elapsed at `engine + 0xA48`; (3) if byte `engine + 0xA4D` is set, clears it and does nothing this frame; (4) if elapsed is over the interval, runs the cleanup and resets elapsed to 0; (5) otherwise continues a pending purge. Byte `+0xA4D` is the engine's own `DelayGarbageCollection` (`0x3A196E0` writes 1). Elapsed keeps counting while delayed, so the cleanup starts in the first frame after the hold. `ForceGarbageCollection` at `0x3A1E3A0` sets elapsed to interval + 1; requests come from the game's own scripts and level changes and must not be held. The interval getter at `0x3A1F6B0` is `float(uint8_t* engine)`, called at `+0x2A` of the timer part.

In fate52 the timed cleanup ran with reason `timer`, 61.1 s after the last one: 16.8 ms in one tick, then 34 purge steps, 73.3 ms in total. It returned 272 MB while 13 GB were free. In fate51 it fell into the cutscene; in fate52 it ran 11 s after it. A cutscene longer than 60 s always contains one.

**What we do**

`memory_cleanup.hpp` adds `ConditionalCleanup` at `0x3A15C20` and the interval getter resolved from the `E8` at `cleanup_timer + 0x2A`; the timer pattern must lie at `conditional_cleanup + 0xF2`, and the call at `request_cleanup + 0x10` must resolve to the same interval getter. `HookConditionalCleanup` off the game thread only calls the original; on the game thread it always calls the original too, after deciding whether to set the delay byte. There it reads elapsed at `+0xA48` and the full flag at `+0xA4C` before the original. It holds only on frames where the timer is due (`elapsed + 1 > interval`), the option is on, a cutscene is active, no cleanup request is pending, the full flag is 0, the interval is positive, the hold has lasted under 180 s and `GlobalMemoryStatusEx` reports at least 2 GB each of available physical and page-file memory. Memory is asked only when all other conditions say hold; a failed query means no hold. On a hold it sets `engine[0xA4D] = 1` and then calls the original. After the original, if elapsed is lower than before, a cleanup ran and the pending request flag is cleared. `HookRequestCleanup` sets the pending request flag for every request on the game thread. After 180 s or too little memory, no new hold starts until the cutscene was inactive once. `cutscene_state.hpp` refreshes `active` once per game tick before the engine tick and also ends it when the cutscene wrapper object is gone. Only frames where the timer is due are delayed; a purge that is already running continues.

The option `Hold Memory Cleanup In Cutscenes` in `Performance`, default on, applies live and is visible when `memory_cleanup::state.hold_available` is set. In Tracy builds the hook sends `Memory cleanup held` once at the start of a hold, `Memory cleanup hold ended | <scene end/time/memory/request/option> | <s> s` at its end, and plots `Memory cleanup held` 0 or 1 when it changes. Release builds contain none of this.

**Why it is safe**

- Only the engine's own one-frame delay byte `+0xA4D` is used, and only while a timed cleanup is due in a cutscene. The engine clears the byte itself, elapsed keeps counting, and the cleanup runs in the first frame after the scene ends, the option is turned off, a request arrives, the hold reaches 180 s or memory runs low.
- `ForceGarbageCollection` requests from scripts and level changes, and a set full flag `+0xA4C`, are never held; the pending request flag makes the next tick run them.
- A purge that is already running continues, because the delay is only set when the timer is due.
- Memory is checked with `GlobalMemoryStatusEx` only after the option, cutscene, request, full flag, interval and due checks pass. Fewer than 2 GB of available physical or page-file memory, or a failed query, gives no hold. After 180 s or low memory, no new hold starts until the cutscene was inactive once, so the hold does not flip on and off.
- Off the game thread all hooks call only the original. Device destroy removes the hooks and resets the hold state; scan targets are kept for the next device.

**When it steps aside**

- Option off: no hold; the next frame runs the original cleanup.
- Not the game thread: all three hooks call only the original.
- Request pending, full flag set, interval 0 or negative, timer not due, hold over 180 s, memory below 2 GB or query failed: no hold this frame.
- After 180 s or too little memory: no new hold until the cutscene was inactive once.
- Main module `.text` unavailable, an existing cleanup pattern missing or not unique, or its call checks failing: one warning, Spread Memory Cleanup and Hold Memory Cleanup In Cutscenes unavailable, nothing installed.
- Conditional cleanup or timer pattern missing or not unique, timer not at `conditional_cleanup + 0xF2`, the interval getter call unresolved, or the calls at `cleanup_timer + 0x2A` and `request_cleanup + 0x10` not resolving to the same function: one warning, `hold_available` false, existing hooks install as before.
- `cutscene_state.hpp` needs `game_objects::Initialize`; if game objects are unavailable, one warning logs Hold Memory Cleanup In Cutscenes and Slow Event Scripts In Cutscenes unavailable.
- Non-D3D12 device or failed detour install: error logged, nothing installed, hold state cleared. Device destroy removes the hooks and resets the hold state.

**Measured effect**

- Still not confirmed in the game. Fate53 contains no memory cleanup and no hold at all, because the 60 s timer did not come due during the capture (about 30 s). Needs a capture in which the timer comes due during a cutscene.
- Evidence: fate52 timed cleanup with reason `timer` 61.1 s after the last one, 16.8 ms in one tick then 34 purge steps, 73.3 ms total, returned 272 MB while 13 GB were free; fate51 fell into the cutscene, fate52 ran 11 s after it. A cutscene longer than 60 s always contains one.
- Success in the trace: no `Memory cleanup start` with reason `timer` between `Cutscene started` and `Cutscene ended`; `Memory cleanup held` message and plot around the cutscene, and the cleanup starts in the first frame after the scene ends. In game: same picture and timing in cutscenes with the toggle on and off; cleanup after the cutscene may take longer once.

**Code**

- Files: `src/games/fate-extra/memory_cleanup.hpp`; `cutscene_state.hpp` for `state.active`; option in `options.hpp`; registration in `addon.cpp`; call in `game_tick.hpp`
- Main functions: `HookConditionalCleanup`, `HookRequestCleanup`, `HookScriptCleanup`, `OnInitDevice`, `OnDestroyDevice`; `cutscene_state.hpp`: `HookCutscenePlay`, `HookCutsceneStop`, `OnGameTick`
- Target RVAs: `ConditionalCollectGarbage` `0x3A15C20` (caller `0x36D6088` in `UWorld::Tick`); timer part at `+0xF2`; interval getter `0x3A1F6B0` (`E8` at `+0x2A`); `ForceGarbageCollection` `0x3A1E3A0`; `ScriptCleanup` `0x184c530`; level call site `0x3a8a115`; `DelayGarbageCollection` `0x3A196E0`
- Setting: label `Hold Memory Cleanup In Cutscenes`, key `HoldMemoryCleanup`

### Restore Field Objects One By One

**What the game does**

After a battle, the game brings its field objects back through a queue at `0x186ff40`. The function has two lists (counts `int32` at `queue + 0x68` and `queue + 0x78`, object arrays at `+0x60` and `+0x70`) and one shared counter. List 1 runs until the counter reaches the `int32` settings limit at `settings + 0x1A8`, then list 2 runs until the counter reaches `settings + 0x1AC`; 0 means no limit. The settings pointer comes from `GetSettings` (`0x1591300`, called at `ReturnQueue + 0x12` and `+0x2B`, may return null). Each object is removed from the front of its list and set up, so the order is kept. The game's limit is 2 per frame: in fate39, 11 field objects took 8.7-14.4 ms per tick over 5 frames above 16.6 ms.

**What we do**

`field_objects.hpp` (all builds) owns the return queue hook and its Tracy zone. The hook, pattern, type and state moved out of `slow_work_stats.hpp`, because Detours cannot hook one function twice; `slow_work_stats.hpp` keeps its other statistics. The header finds the 40-byte `RETURN_QUEUE_PATTERN` by unique pattern, resolves `GetSettings` with `ResolveCall` at `+0x12`, checks that the call at `+0x2B` resolves to the same function, and `ByteCheck` proves the queue counts, settings limits and zero-limit rule fields.

`HookReturnQueue` calls only the original when `queue` is null or both counts are 0. Otherwise, when `restore_field_objects_one_by_one` is on and `GetSettings` is non-null, it saves both `int32` limits at `settings + 0x1A8` and `+0x1AC`, writes 1 to each that is 0 or greater than 1, calls the original, and writes the saved values back. With both limits at 1 the shared counter gives one object per frame in total, leaving the game's queue, order and object setup unchanged. In Tracy builds the `Restore field objects` zone text is `<removed> done, <left> left` from the counts before and after the original.

**Why it is safe**

- Only the two limit fields are changed during the original call, and both saved values are written back afterwards. Every other value and the shared counter work exactly as the game's loop does.
- One object per frame is still the game's own queue, order and object setup, just with a smaller per-call limit.
- With the option off, settings null, a null queue or an empty queue, the original runs with untouched limits.
- Limits that are already 1 stay 1; limits that are 0 or above 1 become 1, so the shared counter always stops after one object.

**When it steps aside**

- Option off, settings null, queue null, or both counts 0: calls only the original.
- Main module `.text` unavailable, pattern missing, a field check failing, or either call not resolving to the same function inside `.text`: one warning, nothing installed, setting hidden.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook and keeps the pattern targets for the next device.

**Measured effect**

- Not measured yet.
- Baseline (fate39): the return queue always restored 2 objects per tick, 11 objects in 8.7-14.4 ms per tick; the battle-end return screen gaps were 45 -> 62 and 82 -> 83 ms, then 5 x 19-28 ms with M79-M81 active.
- Expected: one object per frame in total, about 11 frames for the same 11 objects, in the same order and with the same object setup; the per-frame work is halved and the stutter spread over more frames. No visual change expected.

**Code**

- Files: new `src/games/fate-extra/field_objects.hpp`; edits to `slow_work_stats.hpp`, `options.hpp`, `addon.cpp`
- Main functions: `HookReturnQueue`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `ReturnQueue` `0x186ff40`; `GetSettings` `0x1591300` (called at `ReturnQueue + 0x12` and `+0x2B`, not hooked); queue counts `+0x68` and `+0x78`, arrays `+0x60` and `+0x70`; settings limits `+0x1A8` and `+0x1AC`
- Setting: label `Restore Field Objects One By One`, key `RestoreFieldObjectsOneByOne`

### Create Textures Early

**What the game does**

At a battle start the render thread creates 18 render targets of 0.25-0.55 ms each: 4 in the two frames before, 10 in the worst frame (~4.1 ms) and 7 in the next one (~2.8 ms). They come from the engine's render target pool, which frees unused targets, so every battle creates them again. `FindFreeElementInternal` returns a free pool element with the same description or creates a new one and appends it; `TickPoolElements` runs once per frame on the render thread and frees old free elements. A pool element has a reference count: 1 when only the pool holds it (free), more while a user holds it. Its description is 0x38 bytes, and the pool keeps element pointers, a count and its total size in KB.

**What we do**

`early_textures.hpp` installs only when Batch Lighting Updates installed. It finds `FindFreeElementInternal`, `TickPoolElements`, the call site, search loop and release patterns. Before installation, `ByteCheck` lists prove the `FindTarget` fields, the `TickPoolElements` fields, the element constructor and the AddRef function fields (through the vtable resolved from the element constructor); `ResolveCall` resolves the call site at `+0x0A` to `FindTarget` and the call at `FindTarget + 0x170` to the element constructor; the search loop must lie at `FindFreeElementInternal + 0x100`. It then installs detours for both functions. All state is render thread only, with no locks; the thread id and pool pointer are stored in the `TickPoolElements` hook, and `FindFreeElementInternal` on another thread, on another pool or before the first tick calls only the original.

The `TickPoolElements` hook calls the original, stores the thread id and pool, increments a tick counter and keeps an average frame interval, leaving out intervals over 100 ms. When the `battle_starts` counter from Batch Lighting Updates changes and no window is open, it opens a 60-tick learning window. In `FindFreeElementInternal`, when the option is on and a description is not transient, the hook checks whether a held texture has the same key and the pool has no free element with that key. If so, it removes the held texture from the reserve and releases our reference through the element's release virtual; the original then finds and returns that texture. The hook reads the pool count before and after the original call to see whether a texture was created, and records a demand for each handed-over or created texture: its description, key, size in KB and tick, at most 256 demands, oldest dropped first. Sizes are read from the created element's size virtual and rounded up to KB; textures over 16384 KB are not recorded. The common path allocates nothing, logs nothing and takes no lock.

At window end, the demands from 10 ticks before the window opened until then form the battle's set. Per key, a known entry raises `wanted` to the count (at most 8) and clears `missed` when the count is greater or equal; a smaller count (including 0) increments `missed`, and at 5 sets `wanted` to the count, clears `missed` and erases the entry when `wanted` is 0. New keys are added while there are fewer than 48 entries and the description passes validation. Held textures with no entry or more held than `wanted` are released through the element's release virtual. The list is marked changed. Outside a window, demands older than 10 ticks are dropped.

When the option is on, no window is open, at least 3 seconds have passed since the last battle start, at least 300 ticks since installation and 10 ticks since the last piece, and the frame interval is at most 1.2 times the average, the hook does at most one piece of work: writes the list file if it changed, or creates one missing texture whose size fits the 65536 KB limit. Creating a texture finds the pool's free elements with that key, adds a temporary reference to each through the element's add-reference virtual so the original cannot return them, calls the original through the detour trampoline with a local 16-byte aligned copy of the description and the static name `EarlyTexture`, releases the temporary references, and checks the result: not null, reference count 2, snapshot 0 and matching key. If the check passes it keeps the returned reference; if not, it releases the element, logs one warning and disables the feature until restart, releasing everything held.

The learned list is stored in `renodx-fate-extra-textures.txt` next to the executable. The first line is `v2 <TimeDateStamp> <SizeOfImage>` in lowercase hex; a list from another exe build, or the old `v1` file, is ignored and learned again. Each entry line holds `wanted`, `missed`, `size_kb`, the description bytes `0x08..0x36` in hex and the FNV-1a 32 hash of the text before it in hex. The file is read once at install; a different header makes it ignored, lines with a wrong hash or numbers or a description outside the valid ranges are skipped, and the same validation is applied when learning.

In Tracy builds, a `Create texture early` zone with text `WxHxD format F, K KB` surrounds the create step, each handover sends the message `Early texture used`, and logs report the battle set summary and the ready fill, at most 20 lines per process.

**Why it is safe**

- The texture is created by the game's own function from the game's own description, in the same pool, on the same thread. Handing it over leaves it in the state of any free pool texture, which the game uses all the time.
- A held texture is only handed over when nothing else free has the same key; our reference is an ordinary pool reference and is released once, on the same render thread, so the pool's reference count stays correct.
- The texture is never used before handover, so its contents are the same as a newly created one. Other addons see texture creation events as usual.
- The hook calls the original through the detour trampoline, including from the create step, so it never re-enters itself. The game's debug name pointer is never kept; descriptions in entries and demands have the name field cleared, and creation uses a static name.
- Work is limited to one piece every 10 ticks on quiet frames, held memory to 64 MB, entries to 48 with 1..8 wanted each, and demands to 256. Only textures with valid descriptions are learned and created.
- Limits: the first battle is not helped; about 20 MB more video memory is used; other resolution settings are learned again.

**When it steps aside**

- Option off: TickPoolElements releases everything held, clears demands and the window and returns after the original; FindFreeElementInternal calls only the original.
- Not on the render thread that ran TickPoolElements, another pool, null description, transient flag bit set, or feature disabled: FindFreeElementInternal calls only the original.
- Main module `.text` unavailable, any of the five patterns missing, or a call, field, constructor or AddRef vtable check failing: one warning, nothing installed.
- Non-D3D12 device, Batch Lighting Updates not installed, or failed detour install: nothing installed. Device destroy removes both hooks, forgets the held pointers without releasing them, resets the runtime state and keeps the learned entries.

**Measured effect**

- Fate30 was the learning battle: 18 textures learned, 15.7 MB, 0 ready in time, so the effect is not measured yet.
- Baseline: fate29 36.7 ms worst battle start frame and 22.1 ms next.
- Expected: 2-4 ms less in the worst frame and 2-3 ms less in the next.
- Limits: needs one battle to learn; about 20 MB more video memory (limit 64 MB); other resolution settings are learned again.

**Code**

- File: `src/games/fate-extra/early_textures.hpp`
- Main functions: `HookFindTarget`, `HookTickPool`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `FindTarget` `0x2e99db0`; `TickPool` `0x2ea57f0`
- Setting: label `Create Textures Early`, key `CreateTexturesEarly`

### Create Light Textures Early

**What the game does**

When the game switches to a new map part, the render thread creates that map's volumetric light textures for the first time (`InitRHI` at `0x388e6c0`). In the fate36 and fate38 captures three map parts did this at the switch, of sizes 1280x130x5, 1075x5x5 and 1280x40x5. After each one the shared brick texture (`Insert` at `0x388f340`) is made again and copied. The render thread spent 9.1 ms (fate36) and 7.5 ms (fate38) on this at the switch. The battle map is attached and loaded while it is still hidden, long before it is shown. The big part's light data (1280x130x5) is created only after the rebuild (3.6523 in fate36, 3.5889 in fate38), so the data is not in the big part's own registry but in the lighting part's registry. `HideMap` clears the lighting bit while waiting, so that bit cannot be used to choose a registry.

**What we do**

`early_light_textures.hpp` finds `CreateLater` (`BeginInitResource`, RVA `0x2e93910`, 77 bytes), `FindLightData` (`0x36e4360`, 42 bytes), `INIT_RESOURCE_PATTERN`, `ENGINE_TICK_CAPTURE_SKY_PATTERN` and `REBUILD_LIGHTING_PATTERN` by unique byte patterns in the main module's `.text` section, once per process on a D3D12 device in `OnInitDevice`. Before setting `available`, `ResolveCall` resolves the first call in the engine tick pattern and the call at `RebuildLighting + 0xAF`, and `ByteCheck` proves the UWorld streaming level list, count and loaded-level fields in the first call and the light-level fields (registry, build id, volume, in-scene flag and persistent level). The two resolved functions are only called; there is no detour of its own. If any pattern is missing or not unique, or a field or call check fails, one warning is logged and `available` stays false.

Every frame, at the end of `spread_loading::HookUpdateMaps` and only for the viewport draw call site, `OnMapsUpdated(world)` runs, independent of the Spread Battle Loading option and also when that option is off or no tick is active. It returns when the option is off, the feature is unavailable or `world` is null. Otherwise it reads the streaming level array at `world + 0x88` with count `int32` at `world + 0x90` and walks it. For each streaming level it reads the loaded level at `streaming + 0x128` and skips:

- null streaming levels and null levels,
- the persistent level (`world + 0x30`; its add still reads the CPU copy that creating the textures frees),
- levels with a null volume (`level + 0x148`) or whose byte at `volume + 8` is not 0 (already in the scene).

A null own registry (`level + 0x1e0`) no longer skips the part. When at least one hidden part exists, the registries of all loaded streaming levels are collected once per call in list order into one vector whose capacity is kept in state (its pointers are not used after the call), skipping null and repeated registries; no heap allocation happens in the usual case. For each hidden part it passes a 16-byte aligned copy of the 16-byte guid at `level + 0x1d0` to `FindLightData(registry, guid)`, first with the part's own registry and then with the collected registries. It skips a null result and continues with the next registry when `int32` at `data + 8` is not `-1` (already created). For the first remaining data it calls `CreateLater(data)` and stops for this frame. Nothing is stored between frames and no game pointers are kept. If the render thread is still behind on the next frame, the same data is asked for again and the game ignores a second create.

In Tracy builds a `Create light textures early` zone surrounds only a real `CreateLater` call, with text `<w>x<h>x<d> bricks` from the `int32` values at `data + 0x7c`, `data + 0x80` and `data + 0x84`. The plot `Hidden maps with light textures` counts hidden parts once when at least one data was found and none of its found data is missing its textures (`data + 8 != -1`). To count them, Tracy builds walk the whole list but still create only one map per frame.

**Why it is safe**

- The map's light textures are created by the game's own function with the game's own data, in the same state as when the map is shown. Creating them early is the same operation the add command runs first: the add command at `0x3876370` runs `InitResource` and then adds, and `InitResource` (`0x2e8b7f0`) returns when the resource is already created.
- The battle map is attached before the switch: `0x17bcb00` calls `0x17bcd20` only when `StreamingLevel + 0x128` is set, which is seen before the flush in fate36 and fate38.
- Unloading a map that was never shown still releases the textures: the registry's `BeginDestroy` (`0x36df090`) calls `ReleaseResources` (`0x36ebc60`), which queues `BeginReleaseResource` (`0x2e939d0`) for every entry and then waits on a fence. The create uses the same queue, so the order holds.
- Showing the map still works: the brick insert (`0x388f340`) appends at index `INT_MAX` and only rewrites entries after the new one.
- The big part's light data is stored in the lighting part's registry, so looking the guid up in the part's own registry and in the registries of all loaded streaming levels finds it while the lighting bit is cleared. `HideMap` clears that bit while waiting, so the bit cannot choose a registry.
- The persistent level is excluded because its add path reads the CPU copy (`0x3876400`) that `InitRHI` frees.
- No game pointer is stored between frames; the walk reads the current streaming level array every call and the registry vector is only used during the call.

**When it steps aside**

- Option off, feature unavailable, or null world: no work and no call.
- Null streaming level, null level, persistent level, null volume, byte at `volume + 8` not 0, no data found in the searched registries (the part's own first, then all loaded streaming levels), or every found data already created (`data + 8 != -1`): that map is skipped.
- Main module `.text` unavailable, a required pattern missing or not unique, or a field or call check failing: one warning, `available` stays false, setting hidden. No detour is installed to remove.
- Non-D3D12 device: the scan does not run and nothing happens. If Spread Battle Loading is not installed, `HookUpdateMaps` is not installed and the option is hidden.
- Limits: textures are also created for hidden loaded maps that are never shown (video memory use outside battles is unknown). If a lighting scenario level is active, the game uses another registry and the early textures are only unused. The moved work costs about 2.5 ms of render thread per map part, over the frames while the map waits. The registry list is recollected each frame while at least one hidden part exists.

**Measured effect**

- Not measured yet.
- Baseline: render thread at the switch 9.1 ms (fate36) and 7.5 ms (fate38), for three map light texture creations (1280x130x5, 1075x5x5, 1280x40x5) and the shared brick texture rebuilds and copies after each.
- Expected: the switch frame does not create these light textures; about 2.5 ms of render thread per map part moves to hidden frames, at most one map per frame. No visual change expected.
- Unknowns: how many hidden maps wait outside battles (video memory for maps never shown), and the frame cost of the moved work. A lighting scenario level uses another registry, so the early textures would only be unused.

**Code**

- Files: new `src/games/fate-extra/early_light_textures.hpp`; edits to `spread_loading.hpp`, `options.hpp`, `addon.cpp`
- Main functions: `OnInitDevice`, `OnMapsUpdated`
- Target RVAs: `CreateLater` (`BeginInitResource`) `0x2e93910`; `FindLightData` `0x36e4360` (both called, not hooked); world streaming levels `+0x88`/`+0x90`, persistent level `+0x30`; streaming level loaded level `+0x128`; level volume `+0x148`, registry `+0x1e0`, guid `+0x1d0`; in-scene flag `volume + 8`; light data created flag `data + 8`, brick dimensions `data + 0x7c`/`+0x80`/`+0x84`
- Setting: label `Create Light Textures Early`, key `CreateLightTexturesEarly`

### Limit Texture Loading

**What the game does**

The engine setting `r.Streaming.MaxTempMemoryAllowed` limits how many MB of textures are loaded at once, so it limits how much the CPU unpacks in one moment. The game default is 50 MB. The game applies its quality settings, which set 60, after device init and again whenever quality settings are applied. The setting data holds the game-thread value at `+0` and the render-thread value at `+4`. The only reader is at `0x39F6610`; it uses value [0] on the game thread and value [1] elsewhere.

**What we do**

`texture_loading.hpp` finds the setting pointer with the unique pattern at `0x39F6647` through `console_variable::Scan` (the displacement at match `+15` resolves with `ResolveRelative`). Before using it, `ByteCheck` proves the cvar values array load and the streaming limit store at match `+0x61` and `+0x64` relative to `match - 0x37`. At device init it finds the setting, checks the fields and marks it installed. On every game tick, right after the game's tick, it checks both values. A value above 20 is lowered to 20 and the old value is remembered for that slot; a value of 20 or less stays. This is a fixed cap: a value above 20 from the ini or a console command no longer wins, while one at or below 20 does. At device destroy, each slot that was lowered and still holds 20 gets the remembered value back. There is no toggle and no setting. If the pattern is missing, the cvar field check fails, or a scanned value is outside 0 to 65536, one warning is logged and nothing changes. In Tracy builds, lowering a value sends one message: `Texture loading limit lowered: <old> -> 20 (<game thread|render thread>)`.

**Why it is safe**

- It only writes the game's own setting, and only when a value is above 20.
- A value of 20 or less is left alone. A value changed to anything other than 20 stays at the value the game or user set. At device destroy, only slots still at 20 are restored to the last value the game set above the cap.
- The pattern must be unique, its cvar field check must pass, the target must be inside the main module and the pointer non-null; a mismatch logs one warning and changes nothing.

**When it steps aside**

- Pattern missing, cvar field check mismatch, main module unavailable, target outside the main module, null data pointer, or values outside 0 to 65536: one warning, nothing changed.
- Value of 20 or less: left unchanged.
- Non-D3D12 device: nothing installed.
- Device destroy: lowered values still holding 20 are restored to the last value the game set.

**Measured effect**

- Measured with the setting set by console command (fate28 with 20): slow frames in the scene 50, 42 and 47 without a limit, 40 with 10 and 33 with 20; slow frames with more than 30 ms unpacking 15 -> 6 (13 without the limit in fate29); largest unpacking in one frame 58 ms (215 ms in fate29). Textures arrive later: about 257 MB loaded by 9 s after scene start instead of about 375 MB. Textures larger than the limit still load (22 MB ones did with 10 and 20).
- One write at startup had no effect in fate30/31: the game applied its quality settings again and set 60, so the largest unpacking in one frame was 223 and 272 ms.
- Expected in game: the Tracy message appears when the game sets the value above 20, and the largest unpacking in one frame is near 58 ms.

**Code**

- File: `src/games/fate-extra/texture_loading.hpp`; call from `game_tick.hpp`; device events in `addon.cpp`
- Main functions: `OnInitDevice`, `OnGameTick`, `OnDestroyDevice`
- Target RVAs: pattern at `0x39F6647`; displacement at `+15`; setting pointer `0x619A4C8`; reader `0x39F6610`
- Setting: none (always on)

### Keep Render Textures

**What the game does**

`TickPoolElements` (`0x2ea57f0`) runs every engine tick on the render thread. After summing the pool size it reads the render-thread value of `r.RenderTargetPoolMin` through the function static pointer at `0x615ca98` (`values[1]`), clamps it to 0 to 2000 MB and converts it to KB. While the pool's total size in KB at pool `+0x50` is above that limit, it repeatedly frees the oldest free element with the transient byte at `+0x8c` equal to 0, the reference count at `+0x80` equal to 1 and the unused frame count at `+0x84` greater than 2, subtracting its size until the pool fits. The element pointer array is at pool `+0x20`, the count `int32` at `+0x28`, and the element size comes from the element virtual at `+0x20` in bytes, rounded up to KB. The default limit is 400 MB. In the fate24 capture, 137 full or half size textures were created again on the render thread, 129 ms in 64 frames, with 3-5 ms in four camera switch frames.

**What we do**

`video_memory.hpp` holds the adapter lookup moved unchanged out of `early_files.hpp`; both `early_files` and `render_texture_pool` use `FindAdapter`. `render_texture_pool.hpp` gets the unhooked start address of `TickPoolElements` once at scan time through `SetTarget`, before the detour replaces `state.tick_pool`. It checks `ByteCheck` lists for the pool limit data load, pool element fields and the ComputeMemorySize slot call, and resolves the RIP-relative target of the limit pointer with `ResolveRelative`; on a mismatch it logs one warning and the feature is unavailable. The target is the address of the function static pointer, which is null until the first `TickPoolElements` call, so the pointer is read in `BeforeTick`, not in `SetTarget`.

`BeforeTick` runs at the start of `HookTickPool`, before the original and independent of Create Textures Early and its disabled flag. On the first non-null pointer it adopts it as a `console_variable::Variable` and checks that the render-thread value is 0 to 2000, logging one warning and becoming unavailable otherwise. It remembers that value as the original. Whenever the current render-thread value is neither the original nor the value we wrote last, it takes the current value as the new original.

When the option is on and memory is not low, `BeforeTick` sums the KB of all pool elements except old free ones: transient 0, reference count 1 and unused frame count at least 2, using the same element size helper as `HookFindTarget`. It computes `computed = clamp((in_use_kb + 384 * 1024 + 1023) / 1024, original, max(original, 2000))`, keeps the highest wanted limit since the last restore (`wanted = max(highest_limit, computed)`, stored back in `highest_limit`), and writes `wanted` to the render-thread value, so the limit does not follow a drop in use. The game's own cleanup then still frees the oldest textures above that limit. `highest_limit` is set to 0 whenever the original value is restored (option off or low video memory) and in `Reset`. When the option is off or memory is low, it restores the original value through `console_variable`.

Video memory is checked at most once per second, finding the adapter through `video_memory::FindAdapter` at the first check. Memory is low when free video memory (budget minus usage, 0 when usage is above the budget) is below 512 MB, and becomes not low only above 1024 MB. A missing adapter, a failed query or a budget of 0 is treated as low, with one warning. In Tracy builds, the plots `Render texture pool MB` and `Render texture pool limit MB` are sent each tick while connected. On device destroy `Reset` restores the console variable, releases the adapter, clears the runtime state and keeps the target.

In Tracy builds the Performance setting `Test Video Memory` (Off, 8 GB, 6 GB) makes the video memory checks use the smaller of the real budget and 90% of the chosen card size (7372 MB for 8 GB, 5529 MB for 6 GB); it never raises the budget. The plots `Video memory MB`, `Video memory budget MB` (the tested one) and `Video memory low` (0 or 1) are sent at most four times per second on the render thread, also when Keep Render Textures is off, and do not change when the once-per-second low memory check runs. The plot `Early files kept` (the number of packages Load Files Early keeps) is sent at the same times.

**Why it is safe**

- It only changes the render-thread value of the engine's own `r.RenderTargetPoolMin` setting, within 0 to 2000 MB, the same value the engine reads. The game's cleanup still enforces the limit, and the original value is restored when the option is off, memory is low or the device is destroyed.
- A value changed by the game or a user is taken as the new original instead of being overwritten blindly.
- The target instruction, field checks, RIP-relative target and main module bounds are checked; a mismatch or an out-of-range value logs one warning, writes nothing and hides the setting.
- With the option off, before the first `TickPoolElements` call or when memory is low or unknown, the game runs with its own limit. The 512/1024 MB hysteresis stops the limit flipping around the threshold; turning off restores the original limit, so it cannot flip by itself.
- The extra retained textures are bounded by the limit, which is the highest use since the last restore plus 384 MB (at most 2000 MB), so up to 384 MB more video memory than at that peak; after use falls the pool can keep more than 384 MB above the current use until the original limit is restored. A drop in use does not free textures that were about to be reused; turning the option off, low video memory or device destroy resets the highest limit.

**When it steps aside**

- Option off or memory low: restores the original render-thread value every tick and returns without summing the pool. Low when free video memory is below 512 MB, cleared only above 1024 MB; no adapter, failed query or budget 0 counts as low, with one warning.
- Target field check mismatch, missing module, pointer still null, or render-thread value outside 0 to 2000: one warning for a mismatch or bad value, nothing written, setting hidden. Before the first non-null pointer `BeforeTick` returns immediately.
- Game or user changes the limit: the current value becomes the new original and is restored when the option is off.
- Non-D3D12 device, main module `.text` unavailable, a missing pattern in `early_textures`, or a `TickPoolElements` field or RIP-target check in `SetTarget` failing: the hook does not install, so `BeforeTick` never runs and the setting is hidden.
- Device destroy: restores the console variable, releases the adapter, clears the runtime state and keeps the target for the next device.

**Measured effect**

- Fate25: frames over 30 ms at the shared camera switches 8 -> 1. Evidence, fate24: `TickPoolElements` leaves textures unused for more than two frames while the pool is above 400 MB; 137 full or half size textures were created again on the render thread, 129 ms in 64 frames, with 3-5 ms in four camera switch frames.
- Fate31 with Test Video Memory 6 GB: Keep Render Textures steps back with Load Files Early (820 packages released before the area); peak video memory 5762 MB against 5881 MB with normal memory, no crash.
- Expected: 2-5 ms less in frames that create such textures; up to 384 MB more video memory than the highest use since the last restore (limit at most 2000 MB).
- Fate47: pool 1201 MB, limit 1243 MB, steady. At 4.19 s use falls, the limit followed to about 1116 MB in the same tick and the game freed 88 MB. 0.4 s later three 2560x2048 textures and three small ones (62 MB) were created in the slowest frame, 4.6 ms. Same creation in fate43 and fate45. Not proven that exactly the freed textures are the ones created again; the next trace shows it.
- Fate48/fate49 (with M91 and M93 active together): battle-entry slowest frame 77.1 ms (fate46) -> 72.7 ms, battle-end slowest frame 50.2 ms (fate47) -> 47.3 ms. In fate49 the pool limit stays at 1486 MB and the 2560x2048 textures are not created at the end any more.

**Code**

- Files: new `src/games/fate-extra/render_texture_pool.hpp` and `src/games/fate-extra/video_memory.hpp`; edits to `early_textures.hpp`, `early_files.hpp`, `console_variable.hpp`, `options.hpp` and `addon.cpp`
- Main functions: `SetTarget`, `BeforeTick`, `Reset`, `GetElementSizeKb`, `FindAdapter`
- Target RVAs: `TickPoolElements` `0x2ea57f0`; `r.RenderTargetPoolMin` function static pointer `0x615ca98` (bytes checked at `+0x8e`, RIP target `0x615ca98`); pool elements pointer `+0x20`, count `+0x28`, total KB `+0x50`; element size virtual `+0x20`, reference count `+0x80`, unused frames `+0x84`, transient `+0x8c`
- Setting: label `Keep Render Textures`, key `KeepRenderTextures`

### Keep Upload Memory

**What the game does**

Texture streaming tasks at RVA `0x21dca40` create 4 MB upload pages on worker threads. In the fate29 capture, about 140 ms after the battle start, two frames took 19.8 and 23.1 ms while ten pages were created (29.5 ms of thread time in total), holding the allocator's lock that the render thread also needs. The frame end function at RVA `0x2193790` frees pages above `d3d12.FastAllocator.MinPagesToRetain` = 5 when they were unused for 10 frames. The setting is a plain `int32` at RVA `0x5cf3bf8`, bound to the console variable by reference; the engine reads it only in the frame end function under its own lock. Keeping 16 pages costs at most 44 MB more system memory and no video memory.

**What we do**

`upload_pages.hpp` does not install a function hook. It finds a unique byte pattern in the main module's `.text` section and resolves the RIP-relative `mov` displacement to the setting address with `ResolveRelative`. At scan time it checks that the address is 4-byte aligned, that all 4 bytes lie inside the main module image, and that the value is 0 to 64. It keeps the original value and the target for the next device.

`ApplySetting` writes the wanted value with `std::atomic_ref<int32_t>` relaxed only when it differs from the current value: `max(original, 16)` when the option is on, the original value when it is off. It runs once at install and once per present on the owning device through the addon's `OnPresent` handler. On `destroy_device`, the original value is restored.

**Why it is safe**

- This changes the engine's own allocator page retention setting instead of changing game code.
- The target is a plain `int32`, validated as 4-byte aligned, inside the main module, and within 0 to 64. The only reader is the frame end function under its own lock.
- All values written are within 0 to 64. The original value is restored on device destroy.
- Turning the option off live restores the original value, and the next frame end frees pages above it as usual.
- Limits: the first heavy load still creates pages. The extra memory is system memory only, at most 44 MB.

**When it steps aside**

- Option off: writes the original value through the same once-per-present check.
- Main module `.text` unavailable, pattern missing, target misaligned or outside the image, or value outside 0 to 64: one warning, setting hidden, setting untouched.
- Non-D3D12 device: nothing installed.
- Present from another device: ignored.
- Device destroy restores the original value.

**Measured effect**

- Fate30: no new pages (fate29: ten pages, 29.5 ms of thread time); the 19.8 and 23.1 ms frames are gone; longest frame in that part 11.7 ms.
- Fate30: worst battle start frame 33.0 ms, next 22.6 and 17.5 ms; average 6.34 ms; 3 of 2309 frames above 16.67 ms.
- Baseline: fate29 19.8 and 23.1 ms; ten 4 MB pages created (fate28: five).
- Expected: fewer or no new pages at a battle start once the game has loaded textures before; the first heavy load still creates them.
- No new plot: the existing resource creation zones show 4194304 byte buffers.

**Code**

- File: `src/games/fate-extra/upload_pages.hpp`
- Main functions: `ApplySetting`, `OnPresent`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: setting `0x5cf3bf8`; frame end function `0x2193790` and texture streaming tasks `0x21dca40` (evidence)
- Setting: label `Keep Upload Memory`, key `KeepUploadMemory`

### Load Files Early

**What the game does**

When a pop-up, notification or menu appears for the first time, the game loads its packages and reads its font files on the game thread, which causes a stutter. In a baseline capture, the tutorial pop-up frame took 45.1 ms, of which about 8.4 ms was loading files and about 3.75 ms was reading a font. Earlier evidence showed the tutorial pop-up frame taking 39.5 ms with about 12 ms waiting for two package loads. Packages are loaded through `LoadPackage`, which uses `RequestLoad` to queue an asynchronous load, and fonts are read through `ReadFile`. The engine's loader object exposes the number of packages being loaded and the percent loaded for a package; the asset registry lists the assets of a folder with their class names.

**What we do**

`early_files.hpp` hooks `LoadPackage` and `ReadFile` and calls the engine's own `RequestLoad` and asset registry through functions found by pattern, using `game_objects.hpp` for object lookup, paths, names and rooting (`Find`, `ObjectPath`, `ObjectName`, `MakeName`, `IsUsable`, `Keep`, `Release`). `game_tick.hpp` hooks the engine tick on the game thread and after the original calls `early_menus::OnGameTick` and, when that did no work, `early_files::OnGameTick`.

Learning: the `LoadPackage` hook always forwards and returns the original result. For outermost calls on the game thread that took at least 0.3 ms, returned a non-null package whose name starts with `/Game/` and whose package flags at `+0x50` do not contain `0x20000` (contains a map), it records the package name cut at the first `.`, at most 500 unique names, roots the package with `Keep` and queues it. The `ReadFile` hook records every successful read of a path ending in `.ufont`, `.ttf` or `.otf` with flags 0. Both lists are stored as `file <package>` and `font <path>` lines in `renodx-fate-extra-files.txt` next to the game executable, appended from `OnGameTick`, and read once at install.

Work per tick, only when the option is on, the previous tick took at most 18 ms, and 5 seconds have passed after the first tick: one package in flight at most, learned packages first, then packages whose class is one of `WidgetBlueprintGeneratedClass`, `WidgetBlueprint`, `BlueprintGeneratedClass` or `Blueprint` from a recursive asset registry query of `/Game/Record/UI/UMG` and `/Game/Record/Event/Blueprint/Task` (unique, at most 1500; the result array is used once and deliberately not freed). Folder packages are ordered first everything from `/Game/Record/Event/Blueprint/Task`, then packages under `/Game/Record/UI/UMG/Common/`, then the rest, keeping the existing order within each part; event tasks and common windows are the pop-ups. An asset already present in memory without the flags `0x400`, `0x1000` or `0x2000` is rooted without loading (up to 8 such per tick). Otherwise a package is requested through `RequestLoad` with an empty delegate when the engine's loader reports no package in flight; when `Find` finds the package and the loader percent is negative the asset is rooted. A load is given up after 600 ticks, or at once after 30 ticks in which the package is not found while the loader reports 0 packages in flight; in the missing case its line is removed from the saved file and learned list. Before rooting, the package flags are checked again so nothing from a map package is kept. The asset name uses the package's last path part (`<package>.X_C`, then `<package>.X`). Memory limit: private process memory (`GetProcessMemoryInfo`) is measured right before each `RequestLoad` and again when that package finishes; when the engine's loader reports no packages in flight at that moment, the increase (at least zero) is added to `early_load_bytes`, and otherwise the sample is ignored because the game is loading too. One package adds at most 32 MB because the sample covers the whole process, so the game's own allocations in the same moment must not use up the limit. Requesting stops for the rest of the process once `early_load_bytes` passes 1024 MB, and pauses while available physical memory (`GlobalMemoryStatusEx`) is below 4 GB, checked before each request and retried on later ticks. It also pauses when video memory usage is above 75% of the budget: at early work start the hook gets the game's D3D12 adapter through the device's adapter LUID (`ID3D12Device::GetAdapterLuid`, `CreateDXGIFactory1` looked up from the already loaded dxgi.dll as in `presentation.hpp`, adapter enumeration and `QueryInterface` for `IDXGIAdapter3`), holds it in a `ComPtr` for the device lifetime and releases it on device destroy. Before each `RequestLoad` it calls `QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL)`; when `Budget > 0` and `CurrentUsage > 75%` of `Budget`, it does not request and retries on a later tick, rechecking about once per second while paused. The query is made at most once per request and not on every tick when there is nothing to request. If the adapter or a query is unavailable, it warns once and continues without this check. In Tracy builds each stop reason is logged once. When the final limit is reached, the remaining packages are marked skipped without per-tick work, while learned packages already present are still rooted. Fonts: at most one per tick, only if not read this session, read through the original `ReadFile` into an own array; held fonts are limited to 64 MB and handed to the game's `ReadFile` when the same path is requested with flags 0 and a null destination array. In Tracy builds, when all work is done, one line logs packages loaded, already present, skipped, learned packages, folder packages, `early_load_bytes` and seconds taken, plus video memory usage at work start, at the end, and the budget in MB (omitted if unavailable); a video memory release logs one line with the number of released packages, free memory and budget, and the plot `Early files kept` shows the number of kept packages. Memory release: once per second on the game thread, before the slow-tick return and also after all packages are done, while packages are kept, the hook queries video memory through the same adapter. When free video memory (budget minus usage, 0 when over budget) is below 768 MB in three checks in a row, one second apart, it releases every kept package through `game_objects::Release`, the same release loop as turning the option off, and stops requesting packages for the rest of the session; a package in flight is left to finish and is not kept. A failed query or a budget of 0 resets the count and releases nothing. Turning the option off releases everything the addon rooted itself and forgets held state so turning it on starts again; held fonts may stay. Learning new names for the next session goes on.

In Tracy builds the Performance setting `Test Video Memory` (Off, 8 GB, 6 GB) makes the video memory pause and release checks use the smaller of the real budget and 90% of the chosen card size (7372 MB for 8 GB, 5529 MB for 6 GB); it never raises the budget. With Off the real budget is used.

**Why it is safe**

- Every hook forwards unchanged arguments and returns the original result. Engine calls happen on the game thread. Learning only roots the returned package; requests use the engine's own `RequestLoad` with its own loader and an empty delegate, and the asset registry query is read-only.
- Before installation, `ByteCheck` lists prove the `RequestLoad`, loader constructor, loader percent, async package count and asset data constructor fields; `ResolveCall` resolves the load percent call and `ResolveRelative` gives the loader global, loader vtable (slot `0x60` must be the async package count function inside the image) and registry global. The live loader's vtable is compared with the proven vtable before package work; if it differs, one warning says early package loading is unavailable and package loading stops for the process.
- Packages from maps are never retained: the package flag `0x20000` is checked before keeping, both when learned and when loading. Objects with the flags `0x400`, `0x1000` or `0x2000` are not treated as already present.
- Tick work is limited to one package request and at most one font per tick, runs only when the previous tick took at most 18 ms and 5 seconds after the first tick, and stops requesting once `early_load_bytes` passes 1024 MB, pauses when available physical memory is below 4 GB, or pauses when video memory `CurrentUsage` is above 75% of a positive `Budget`. Video memory is queried at most once per request and about once per second while paused, and the check is skipped with one warning if the adapter or query is unavailable. The release check runs at most once per second, only while packages are kept, and needs three checks below 768 MB free in a row; a failed query resets the count and releases nothing. Folder packages keep the order event tasks first, then common UI windows, then the rest, with the existing order within each part. The asset registry array is one small deliberate leak.
- Fonts are only handed over when the game asks for the same path with flags 0 and a null destination array; otherwise the original runs. Held font data is limited to 64 MB.
- On device destroy the hooks are removed and no engine calls are made. The list file is read at install and written from `OnGameTick`, never inside a hook.

**When it steps aside**

- Option off: hooks forward only, the next tick releases stored packages and clears state so enabling again starts fresh; held fonts may stay.
- Previous tick longer than 18 ms, or within 5 seconds of the first tick: no new work this tick.
- Loader reports a package already loading: no new request. A package load running more than 600 ticks: given up. A package that is not found while the loader reports 0 packages in flight for 30 ticks in a row: given up at once and its line removed from the saved list and learned list.
- Early loads over 1024 MB: requesting stops for the rest of the process and the remaining packages are marked skipped in one tick. Available physical memory below 4 GB pauses requests until a later tick finds enough memory again. Video memory usage above 75% of a positive budget pauses requests and is rechecked about once per second; adapter or query unavailable warns once and continues without the check. In Tracy builds each stop reason is logged once.
- Free video memory below 768 MB in three checks in a row, one second apart: releases every kept package and stops requesting packages for the rest of the session; a package in flight is left to finish and is not kept; a failed query or a budget of 0 resets the count and releases nothing. Turning the option off and on starts fresh.
- Main module `.text` unavailable, a required package or `game_objects` pattern missing, or loader, package-flag, object-flag or loader-vtable checks failing: one warning, nothing installed. Registry, folder-package or asset-constructor checks failing: one warning, only folder package loading is left out. `ReadFile` pattern missing: one warning, only font loading is left out.
- The live loader vtable differs from the proven one: one warning, package requests and tracked loads stop for the process; the hooks and font handling stay.
- Non-D3D12 device or failed detour install: nothing installed.
- List file write fails: one warning.

**Measured effect**

- Tutorial pop-up frame 45.1 -> 38.8 ms in the fate24 capture (font read gone, file loads not yet helped).
- Measured so far in fate25: tutorial pop-up frame 45.1 -> 27.7 ms and battle menu frame 52.9 -> 28.3 ms (all 21 buttons ready), both with the game's 60 FPS limit on, which adds the extra work of a frame on top of 16.6 ms.
- Without a frame limit: tutorial pop-up frame 17.5 ms in fate26 and 12.4 ms in fate30.
- Baseline evidence: tutorial pop-up frame 45.1 ms, of which about 8.4 ms loading files and about 3.75 ms reading a font; earlier tutorial pop-up frame 39.5 ms with about 12 ms waiting for two package loads.
- Fate26: 381 packages loaded, 424 already present, 0 skipped, 956 MB, 9.8 s; video memory 2116 -> 2879 MB; frames over 16.67 ms: 2 of 2336 without a frame limit (average 6.2 ms).
- Fate31 with Test Video Memory 6 GB: 820 packages released before the area; peak video memory 5762 MB against 5881 MB with normal memory, no crash.
- Limits: creating the pop-up, its text layout and scripts remain; the first use of a menu that was never seen is not helped; more memory is used. A second launch benefits from the learned list.

**Code**

- Files: `src/games/fate-extra/early_files.hpp`, `src/games/fate-extra/game_objects.hpp`, `src/games/fate-extra/game_tick.hpp`, registration in `src/games/fate-extra/addon.cpp`
- Main functions: `HookLoadPackage`, `HookReadFile`, `OnGameTick`, `OnInitDevice`, `OnDestroyDevice`; `game_objects::Initialize`, `Find`, `ObjectName`, `ObjectPath`, `MakeName`, `IsUsable`, `Keep`, `Release`
- Target RVAs: LoadPackage `0x1E96470`; RequestLoad `0x1D3DF10`; asset registry `0x3265580` (queried only); ReadFile `0x1C74270`; engine tick `0x881BC0`; game objects name entry `0x1CAE090`, MakeName `0x1CA7DD0`, Find `0x1EA15C0`, object table `0x1EAEB10`
- Setting: label `Load Files Early`, key `LoadFilesEarly`

### Build Menus Early

**What the game does**

When a menu is created, `CreateMenu` creates the widget object, sets its player and calls the widget's `Initialize`. `Initialize` builds the child widgets, and only when the player is valid it also runs the first-time script event, for children first and then the widget itself. In a baseline capture, the battle menu frame took 52.9 ms, of which creating 21 command buttons took about 15.6 ms.

**What we do**

`early_menus.hpp` hooks `CreateMenu`. It learns per class from outermost game-thread calls to the original whose `ObjectPath` starts with `/Game/`: the moving average cost and the number of creations per tick, pool hand-overs included. On the first creation of a class it checks that the result and every nested user widget has the `Initialize` virtual at `+0x2D0` equal to the `Initialize` address; if not, the class is never pooled for this session. Only classes whose average cost is at least 100 microseconds are pooled. At tick end, when creations this tick times average cost is at least 1 ms, the class's wanted count becomes the maximum of its old wanted count and the count, at most 32 per class. Targets are recomputed every tick in order of falling average cost from each class's wanted count, granting at most 160 in total so the most expensive classes win; the granted target is kept separately from the wanted count. New or raised wanted counts are written as `<count> <average in microseconds> <class path>` lines to `renodx-fate-extra-menus.txt` next to the executable; the file is read once at install, entries below 100 microseconds are ignored, and ranges are validated. When a class's granted target falls below its stored number, the surplus stored widgets are released on that tick.

Building runs from `OnGameTick` with the option on, after a 5 second delay, only when the previous tick took at most 18 ms, and builds at most one widget per tick in round robin over classes below their target. The class is found with `game_objects::Find` and never loaded here; while absent it is retried only every 30 ticks. The outer is `/Engine/Transient`, and the original `CreateMenu` is called with no player and name 0, so `Initialize` builds the children without running scripts. The result is checked as plain and rooted with `Keep`; classes with an average cost below 100 microseconds or over 5 ms are skipped for building. A null or non-plain result gives up on the class.

At hand-over, when the game calls `CreateMenu` with a non-null outer, name 0 and the class of a stored usable widget, the hook takes the widget out of the store before any game call, renames it to the requested outer with flags `0x35` (no redirector, no dirty flag, no loader reset), sets its player from the controller through `MakePlayer` and `SetPlayer` when the controller is non-null, walks up the outer chain to the first parent user widget and copies its player context with `SetPlayer`, then runs the skipped first-time events children first (walking the widget tree and nested user widgets) and calls each widget's virtual `+0x310` when its player is valid. Finally it releases the root flag only if `Keep` had set it and returns the widget. Children are collected into a local vector before recursing so scripts cannot disturb the walk; no reference into the store is kept across script execution because scripts can create more menus. If `Rename` fails, the widget is released and dropped and the original `CreateMenu` runs. Turning the option off releases every stored widget on the next tick and clears the store; the hook then forwards everything. On device destroy the hook is removed and no game functions are called.

The Tracy build keeps the `Create menu` zone (class name) in the hook and adds a `Build menu early` zone with the class name.

**Why it is safe**

- Building uses the original `CreateMenu` with the transient package as outer and no player, so the engine builds the same widgets but first-time scripts do not run because the player is invalid. At hand-over only the events skipped that way are run.
- A class is pooled only when its first result and every nested user widget use the stock `Initialize` virtual, and every built widget passes the same check again. Hand-over only happens for a stored usable widget of the exact requested class with an outer present and name 0.
- Before installation, `ByteCheck` lists prove the `SetPlayer`, user-widget class getter, `CreateMenu`, `Initialize` and `Rename` fields; `ResolveCall` resolves `USER_WIDGET_CLASS + 0x1E` and requires the call at `SET_PLAYER + 0x2F` to resolve to the same function, and checks the calls at `SET_PLAYER + 0x7E` to `ForEachChild`, `INITIALIZE + 0x2A7` to `IsPlayerValid`, `CREATE_MENU + 0x46A` to `MakePlayer` and `+0x475` to `SetPlayer`; `game_objects::Initialize` proves the shared game-object fields. A mismatch logs one warning and turns Build Menus Early off.
- The stored widget is removed from the store before the first game call, and no container reference is kept across script execution because scripts can create more menus. Child lists are copied before recursion.
- Stored widgets are rooted with `Keep` and the root flag is cleared only when the addon set it. A failed rename releases the addon's root flag and falls back to the original call. Turning the option off releases all stored widgets on the next tick.
- Work is limited to one widget per tick after a 5 second delay and only on quiet ticks. Wanted counts are bounded to 32 per class and granted targets to 160 in total; the most expensive classes win, surplus stored widgets are released when a granted target falls, and classes with an average below 100 microseconds or over 5 ms are not pooled or built.
- Limits: the first use of a menu that was never seen is not helped; more memory is used; only classes whose `ObjectPath` starts with `/Game/` are learned.

**When it steps aside**

- Option off: the hook forwards every call; the next tick releases stored widgets and clears the store.
- Not the game thread: the hook forwards only.
- Previous tick longer than 18 ms, or within 5 seconds of the first tick: no widget is built this tick.
- Class not found: marked absent and retried after 30 ticks; no widget built this tick. `/Engine/Transient` not found: no widget built this tick.
- Average below 100 microseconds or over 5 ms, granted target reached, or class marked unpoolable after a null or non-plain result: skipped.
- Rename fails: the widget is released and the original call runs.
- Main module `.text` unavailable, any required pattern missing, a call or field check failing, `game_objects` unavailable, non-D3D12 device or failed detour install: one warning or error, nothing installed. On device destroy the hook is removed and pattern targets are kept for the next device.

**Measured effect**

- Battle menu frame 52.9 -> 35.8 ms in the fate24 capture, with 14 of 21 buttons taken (before the 100 microsecond floor and 160 target budget above).
- Fate25: battle menu frame 52.9 -> 28.3 ms with all 21 buttons ready, both with the game's 60 FPS limit on, which adds the extra work of a frame on top of 16.6 ms.
- Without a frame limit: battle menu frame 9.7 ms in fate26 and 11.4 ms in fate30.
- Baseline evidence: battle menu frame 52.9 ms, of which 21 command buttons took about 15.6 ms.
- Limits: the first use of a menu that was never seen is not helped; more memory is used. A second launch benefits from the learned target list.

**Code**

- Files: `src/games/fate-extra/early_menus.hpp`, `src/games/fate-extra/game_objects.hpp`, `src/games/fate-extra/game_tick.hpp`, `src/games/fate-extra/slow_work_stats.hpp`, registration in `src/games/fate-extra/addon.cpp`
- Main functions: `HookCreateMenu`, `IsPlainWidget`, `RunFirstTimeEvents`, `OnGameTick`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: CreateMenu `0x31360C0`; Initialize `0x314F870` (address only, never called by us); UserWidget class getter call site `0x3137A40`; SetPlayer `0x3181740`; MakePlayer `0x36D9E70`; IsPlayerValid `0x36E9580`; ForEachChild `0x31412D0`; Rename `0x1E50A90`
- Setting: label `Build Menus Early`, key `BuildMenusEarly`

### Check Reflections First

**What the game does**

In the school hallway capture (fate5), turning the camera at one spot caused 12 stutters: the first was 76.8 + 55.9 ms, and later ones were 25-38 ms followed by 22-28 ms. In each, three planar reflections drew the whole scene in two consecutive frames (6 extra scene draws) and then stopped. `FScene::UpdatePlanarReflectionContents` (`DrawReflection`, RVA `0x24a4340`) skips a reflection when its occlusion query says hidden, but a query result exists only two frames after the reflection enters the view. Without a result it counts as visible. When the reflection leaves the view its history is lost, so the stutter repeats on every turn. Render thread time in these draws was 27 + 14.6 ms in the first stutter and 14-19 ms in the slowest frame of the later ones. The queries are issued by the main view (`0x25ab230`, from the scene's reflection list), independent of whether the reflection was drawn, so skipping the drawing does not stop the query.

**What we do**

`check_reflections.hpp` finds `DrawReflection` by unique byte pattern. Before installation, `ByteCheck` proves 15 instruction groups of `DrawReflection`, `ResolveCall` resolves the calls at `+0x251`, `+0x2C7` and `+0x2D7` to `IntersectBox` (`0x3566020`), `FindHistory` (`0x246d750`) and `GetBufferedFrames` (`0x25c0bb0`), `ByteCheck` proves fields of those three functions, and the two globals addressed inside `GetBufferedFrames` at `+0x07` and `+0x0E` must resolve to the same address. A mismatch logs one warning and installs nothing. It hooks `DrawReflection`.

On each call it computes the reflection proxy's bounds center and half extent from the six floats at `proxy + 0` and loops over the scene renderer's views at `main_renderer + 0xE0` (count at `+0xE8`, stride `0x6860`). A view is in view when `dot(plane.xyz, view position at view + 0x60C) - plane.w > 0` and `IntersectBox(view + 0xC20, origin, extent)` is true, the same tests as the original. It remembers the first in-view view and its view state at view `+0x1740`.

Entries are a fixed array of 32 in the module state, each `{id, view_state, skipped, done, used}`, keyed by the reflection id at `proxy + 0x74` and the first in-view view's state. When no view is in view, all entries with this id whose view state belongs to one of this renderer's views are cleared, so a second scene view does not reset the main one; the original then runs. Any in-view view without a view state calls only the original.

Otherwise, for each in-view view it reads `latency = GetBufferedFrames() + 1`, `next = frame counter at view_state + 0x2B4 + 1`, `index = next % latency` (signed, as in the original) and calls `FindHistory(view_state + 0x368, id, proxy + 0x74)`. A result exists when the pointer at `history + index * 16` is non-null and the `int32` at `history + 0x30 + index * 4` equals `next - latency`. A latency outside 1 to 4 calls only the original. If any in-view view has a result, the entry is marked done and the original runs. If not, an already done entry or one that has skipped `latency` times is marked done and the original runs. Otherwise the skip count is incremented and the original runs with a local copy of the plane whose `w` is `FLT_MAX`; the original then takes its own "camera is behind the reflection" path for every view, draws nothing and releases the reflection renderer normally. The game's own plane, views and renderer are never changed, and the original is always called because it owns and frees the renderer. When the array is full, a new entry overwrites the next slot in round robin.

The hook runs on the render thread only, with no locks, allocation or logging, and the entry array and scan targets are kept across the hook lifetime and cleared on device destroy. In Tracy builds, a `Draw reflection` zone carries the text `waiting for visibility check` when the local plane is passed, or `original` otherwise.

**Why it is safe**

- The original is always called exactly once with the same arguments, except for the local plane copy with `w = FLT_MAX`, which the original already handles as the camera-behind path and still frees the renderer.
- Drawing is skipped only while a reflection has just entered the view, has no visibility result yet, and has skipped fewer than `latency` times. With a result, or after that limit, the original decides. A skipped reflection is never marked done prematurely, and once done it stays done until it leaves the view.
- The occlusion queries are issued by the main view independently of the draw, so skipping the drawing does not stop them.
- The query history uses the same `FindHistory` call and the same index and frame test as the original. Missing view states and latency outside 1 to 4 fall back to the original.
- Limits: a visible reflection can appear two frames late.

**When it steps aside**

- Option off, or `main_renderer`, `proxy` or `plane` is null: calls only the original.
- No view in view: clears matching entries for this id and calls only the original.
- Any in-view view without a view state, or latency outside 1 to 4: calls only the original.
- A visibility result exists: marks the entry done and calls only the original.
- Entry already done or already skipped `latency` times: marks it done and calls only the original.
- Main module `.text` unavailable, pattern missing, any field check failing, or any resolved call not targeting its expected function inside `.text`: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook, clears the entries and keeps the scan targets for the next device.

**Measured effect**

- Fate6 (same spot, 10 turns): all 60 hidden reflection draws were skipped and none was drawn. First stutter 76.8 + 55.9 -> 14.1 + 15.2 ms; later ones 25-38 ms -> 10-13 ms.
- Frames above 16.67 ms: 27 of 1436 in fate5, 3 of 1529 in fate6 (17.5, 17.4 and 16.7 ms, not at a reflection draw). Slowest 1% of frames: 26.4 -> 14.9 ms. Average 10.25 -> 9.63 ms.
- The first stutter disappeared as well, so its first-time pipelines belonged to the hidden reflections.
- No visible reflection was drawn in fate6, so the delay of a visible one is not checked yet.
- Baseline (fate5, school hallway, standing still and turning): 12 stutters at one spot. First 76.8 + 55.9 ms, later ones 25-38 ms followed by 22-28 ms; in each, three planar reflections draw the whole scene in two consecutive frames (6 extra scene draws), then stop.
- Render thread time in these draws: 27 + 14.6 ms in the first stutter, 14-19 ms in the slowest frame of the later ones.
- Limits: a visible reflection can appear two frames late.

**Code**

- File: `src/games/fate-extra/check_reflections.hpp`
- Main functions: `HookDrawReflection`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `DrawReflection` `0x24a4340`; `IntersectBox` `0x3566020`; `FindHistory` `0x246d750`; `GetBufferedFrames` `0x25c0bb0`; view count at main renderer `+0xE8`, view array at `+0xE0`, view state at view `+0x1740`, history map at view state `+0x368`, frame counter at view state `+0x2B4`, reflection id at proxy `+0x74`
- Setting: label `Check Reflections First`, key `CheckReflectionsFirst`

### Keep Screen Textures

**What the game does**

In the school hallway capture (fate7), running through the hallway caused four stutters of 36.7, 32.7, 33.3 and 33.6 ms. Each recreated about 40 screen-sized and shadow textures (312 MB) at unchanged sizes, 17-21 ms on the render thread, in a frame that also adds a streamed map part. A read-only memory log of a second run showed four drops of the render target pool from 555-566 to 231 MB followed by a refill, and no change of any value that `FSceneRenderTargets::Allocate` (`0x252efc0`) compares. One fate7 sample caught the cause: render command `0x1813840` calling `FRenderTargetPool::FreeUnusedResources` (`0x2e9b520`).

The cause is game code, not engine. A game module's startup function (`0x1805fd0`) adds a lambda (body `0x180a750`) to the engine event at `0x5d34430`, which the UWorld constructor (`0x3a67100`) broadcasts. The lambda frees every unused render target. Each streamed map part contains a UWorld, so it runs for every part that loads, not only for a map change.

**What we do**

`keep_screen_textures.hpp` finds `FreeUnusedResources` by its unique 27-byte pattern, then selects the lambda body `FreeUnusedTextures` by matching its 45-byte pattern with wildcards for the call displacement, checking the bytes at `+0x9B`, `+0xA0`, `+0xA7` and `+0xAB`, and requiring the tail call at `+0xAB` to resolve with `ResolveCall` to `FreeUnusedResources`; exactly one match is required. A mismatch logs one warning and installs nothing. It hooks `FreeUnusedTextures`.

When the option is on, the hook returns without calling the original, so the event broadcast does not free the render target pool's unused textures. When the option is off, it calls the original lambda. The hook runs on any thread, passes only its argument on, and writes no state, takes no locks and allocates nothing. In Tracy builds, a `Free screen textures` zone carries the text `skipped` or `original`.

The pool's own cleanup (`TickPoolElements` `0x2ea57f0`, every engine tick) still frees textures unused for more than two frames while the pool is above `r.RenderTargetPoolMin`. A real change of size or format still rebuilds through `Allocate`.

**Why it is safe**

- The lambda only frees unused render targets. Not running it leaves those textures allocated until the engine's own cleanup or a later real size change removes them.
- The engine's per-tick cleanup still frees unused textures above `r.RenderTargetPoolMin`.
- The hook only skips the call when the option is on; with the option off it calls the original with the same argument.
- Limits: unused textures below the pool limit stay in memory, also after a real map change; the cost of adding the map part itself stays.

**When it steps aside**

- Option off: calls the original lambda.
- Main module `.text` unavailable, either pattern missing or not unique, any check byte failing, or the tail call at `+0xAB` not resolving to `FreeUnusedResources` inside `.text`: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook and keeps the scan target for the next device.

**Measured effect**

- fate7 17 of 1682 frames over 16.67 ms with four stutters of 32.7-36.7 ms; fate9 four calls skipped and none of these stutters. Baseline: four stutters of 36.7, 32.7, 33.3 and 33.6 ms in fate7 running through the school hallway; each recreated about 40 screen-sized and shadow textures (312 MB) at unchanged sizes, 17-21 ms on the render thread.
- A read-only memory log of a second run showed four drops of the render target pool from 555-566 to 231 MB followed by a refill.
- Limits: unused textures below the pool limit stay in memory, also after a real map change; the cost of adding the map part itself stays.

**Code**

- File: `src/games/fate-extra/keep_screen_textures.hpp`
- Main functions: `HookFreeUnusedTextures`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `FreeUnusedTextures` lambda `0x180a750`; `FreeUnusedResources` `0x2e9b520`; `TickPoolElements` `0x2ea57f0`
- Setting: label `Keep Screen Textures`, key `KeepScreenTextures`

### Skip Hidden Reflection Objects

**What the game does**

In the toilet mirror capture (fate9), frames took 7-8 ms before the mirror was visible, about 21 ms while it was visible (12 frames over 16.67 ms, worst 33.6 ms) and 9-12 ms after. The reflection costs about 9 ms of render thread time per frame, about 6 ms of it in `InitViews`. The mirror covers 2 % of the screen or less, and 89 % of the objects the game prepares for it lie outside its outline (+0.1 clip space margin). In fate8 the figure was 91 %.

The reflection view culls with the whole screen's frustum. `UpdatePlanarReflectionViewMatrix` (`0x390CBF0`), called per view in `DrawReflection` just before the render, builds the frustum at `view + 0xC20` from the view-projection matrix at `view + 0x3C0` with `GetViewFrustumBounds(out, matrix, use_near_plane=false)` (`0x3565030`).

**What we do**

`skip_hidden_reflections.hpp` finds `InitViews` and `UpdateReflectionView` by unique patterns. Before installation, `ByteCheck` proves three fields of `InitViews`, `ResolveCall` resolves the call at `UpdateReflectionView + 0x2D` to `GetViewFrustumBounds`, `ByteCheck` proves two instruction groups of `GetViewFrustumBounds` and its call at `+0x11` resolves inside `.text`, and a field check on `check_reflections::state.draw_reflection_function` proves the proxy bounds read. A mismatch logs one warning and installs nothing. It hooks `InitViews`.

When `check_reflections.hpp` is drawing a reflection, the hook copies each view's matrix at `view + 0x3C0` and the mirror box `min[3], max[3]` from the proxy at `proxy + 0`, projects the 8 corners, and takes the min and max x/w and y/w clamped to -1..1. It widens that rectangle by a margin of 0.15 and clamps again. The cropped matrix scales and shifts clip x and y around the rectangle's center, leaving columns 2 and 3 unchanged, and `GetViewFrustumBounds` rebuilds the frustum at `view + 0xC20` from it with `use_near_plane = false`. The number and order of planes stay the same; only the four side planes move, and the matrices used for drawing are not touched. All readers of the frustum (visibility, lights, per-object shadows, light hulls and others) use it as "can this affect what the view shows", so casters whose shadow falls into the area stay.

The original `InitViews` is always called once, and its bool result is returned unchanged on every path. The hook runs on the render thread only, with no locks, allocation or logging, and the scan targets are kept across the hook lifetime. In Tracy builds, reflections get a `Prepare reflection` zone with the text `limited` or `original`, the mirror coverage in percent before the margin and the number of visible objects from view 0's visibility bits.

**Why it is safe**

- The drawing matrices are untouched; only the culling frustum of the reflection view narrows before the game prepares it.
- The margin covers small surface bumps, temporal jitter and screen-space effects near the edge.
- Objects outside the outline are still tested by the game's own visibility and shadow checks against the narrowed frustum, so shadows that fall into the visible area stay.
- Limits: floors and ceilings are unchanged because the hook steps aside when the reflection plane is horizontal; the first frames of a reflection still create textures and pipelines; a strongly bumpy wall reflection could miss an object near the mirror's edge.

**When it steps aside**

- Option off, `renderer` is null, view count at `renderer + 0xE8` is not in 1 to 8, view array at `renderer + 0xE0` is null, or `|plane.z| > 0.5`: leaves every frustum untouched and calls only the original.
- A view's projection has any corner with `w <= 1` or any non-finite value: leaves that view alone.
- The widened rectangle is narrower or shorter than 0.01 in clip space: leaves that view alone.
- No current reflection pointer or plane: calls only the original directly.
- Main module `.text` unavailable, pattern missing or not unique, a resolved call failing, or an `InitViews`, `GetViewFrustumBounds` or proxy bounds field check failing: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook and keeps the scan targets for the next device.

**Measured effect**

- Fate10, comparison of two runs (not an on/off test): mirror frames 21.0 -> 13.1 ms, reflection draw about 9 -> 4.6 ms, prepare about 6.2 -> 2.7 ms, objects 550-2000 -> about 100, 2 of 19 mirror frames over 16.67 ms, user saw no visual errors. Whole run 10 of 1816 frames over 16.67 ms, worst 25.6 ms.
- Baseline: fate9, toilet mirror: frames 7-8 ms before, about 21 ms while visible (12 frames over 16.67 ms, worst 33.6 ms), 9-12 ms after. The reflection costs about 9 ms of render thread time per frame, about 6 ms of it in `InitViews`.
- Limits: floors and ceilings unchanged; the first frames of a reflection still create textures and pipelines; a strongly bumpy wall reflection could miss an object near the mirror's edge.

**Code**

- File: `src/games/fate-extra/skip_hidden_reflections.hpp`
- Main functions: `HookInitViews`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `InitViews` `0x25f2440`; `UpdateReflectionView` `0x390cbf0`; `GetViewFrustumBounds` `0x3565030`; view-projection matrix at view `+0x3C0`, frustum at view `+0xC20`, view count at renderer `+0xE8`, view array at `+0xE0`, mirror box at proxy `+0`, visibility bits at view `+0x1750`
- Setting: label `Skip Hidden Reflection Objects`, key `SkipHiddenReflections`

### Skip Hidden Shadows

**What the game does**

`SetupInteractionShadows` (`0x26977c0`) and per-primitive shadow setup `SetupPrimitiveShadows` (`0x2688020`) create dynamic shadows for primitives. They also run for primitives that are not visible in any view.

**What we do**

`skip_hidden_shadows.hpp` finds both functions by unique byte pattern scan (no RVAs or `ByteCheck` field proofs; the reads use offsets `renderer + 0xE0`/`0xE8` for views, view stride `0x6860`, relevance map at `view + 0x1810`/`0x1818` with 16-byte entries, flags at `+8` bit 14 `0x4000` `bInitializedThisFrame`, and `PackedIndex` at `primitive + 0x118`). When the option is on and the primitive is not visible in any view, the hook skips per-object dynamic shadow creation: `HookSetupInteractionShadows` returns before calling the original, and `HookSetupPrimitiveShadows` returns 0. If `PackedIndex` is negative or out of range, any view data is null or the view count is not 1..16, or the relevance entry is unavailable, the primitive is treated as visible and the original runs unchanged. The option is a Tracy-only toggle (`SkipHiddenShadows`, default On) in the **Performance** section; Release builds always have it enabled. Targets are scanned once per process and kept across device recreation; hooks are installed at `init_device` and removed at `destroy_device`.

**When it steps aside**

- Option off: both hooks call the original unchanged.
- Renderer or primitive is null, views/visibility data is missing or invalid, or the primitive is visible in any view: original runs.
- Main module `.text` unavailable: one warning, nothing installed. Either pattern missing: one warning, that hook is not installed and the other still installs. Detour install throws: one error and the targets are cleared. Non-D3D12 device: nothing installed.

**Measured effect**

- Verified working in-game by the user with a major CPU performance gain.

**Code**

- File: `src/games/fate-extra/skip_hidden_shadows.hpp`
- Main functions: `HookSetupInteractionShadows`, `HookSetupPrimitiveShadows`, `IsPrimitiveVisibleInAnyView`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `SetupInteractionShadows` `0x26977c0`; `SetupPrimitiveShadows` `0x2688020`
- Setting: label `Skip Hidden Shadows`, key `SkipHiddenShadows`

### Create Character Shadows When Needed

**What the game does**

Every character's toon material component owns a 1024x1024 R16F render target (2 MB, property `DecompressShadowMapTexture` at `component + 0x4A0`, size from `r.ToonMaterial.DecompressShadowMapRTSize`). It is created when the component starts and every time the character is switched on, and released when it is switched off. fate10: 71 creations in 14 s, 0.4-0.9 ms each on the render thread, 20 of them within about 9 ms near the toilets (8 ms, frame 25.6 ms). fate5 (only turning the head): 66. The only reader is the game's unpack step, which draws the environment shadow into it later. The lead checked all accesses to the field in the game's code.

**What we do**

`character_shadows.hpp` finds `CreateRenderTarget2D` (`0x369CDF0`), `SetCharacterActive` (`0x1524ED0`) and `DrawMaterialToRenderTarget` (`0x369DE30`) by unique byte patterns, and finds the two create call sites (activate at `0x1524FD0` and start at `0x150E297`) and the unpack call site (`0x1525F48`) by unique patterns that include bytes before and after the `E8` call. Before installation, `ResolveCall` proves both create call targets resolve to `CreateRenderTarget2D` and the unpack call target resolves to `DrawMaterialToRenderTarget` inside `.text`, and `ByteCheck` proves the interface offset and ignores-switching fields in `SetCharacterActive`. It installs detours for all three functions in one batch.

State is a map keyed by component with a pending texture description: width, height, format, the four clear color floats copied, and auto-generate-mips. One `std::mutex` guards the map; it is never held while calling a game function.

In `HookCreateRenderTarget2D`, the hook takes the return address with `_ReturnAddress()` in the hook itself. A call from any other site runs the original only. At one of the two create sites, when the option is on and the component and clear color are non-null, the hook stores the pending description (overwriting an older one) and returns null; the game stores the null, which every user of the field already handles. When the option is off, it erases the component's entry and calls the original.

In `HookSetCharacterActive`, the hook reads `*active` before the call (a null pointer counts as active), calls the original once, keeps its bool result and returns it unchanged. When the character is inactive and the byte at `self + 0x479` is 0 (it does not ignore switching), it erases the pending entry of the component at `self - 0xB0`, because the game would have released the texture.

In `HookDrawMaterialToRenderTarget`, a call from any other site, with a non-null render target, or with a null component runs the original with unchanged arguments. At the unpack site with a null render target, the hook takes and erases the component's pending entry; if there is none, it runs the original unchanged because the game had no texture either. Otherwise it creates the texture with the original `CreateRenderTarget2D` and the stored arguments, stores the result at `component + 0x4A0`, and calls the original draw with it. The game reads the field again right after the call, so the store happens first. This path never checks the option, so it also works when the option is switched off in between.

On `destroy_device` the three hooks are removed. The pending map is kept: entries only matter to this module, and a component without a texture simply draws nothing, as when inactive. In Tracy builds, the create hook has a `Delay character shadow` zone when it delays a creation, and the draw hook has a `Create character shadow` zone around the delayed creation.

**Why it is safe**

- The game stores the null returned by `CreateRenderTarget2D`, and every user of the field already handles a null texture; the texture is created with the game's own function and stored arguments before the game draws into it.
- `SetCharacterActive` returns the original bool result unchanged for the caller, and reads `*active` before the call. The pending entry is only erased for an inactive character that does not ignore switching, matching when the game releases the texture.
- Only the three recognized call sites change behaviour; every other caller of the three functions runs the original unchanged.
- The map is guarded by a mutex that is never held while calling a game function, and the delayed creation path does not check the option, so turning it off between delay and when it is first needed (unpacked) still creates the texture the unpack step needs.
- Limits: the cost of creating the texture moves from when a character is switched on to when it is first needed (unpacked), which can be in a different frame; characters that are switched on but never needed do not create a texture until they are needed.

**When it steps aside**

- Option off: `HookCreateRenderTarget2D` erases the component's entry and calls the original; pending entries from before the toggle are still created by the draw hook when needed.
- Call return address is not one of the three sites, render target is non-null, component is null, or no pending entry exists: only the original runs unchanged.
- Character active, null `active`, or ignores-switching byte nonzero: only the original runs and no entry is erased.
- Main module `.text` unavailable, pattern missing or not unique, a resolved call outside `.text` or not matching the expected function, or the `SetCharacterActive` field check failing: one warning, nothing installed.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes all three hooks and keeps the scan targets for the next device; the pending map is kept.

**Measured effect**

- New fate11 capture, comparison of two runs (not an on/off test): 4 of 1749 frames over 16.67 ms, worst 18.1 ms, compared with fate10 at 10 of 1744 frames over 16.67 ms, worst 25.6 ms; 115 creations delayed, 0 needed during the capture. Baseline: fate10: 71 creations in 14 s, 0.4-0.9 ms each on the render thread, 20 of them within about 9 ms near the toilets (8 ms, frame 25.6 ms). fate5 (only turning the head): 66.
- Limits: the texture creation cost moves to when the character is first needed (unpacked); characters switched on but never needed do not create the texture.

**Code**

- File: `src/games/fate-extra/character_shadows.hpp`
- Main functions: `HookCreateRenderTarget2D`, `HookSetCharacterActive`, `HookDrawMaterialToRenderTarget`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `CreateRenderTarget2D` `0x369CDF0`; `SetCharacterActive` `0x1524ED0`; `DrawMaterialToRenderTarget` `0x369DE30`; create call sites in activate `0x1524FD0` (return `0x1524FD5`) and start `0x150E297` (return `0x150E29C`); unpack call site `0x1525F48` (return `0x1525F4D`); component render target at `component + 0x4A0`, interface at `self - 0xB0`, ignores-switching byte at `self + 0x479`
- Setting: label `Create Character Shadows When Needed`, key `CreateCharacterShadowsWhenNeeded`

### Reuse Overlap Results

**What the game does**

`BP_HXEnvironmentShadow_C` keeps its shadow characters in a Box component. Its script calls `GetOverlappingActors(Box, BP_HXCharacter_C)` 267 times in one game tick with the same 133 results, because a Blueprint loop re-evaluates the pure node on every iteration (fate15/fate17). `GetOverlappingActors` at RVA `0x34E7B20` reads the component's overlap list (data pointer at `component + 0x360`, count at `+0x368`, element stride `0x8C`), resolves each element's 8-byte `FWeakObjectPtr` at `element + 0x74` to the other component, filters its owner actor (`component + 0xA0`) by class and adds matches uniquely; with count over 12 it goes through a `TSet` (the expensive path). It empties `out` (count at `out + 8`), grows it with the engine's `ResizeTo` at RVA `0x8A4C00` (call at `+0x52`) when needed, and stores the resulting pointers. In fate17 this loop takes 6.25 ms of a 29.7 ms cutscene-camera-switch frame.

**What we do**

`overlap_cache.hpp` hooks `GetOverlappingActors`; the hook and its zone moved here from `update_stats.hpp`. The hook passes straight through unless it is on the game thread, the option is on, the component and output are non-null, and the overlap count is above 12. It builds a fingerprint from the component pointer, class filter pointer, game tick number, overlap data pointer, overlap count, and a 64-bit FNV-1a hash of the 8-byte `FWeakObjectPtr` at `element + 0x74` of every element. One cached entry holds the fingerprint and the result pointers. On a matching fingerprint it sets the output count to 0, calls `ResizeTo(out, n)` only when `n` exceeds the output capacity (`out + 0xC`), copies the cached pointers in the original's order and sets the count to `n`. Otherwise it calls the original, saves the fingerprint, and copies the output into the cache. The game tick number is `game_tick::state.tick_count`, incremented in the engine tick hook after the original tick returns. In Tracy builds, the zone `Overlap query` has text `reused n` or `new n`. The previous measurement hook, its zone, pattern and state were removed from `update_stats.hpp`. The option being off clears the cache, and `destroy_device` removes the hook and clears the cache.

**Why it is safe**

- The fingerprint contains every input the original reads for its answer: the component, the class filter, the game tick, and the overlap data pointer, count and weak pointers. A change in the list or filter gives a new query.
- The cached result is the original's own output, in the same order. The output is emptied, grown with the game's own `ResizeTo` when the cached count exceeds its capacity, and filled before its count is set.
- Only game-thread queries with more than 12 overlaps use the cache; other threads and small lists call the original unchanged.
- Before installation, `ByteCheck` proves the overlap list fields; `ResolveCall` proves the calls at `+0x52` and `+0x1EB` resolve to the same resize function and the call at `+0x84` resolves to the `game_objects` object table pattern. A mismatch logs one warning and installs nothing.
- Limits: applies only to lists of more than 12 overlaps, and only inside one game update. Every first query of a tick and every different fingerprint runs the original.

**When it steps aside**

- Option off: clears the cache and calls the original.
- Not on the game thread, component or output null, overlap count 12 or less, or overlap data null: calls the original unchanged.
- Main module `.text` unavailable, pattern missing or not unique, a field or call check failing, or a target outside `.text`: one warning, setting hidden, nothing installed.
- Non-D3D12 device or a failed detour install: nothing installed. Device destroy removes the hook and clears the cache; the scan target is kept for the next device.

**Measured effect**

- Not measured yet. Evidence: `BP_HXEnvironmentShadow_C` calls the query 267 times with the same 133 actors; 6.25 ms of a 29.7 ms frame in fate17.

**Code**

- File: `src/games/fate-extra/overlap_cache.hpp`
- Main functions: `HookGetOverlappingActors`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `GetOverlappingActors` `0x34E7B20`; `ResizeTo` `0x8A4C00` (call at `+0x52`)
- Setting: label `Reuse Overlap Results`, key `ReuseOverlapResults`

### Size Scene Textures Early

**What the game does**

`FSceneRenderTargets::ComputeDesiredSize` at RVA `0x2532470` chooses the size of the shared scene render textures on the render thread. With `r.SceneRenderTargetResizeMethod` set to 2 (grow only) by Keep Scene Texture Size, the size only grows during a session, but every new session starts at the view size. When the first dialogue portrait appears, the desired size grows from 1280x720 to 1400x1440 and the engine releases and recreates about 65 scene textures at the new size on the render thread: 31 ms of the 50.2 ms frame 1649 in fate17. The function is `FIntPoint* (void* scene_targets, FIntPoint* out, const void* view_family)` and returns `out` with two `int32` values (`x` at `out`, `y` at `out + 4`). Its prologue `40 53 41 56 48 83 EC 38` is not hooked by UE4SS. Keep Scene Texture Size avoids every later resize but not this first one.

**What we do**

`scene_texture_early.hpp` hooks `ComputeDesiredSize`, found by a unique pattern from its start. It calls the original first. While Size Scene Textures Early and Keep Scene Texture Size are both on, and a remembered size matches the current back buffer size, it raises `out` to the component-wise maximum of the original result and the remembered size. It tracks the largest x and largest y returned by the original (before our maximum) since start in atomics; when either exceeds the remembered size for the current back buffer size, the pair is saved under the current back buffer size and written later by the present callback as `BWxBH=WxH` in ReShade config section `renodx-fate-extra`, key `SceneTextureSize` (one back buffer size; a new resolution replaces it). The config is read once at initialization. Back buffer size comes from `init_swapchain` and is kept in atomics. The render thread never writes the config; the present callback writes it only when the value changed. In Tracy builds, the zone `Size scene textures early` appears on a call where our maximum changed `out`, with text `WxH -> WxH`.

**Why it is safe**

- Before installation, `ByteCheck` proves the two `FIntPoint out` fields written at `ComputeDesiredSize + 0x172` and `+0x176`; a mismatch logs one warning and hides the setting.
- The hook only raises the desired size to a size the game itself requested and used before for the same back buffer size. The game's own grow-only mode and texture creation still create and resize the textures.
- Both Size Scene Textures Early and Keep Scene Texture Size must be on; otherwise the hook passes the original result through unchanged, so turning Keep Scene Texture Size off restores the game's requested-size behaviour.
- The config value is parsed and validated as `BWxBH=WxH` with positive dimensions. The render thread only updates memory; the present callback writes the single config value when it changed.
- Limits: needs one portrait at that resolution first (learned once, then remembered across sessions); keeps the textures large from the start and uses the same video memory as after the first portrait.

**When it steps aside**

- Option off or Keep Scene Texture Size off: calls the original and returns its result unchanged, without learning.
- No remembered size for the current back buffer size (first session or after a resolution change): passes the original result through while learning the largest size.
- Original result is already at least the remembered size: `out` is unchanged and no Tracy zone is created.
- Main module `.text` unavailable, pattern missing or not unique, or a desired-size field check failing: one warning, setting hidden, nothing installed.
- Non-D3D12 device or a failed detour install: nothing installed. Device destroy removes the hook and keeps the scan target for the next device.

**Measured effect**

- Not measured yet. Evidence: fate17 frame 1649 is 50.2 ms; the first portrait of a session grows about 65 scene textures to 1400x1440 on the render thread, 31 ms.

**Code**

- File: `src/games/fate-extra/scene_texture_early.hpp`
- Main functions: `HookComputeDesiredSize`, `OnInitSwapchain`, `OnPresent`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: `ComputeDesiredSize` `0x2532470`
- Setting: label `Size Scene Textures Early`, key `SizeSceneTexturesEarly`
- Config: section `renodx-fate-extra`, key `SceneTextureSize`, value `BWxBH=WxH`

Starting at the larger scene texture size has the same occlusion depth rounding issue; see [Correct Occlusion Depth](#correct-occlusion-depth).

### Build Only Last Text

**What the game does**

When a novel message changes, the script calls `GenerateText` on the message window's multiline text box. One game tick can call it several times on the same text box: in the fate22 capture, 7 calls on `WBP_RecTextMultiLine`, 6 of them in one frame, about 24 ms in total. Each call parses the text, clears and rebuilds every row and character widget, and only the last text can stay visible. Between calls the script calls `SetLastLineNextIconVisibility`, which changes only the icon visibility of the last row and stores nothing on the text box.

The subtitle window is also reused. When it is shown, `ApplyConfig` (`0x1905B20`) copies the settings and then builds all rows for the text still stored in the box, the old subtitle, which costs 3.3 to 4.4 ms. The tail of `ApplyConfig` is the `GenerateText` body inlined: when the stored `FString` at `widget + 0x530` has `num` (the `int32_t` at `+0x538`) greater than 1, it sets `+0x504 = +0x494`, sets `+0x500 = 1.0f`, calls `ParseText(widget, &widget->text)`, calls `CreateCharacters(widget, 0, rows - 1, 1)`, sets `+0x50C = 0` and runs one init call per character. In the same tick `GenerateText` arrives with the new text; the deferred build then clears the old rows (2.6 to 3.6 ms) and builds the new ones.

**What we do**

`last_text_only.hpp` hooks the `GenerateText` body, the `SetLastLineNextIconVisibility` body, `FSlateApplication::Tick`, `ApplyConfig` and `UWidget::ForceLayoutPrepass`, and patches the native function pointers of the text box class's other UFunctions (data, not code) so that other text box functions flush a pending text first. Before installation, `game_objects::Initialize` proves the object table fields used for liveness; `ByteCheck` proves the `UStruct` fields at `+0x5F`, `+0x168` and `+0x1AF` used when walking the class; the `GenerateText` exec thunk is found with `FindUniquePattern(..., accept)` where the call at `+0x75` resolves to the `GenerateText` body (return site thunk `+0x7A`); `SetLastLineNextIconVisibility`, `FSlateApplication::Tick` and `ForceLayoutPrepass` are found by unique patterns. `ApplyConfig` is checked with `ByteCheck` for the stored text field at `+0xB0` and its length at `+0xBE`, and `ResolveCall` requires the calls at `+0xE4` and `+0xFB` to resolve to the same `ParseText` and `CreateCharacters` targets as the body `+0x23` and `+0x3A`. If `UStruct` or another required check fails, one error is logged and Build Only Last Text is unavailable (Split Subtitle Work and Reuse Subtitle Letters stay off with it). If either new `ApplyConfig` pattern or check fails, one error is logged, neither new hook installs, and the existing part works as before. `FString` is `{ wchar_t* data; int32_t num; int32_t max }`, with `num` including the terminator. Initialization runs before `update_stats`, so it scans the `GenerateText` exec thunk before `update_stats` detours it.

On the game thread, when the option is on, `GenerateText` is called from the exec thunk return site, not inside the Slate tick, and the `FString` is sane (non-null data, `num` from 1 to 65536 with a terminator at `data[num - 1]`), the hook copies the text into an own buffer, roots the widget with `game_objects::Keep`, records it in a pending list and returns without building. A new call on the same widget replaces the copied text, clears the recorded icon and counts the replaced build as dropped. Any other body call, including an empty or malformed `FString` or a call inside the Slate tick, flushes that widget's pending entry first and then calls the original. `SetLastLineNextIconVisibility` while the widget has a pending entry records the value and returns without calling the original.

`HookSlateTick` runs the flush and the guard only on the game thread; on any other thread it calls the original directly and returns, so `state.in_slate_tick` is only read and written on the game thread. On the game thread it flushes the pending entries that do not wait, then calls the original with `state.in_slate_tick` set to true through a guard object that restores the previous value on exit. With Split Subtitle Work on, subtitle lines are kept through the input tick and the layout tick and built after the layout tick, as described under that option. During the tick the flush for this frame has already run, so `GenerateText` no longer defers and `ApplyConfig` does not defer.

On the game thread, with the option on, not inside the Slate tick and a sane stored `FString` (non-null data, `num` from 2 to 65536, terminator at `data[num - 1]`), `ApplyConfig` installs the Func slots and records the stored text in the pending list with icon `-1`; if the widget already has a pending entry, its newer text is kept and only its icon is cleared because the rebuild creates new rows. It writes 0 to the stored `num` field at `+0x538`, calls the original so it only applies the settings (`+0x540 = 1` is still set by it), and writes the old `num` back through a guard object. The data pointer and `max` are not touched. Otherwise it flushes that widget's pending entry, calls the original and returns.

On the game thread, when entries are pending, `HookForceLayoutPrepass` flushes all pending entries first, then calls the original, also inside the Slate tick, so a script that measures the window in the same tick sees the text.

Flush removes the entry from the list first, releases the widget if we rooted it, and if the entry is still alive (the object table item at the recorded index, pointer, flags and serial still match), calls the original `GenerateText` body with a temporary `FString` over the copy, then calls the original icon body with the recorded icon when one was set. Pending entries are flushed in order at the start of `FSlateApplication::Tick` and in `ForceLayoutPrepass`, when another text box function is called on the widget, and when a non-return-site body call arrives. Turning the option off stops new deferrals; entries already pending still flush at those points.

On the first deferred body call the hook walks from the widget's class through superclasses to the `GenerateText` UFunction, finds its Func slot by the remembered exec thunk address, and patches every other UFunction child of that class whose Func slot points inside `.text` with one of 64 trampolines. A trampoline flushes the context widget's pending entry first, except for `SetLastLineNextIconVisibility` (its body hook decides), then calls the original. On device destroy the slots are restored where they still hold our trampoline and the table is cleared. Destroy also drops pending entries, releasing the ones we rooted, without flushing.

In Tracy builds, a `Text build` zone with text `dropped <n> chars <num> text=<preview>` surrounds each flush, where the preview is the first 40 characters of the text in UTF-8 with CR and LF replaced by spaces, the patched UFunction trampolines keep the `Text box call` zone with the function name, widget pointer and caller object name, and a `Text rebuild deferred` zone with text `chars <num>` surrounds the `ApplyConfig` deferral. Release builds have no zone or measurement strings.

**Why it is safe**

- Only calls from the `GenerateText` exec thunk return site are deferred, and not while the Slate tick runs. Rebuilding the text box earlier in the same tick has no visible effect because only the last text stays visible; the recorded icon visibility is applied after the final build. With Split Subtitle Work on, subtitle lines are built after the layout tick.
- The widget is rooted with `Keep` and released on flush or destroy. Flush checks the object table index, pointer, flags and serial before calling the game, never reading the widget memory, and the text is copied into an own buffer.
- The pending entry is removed from the list before any game call.
- Between builds, every other text box UFunction call flushes the pending entry first, except `SetLastLineNextIconVisibility`, whose effect is recorded and applied later.
- For the reused subtitle window, the original `ApplyConfig` still applies the settings and only the inlined rebuild is skipped by zeroing the stored text length; the old length is restored by a guard object, and the data pointer and `max` are untouched. The stored text is the same text the original would have built, and the newer pending text wins in the same tick.
- `ForceLayoutPrepass` (also inside the Slate tick) and calls inside the Slate tick flush any pending text before measuring or drawing the widget, so scripts and Slate see the same text as without the option.
- Turning the option off stops new deferrals; pending entries still flush at the next text box call, Slate tick, layout prepass or destroy.

**When it steps aside**

- Option off: body and `ApplyConfig` calls flush that widget's pending entry and call the original; the icon hook calls the original when nothing is pending; the Slate tick and layout prepass hooks still flush pending entries.
- Not on the game thread: every hook passes straight through; `HookSlateTick` calls the original directly without flushing or touching `state.in_slate_tick`, so the flag is only used on the game thread.
- Inside the Slate tick: `GenerateText` flushes and calls the original immediately; `ApplyConfig` flushes that widget's pending entry and calls the original; `ForceLayoutPrepass` flushes pending entries and calls the original.
- Body call from another return address: flushes that widget's pending entry, then calls the original.
- `ApplyConfig` with a missing or malformed stored `FString` (null data, `num` outside 2 to 65536, or no terminator at `data[num - 1]`): flushes that widget's pending entry, then calls the original.
- `ForceLayoutPrepass` with nothing pending: calls the original only.
- Widget no longer alive at flush (object table item missing, or pointer, flags or serial differ): releases it if we rooted it and skips the game calls.
- Main module `.text` unavailable, `game_objects` unavailable, a required pattern missing or not unique, the `UStruct` field check failing, or the call at thunk `+0x75` not resolving to the body: one error, nothing installed, setting hidden; Split Subtitle Work and Reuse Subtitle Letters stay off with it.
- `ApplyConfig` or `ForceLayoutPrepass` pattern missing or not unique, an `ApplyConfig` field check failing, or its resolved call targets not matching the body, while the existing targets are valid: one error, neither new hook installs, the existing part of the feature works as before.
- Class, `GenerateText` UFunction or Func slot not found when patching slots: one error, no slot patching.
- More than 64 text box UFunctions: one error, remaining functions are not patched.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy drops pending entries, removes the hooks and restores the patched slots; scan targets are kept for the next device.

**Measured effect**

- Fate25: old subtitle not rebuilt in 10 of 10 cases. Evidence: 7 `GenerateText` calls on `WBP_RecTextMultiLine` in one tick, 6 in one frame, about 24 ms; the only text box function called between them was `SetLastLineNextIconVisibility`.
- Second case, fate24: the subtitle window is reused; `ApplyConfig` rebuilds the old stored subtitle (3.3 to 4.4 ms), then the deferred build clears the old rows (2.6 to 3.6 ms) and builds the new ones. Expected saving: about 6 to 8 ms per subtitle.

**Code**

- Files: `src/games/fate-extra/last_text_only.hpp`; hooks moved out of `update_stats.hpp`; option and registration in `options.hpp` and `addon.cpp`
- Main functions: `HookGenerateTextBody`, `HookSetLastLineNextIconVisibility`, `HookApplyConfig`, `HookForceLayoutPrepass`, `HookSlateTick`, `FlushEntry`, `FlushAll`, `InstallFuncSlots`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `GenerateText` body `0x18F93F0`; `GenerateText` exec thunk `0x1AC7BE0` (call at `+0x75`, return site `+0x7A`); `SetLastLineNextIconVisibility` `0x191B730`; `FSlateApplication::Tick` `0x1FEFD70`; `ApplyConfig` `0x1905B20` (inlined body checks `ParseText` and `CreateCharacters` call targets shared with `GenerateText` body `+0x23` and `+0x3A`); `UWidget::ForceLayoutPrepass` `0x3141470`
- Setting: label `Build Only Last Text`, key `BuildOnlyLastText`

### Prepare Fonts Once

**What the game does**

About 93-98% of the time spent loading letters is FreeType running a font's setup program again for every letter. On the main thread that was 15.6-19.3 ms per scene, 5.5 ms at the first subtitle and 7-8 ms at the first message window. Slate sets the font size before every letter (`0x1F097E0` -> `FT_Set_Pixel_Sizes` `0x43D5D10`), also when it is the same size. The next letter load finds the size not prepared: `tt_size_ready_bytecode` (`0x43F4FF0`) scales the font's control values, clears the work memory and runs the setup program (`0x43F54A0`). The size request `0x43F5180` sets `cvt_ready` to -1 without comparing the old size.

**What we do**

`font_setup.hpp` hooks `tt_size_ready_bytecode` at `0x43F4FF0`, found by a unique byte pattern. Before installation, `ByteCheck` lists prove fields of `tt_size_ready_bytecode`, the init function resolved from `prepare + 0x19`, the setup function resolved from `prepare + 0x175`, the metrics copy resolved from `setup + 0x2D` and `FONT_LOAD_PATTERN`, and `ResolveCall` requires the call at `font_load + 0xB1` to resolve to `prepare`; a mismatch logs one warning and Prepare Fonts Once is unavailable. It keeps the result of the setup and puts it back when the inputs are the same. The key contains the size and face pointers, setup program pointer and size, the pedantic flag, the metric and scaled metric bytes, the four mode flag bytes, the counts and pointers of every stored region, and the raw control values. On a match it copies the saved control values, storage, twilight original and current arrays, function and instruction tables and setup state back, sets `cvt_ready` to 0 and returns 0 without calling the game. Otherwise it calls the original once; if that returned 0 and `cvt_ready` is 0, it stores the inputs and the resulting regions. A new size object (`bytecode_ready < 0`) drops all entries for that size pointer before the original runs and reads the counts and pointers after it. The table holds 32 entries with the oldest replaced, and each entry keeps one byte buffer allocated at the size it needs. Any doubt, allocation failure or exception calls the original once and does not cache.

The setting `Prepare Fonts Once` in `Performance`, default on, applies live. Turning it off drops stored entries and calls the original with no lookup. In Tracy builds, `Prepare font` zones cover every original run that does setup work (a new size object or `bytecode_ready == 0` with `cvt_ready < 0`), with the pixel size from the metrics struct as text; immediate returns are not counted. Plots `Font setups run`, `Font setups reused` and `Font setup differences` are running totals. Every 16th reused setup runs the original in its own `Check font setup` zone without counting it as a run, compares the saved control values, storage, twilight and state against the original result, leaves the original result in place and logs one warning with the first difference. Release builds contain none of this.

**Why it is safe**

- The setup program is a pure function of the font and the size. The same inputs produce the same result, so letters look the same for any text, language and menu, including the first time a scene is seen.
- Every input read by the setup is in the key. On a match, only the listed regions are restored and `cvt_ready` is set to 0; the rest of the size is untouched.
- A new size object at a reused address drops old entries for that size pointer first, and its pointers and counts are read only after the original ran, so an old entry can never be matched.
- Doubt (null or mismatched pointers and counts), allocation failure and exceptions fall back to one original call. The toggle off drops stored entries, skips lookup and calls the original.
- Limits: the first letter of each font size still pays once, and only 32 entries are kept. The twilight arrays at `+0x170`/`+0x178` are left alone because the original does not reset them and the interpreter does not read them for twilight points.

**When it steps aside**

- Option off: clears stored entries and calls the original directly.
- `bytecode_ready > 0` or `cvt_ready >= 0`: calls the original and returns without a cache lookup or storing.
- New size object (`bytecode_ready < 0`): drops entries for that size pointer, calls the original, then stores only if it succeeded and `cvt_ready` is 0.
- Face, context, setup program, metrics or a region pointer/count is missing or inconsistent, or building the key fails: calls the original once.
- Original returns an error, or returns 0 with `cvt_ready` not 0: nothing stored.
- Pattern missing, non-unique, a field or call check failing, main module `.text` unavailable or detour install fails: one warning/error, nothing installed. Device destroy removes the hook and drops stored entries, keeping the scan target for the next device.

**Measured effect**

- Calculated from the trace breakdown, not yet measured in the game: letters 15.6-19.3 ms per scene -> about 1-1.5 ms; first subtitle tick about -5 ms; first message window about -7 ms (that tick 20.6 -> about 13.6 ms, below 16.6 ms). The rest of a subtitle tick (widgets about 5 ms, layout about 2 ms) stays.

**Code**

- Files: `src/games/fate-extra/font_setup.hpp`; option in `options.hpp`; registration in `addon.cpp`
- Main functions: `HookPrepareFont`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: `0x43F4FF0` (`tt_size_ready_bytecode`)
- Setting: label `Prepare Fonts Once`, key `PrepareFontsOnce`

### Unpack Textures On One Core

**What the game does**

Texture data arrives in packed 64 KB blocks. The engine unpacks each block as its own task, on up to 14 threads at once; the CPU has 8 real cores. While 3-5 workers are busy, the main thread runs 1.6x slower because it shares its core with them. In every slow tick with busy block workers (28/30/31/32, 38 ticks), the requests came from texture streaming; the loading thread requested nothing. The texture loading limit (M70) halved the load, but fate32 still has 7 such ticks.

**What we do**

`texture_unpacking.hpp` hooks the block task function at `0x32CF280`, found by a unique byte pattern. Before installation, `ByteCheck` proves the request pointer field in the block function resolved by `ResolveCall` from `+0x26`, the read-request flags field at `+0x10E`, and the pak read request call at `+0x596` resolving to the read-request constructor; a mismatch logs one warning and the feature is unavailable. It reads the block at `task + 0x18`, the request at `block + 0` and the request flags (u32) at `+0xB0`. Streaming requests (texture and mesh streaming) have bit 0x200 set; the loading thread uses flags 0-5, with 0x100 when reading ahead. If the bit is missing, a pointer is null or the option is off, it calls the original directly. The meaning of the `0x200` bit has no proof; it only selects which blocks run on one core.

Otherwise at most one streaming block is unpacked at a time. If no block is running, the worker takes the slot and runs its task. If one is running, the task is appended to a waiting list and the hook returns, so the engine sees a task still queued and nothing waits in the blocked thread. The worker holding the slot calls the original with its own arguments, then takes the oldest waiting task and repeats until the list is empty, or marks the slot free. The original always runs outside the lock. The waiting list is a ring in one vector that only grows; if appending fails for lack of memory, that task runs directly. Turning the option off while tasks wait lets the holder finish the list; the hook then runs new streaming tasks directly. Loading-thread and non-streaming tasks are never held back and keep running at the same time.

The setting `Unpack Textures On One Core` in `Performance`, default on, applies live. On device destroy the hook is removed; the destroy handler waits up to 2 seconds for the holder to finish its list before clearing it, because at process exit the holder may already be gone and an endless wait would hang the game on closing. In Tracy builds, an `Unpack textures` zone around the holder's loop carries the number of blocks as text, and plots `Texture blocks waiting` and `Texture unpack delay ms` (how long the oldest finished block waited). Release builds contain none of this.

**Why it is safe**

- Only streaming block tasks (flag bit 0x200) are limited. Loading-thread blocks and non-streaming tasks take the original path immediately and run at the same time as a streaming block.
- A task that finds the slot busy is queued, not paused, so no worker holds the allocator lock while waiting. The original always runs without the lock held, with the same task, `new_tasks` and thread arguments.
- The waiting list is an unbounded-growing ring, so new tasks are not lost. When one task is taken, tasks run in arrival order; a task arriving as the holder finishes is picked up before the slot is marked free. A failed append runs the task directly instead of losing it.
- The hook is removed on device destroy, and the destroy handler waits for the holder to finish the list, with a 2 second timeout so closing the game cannot hang forever. Null pointers, null requests and non-D3D12 devices fall back to the original.
- Limits: code that stops and waits for a streamed texture waits for one core. No such wait was seen in the traces, but loading screens and battles were not checked; the delay plot shows it.

**When it steps aside**

- Option off: calls the original directly; tasks already waiting are still finished by the holder.
- Block, request pointer, task pointer or flag bit 0x200 missing: calls the original directly.
- Waiting-list append allocation fails: calls the original for that task directly.
- Pattern missing or non-unique, a field or call check failing, main module `.text` unavailable or detour install fails: one warning/error, nothing installed. Device destroy removes the hook and waits up to 2 seconds for the holder to finish any waiting tasks.

**Measured effect**

- Calculated from measured trace slowdown factors, not yet measured in the game: slow ticks 22 -> 18 (fate28), 36 -> 33, 39 -> 36, 26 -> 21 (fate32). 5 of the 7 texture ticks of fate32 go away.
- With the 20 MB loading limit, textures arrive at most 25-28 ms later in the simulation with the measured work, before counting that workers no longer wait for each other's locks. This is calculated from traces, not yet measured in the game.

**Code**

- Files: `src/games/fate-extra/texture_unpacking.hpp`; option in `options.hpp`; registration in `addon.cpp`
- Main functions: `HookUnpackTextureBlock`, `OnInitDevice`, `OnDestroyDevice`
- Target RVA: `0x32CF280`
- Setting: label `Unpack Textures On One Core`, key `UnpackTexturesOnOneCore`

### Update Visible Characters First

**What the game does**

On a cutscene camera cut the game fully updates all 45 characters in one frame. The cutscene component tick at `0x1572AE0` calls the camera manager (`0x3602DA0`), the view target actor (`0x385D250`) and the pass (`0x15770B0`). The pass calls the full character update `0x153D160` for every character through its vtable slot `+0x438`, so the characters off screen do their full update in the same frame as the ones the new camera can see. The full update uses the component owner at `+0xA0`, the mesh array at `+0xB8` with count at `+0xC0`, and the `AlwaysUpdate` byte at `+0x1C0`. Scene bounds are at `+0x100` (origin, extent, radius); the actor root component is at actor `+0x130`. Camera components are at actor `+0x228`; `FieldOfView` is at `+0x250`; cine camera sensor width and focal length are at `+0x8FC` and `+0x978`.

**What we do**

`visible_characters.hpp` finds the cutscene tick anchor by pattern and resolves its calls at `+0x7A`, `+0x8D` and `+0x2B3` with `ResolveCall`; the pass is checked against its own pattern and equals the resolved pass target, and the full update is found by pattern. Before installation, `ByteCheck` lists prove fields of `game_objects::Rename`, the view target actor, the cine camera tick, the camera and cine camera views, the toon material tick, the mesh fill, the full update and the bounds update, and `ResolveCall` resolves the calls at `cine_camera_view + 0x18` and `+0x26` and `toon_tick + 0x5F`; `game_objects::Initialize` proves the shared game-object fields. A mismatch logs one warning and Update Visible Characters First is unavailable. It hooks the pass and the full update, and `game_tick.hpp` calls `OnGameTick()` before the engine tick.

On the game thread with the option on, the pass hook reads the new view from the camera manager, camera actor and camera component. If the view is valid it stores position, forward axis and a cone half angle of `atan(tan(fov / 2) * sqrt(2)) + 10 degrees` for a still-valid cut view. It then calls the original pass with `in_pass` set. The full update hook sees `in_pass`: visible characters call the original immediately; hidden characters are stored in a pending list with their object index and object-table serial instead of being updated. Visible means any mesh sphere (and the actor root sphere) passes the cone or distance test; missing or unusable data falls back to visible. When the pass is not active, a normal full update removes that character from the pending list first.

`OnGameTick` processes up to 5 pending entries, closest angle to the view first. An entry is valid only if its object-table item by index still holds the same component pointer and serial and `IsUsable` passes; otherwise it is dropped without touching the component. A valid entry has `AlwaysUpdate` set to 1, calls the original full update with delta 0, and restores `AlwaysUpdate`. Entries are sorted when more than one is waiting. With the option off, all remaining entries are processed in one tick and the pass and full update run normally afterwards.

In Tracy builds, a zone `Update characters at cut` surrounds the pass with text for the at-once, delayed and drawn counts and view reason; a zone `Update delayed characters` surrounds the tick work. Plots are `Characters waiting for update`, `Delayed characters drawn early` and `Characters updated twice at cut`. Release builds contain none of them.

**Why it is safe**

- Every character still receives exactly one full update per camera cut: visible characters in the cut frame, hidden characters in later ticks, at most 5 per tick, in closest-angle order.
- The original full update always runs outside any lock and with the same component and delta; only `AlwaysUpdate` is temporarily set and restored on the valid entry.
- The camera view is accepted only when all values are finite and the field of view is in 1 to 170 degrees; otherwise the old behaviour runs and everyone is visible at once.
- Validating the object table by stored index and serial before touching a component prevents calling into freed objects after a level change or pool reuse. Missing, unusable or out-of-range data takes the original path.
- No allocation is done in steady state: the pending list reserves 256 entries at install, and a full list runs the original immediately.
- The tick work runs on the game thread only. Option off lets pending entries finish at the next tick and then passes through; device destroy removes the hooks and clears the list.

**When it steps aside**

- Option off: the pass and full update call the original directly; pending entries are all updated at the next tick.
- Not the game thread: every hook calls the original.
- Camera manager null, pending view target (blend), invalid camera actor/component, non-finite values or field of view outside 1..170: no view, everyone visible at once.
- A character has no meshes, too many meshes, unusable owner or non-finite bounds: treated as visible and updated immediately.
- Object table item differs in pointer or serial, index out of range, or not usable: entry dropped without calling the component.
- More than 256 pending entries: the new character calls the original immediately without delaying.
- Pattern missing or not unique, a call target or field check mismatching, `game_objects` unavailable, non-D3D12 device or failed detour install: one warning/error and nothing installed.

**Measured effect**

- Same church cutscene, 8 camera cuts per trace, Tracy build:
  - The character update pass in the cut frame: 2.7 ms on average before (two traces), 1.1 ms after (two traces).
  - Close shots gain the most (about 2.5 ms less in the pass); wide shots with all characters in view gain almost nothing.
  - The delayed updates cost about 0.4 ms per frame, for at most about 9 updates of 5 characters after a cut.
  - `Delayed characters drawn early` stayed 0 in both traces. The user saw nothing wrong.
  - Limit: most cut frames in this scene are still over 16.6 ms, because of other work in the same frame.

**Code**

- Files: `src/games/fate-extra/visible_characters.hpp`; `game_tick.hpp` tick call and install condition; option in `options.hpp`; registration in `addon.cpp`
- Main functions: `HookPass`, `HookFullUpdate`, `OnGameTick`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: cutscene tick anchor `0x1572AE0`; camera manager `0x3602DA0`; view target actor `0x385D250`; pass `0x15770B0`; full update `0x153D160`
- Setting: label `Update Visible Characters First`, key `UpdateVisibleCharactersFirst`

### Reuse Subtitle Letters

**What the game does**

The text subsystem pools characters and rows, but each character UMG object keeps only weak references to its Slate widget. When a subtitle line is returned, `0x1918420` resets its characters and clears the row panels with `ClearChildren` (`0x312EE30`). That destroys the character's `SObjectWidget` (`0x311F5E0` -> `ResetWidget 0x3176260`), which calls `NativeDestruct` through vtable `+0x328` and `ReleaseSlateResources` through `+0x270`. At the next line `TakeWidget` (`0x318F4E0`) sees dead weak pointers and rebuilds the widget through `RebuildWidget` (`0x31701B0`) and text blocks (`0x316F6D0`), then calls `SynchronizeProperties` at `+0x2A8` and `OnWidgetRebuilt` at `+0x2C0`. The rebuild and destruction cost about 3 ms per line in the trace.

**What we do**

`letter_reuse.hpp` hooks the character reset `0x1918A90` and the character take `0x1901B90`, which all callers use. When reset runs with the character's in-use byte `+0x311` clear and its `MyGCWidget` weak reference alive, it takes one strong reference on the shared reference controller and records the character, controller, object index and object-table serial, the 32 bytes of weak pointers at `+0xD8..+0xF7`, and the state.

`last_text_only.hpp` calls `Settle()` after the GenerateText body (in `FlushEntry` before the icon call and in the pass-through path), after the original `ApplyConfig` in both paths, and at the start of `SlateTick` after `FlushAll`. Settle removes each entry from the list before calling into the game. A returning letter whose shared count is still above 1 is still attached to its old panel, so it stays returning with its pointers intact until the next settle. A detached returning letter calls `NativeDestruct`, saves the weak pointers and zeroes them. A taken letter restores the saved pointers; a pooled letter is kept with zero pointers until taken. An in-use letter attached to a panel runs inner widgets `SynchronizeProperties` (`+0x2A8`), then the character's `+0x2A8`, then `OnWidgetRebuilt` (`+0x2C0`), then drops its reference so the panel slot owns the widget again. The inner widget class's `+0x2C0` slot points to `0x914A80` -> `0x8811A0`, which is an empty `ret` override, so inner widgets do not need that call. A letter whose object index/serial no longer matches, or whose weak pointers changed, loses its entry: only our references are dropped, never the letter. A returning letter taken before its old panel releases it is left to the game after dropping our reference and entry.

With the option off, pooled letters get their saved pointers back and all remaining references are dropped, except that an in-use letter already attached to a panel still goes through the normal reuse path so its Construct runs. On device destroy the hooks are removed, pooled pointers are put back, and the strong references and entries are kept; a later device init in the same process resumes with those entries. The letter list reserves 1024 entries at install, and the code never keeps a reference or index across a call into the game; nested Settle calls return immediately.

In Tracy builds, a zone `Settle letters` carries `kept`, `reused` and `rebuilt` counts; plots are `Letters kept` and `Letter differences`. Before Construct on each reused letter the comparison reads visibility, render opacity, render transform translation when the linear part is identity, and the three text blocks' text, font size and font object from the UMG object and the live Slate widget, and logs one warning with the first difference. Release builds contain none of this.

**Why it is safe**

- The pinned reference uses the game's shared reference controller counts: one shared count is added at reset, dropped when a reused letter is attached or an entry is discarded, and weak references in the saved block are released only when the saved block is thrown away.
- `Settle` runs only at the three text build/tick sites, never inside the reset/take hooks. The hooks validate the object table by stored index and serial before touching a character, so freed objects are never dereferenced; invalid entries drop our references only.
- Re-entrant Construct/Destruct, reset and take calls cannot invalidate an entry reference because entries are copied out of the list before any game call, and nested Settle calls return at once.
- Before installation, `ByteCheck` lists prove the fields of the character reset, character take, letter font, take widget and reset widget functions. `last_text_only` must be installed, and its generated text body and Slate tick hooks are used. A mismatch logs one warning and Reuse Subtitle Letters is unavailable.
- The call order matches the original: inner widgets' SynchronizeProperties first, then the character's SynchronizeProperties, then the character's OnWidgetRebuilt.
- A returning letter still attached to its panel is passed over; taking it while still attached drops our reference and lets the game handle it as before.
- Limits: at most 1024 pinned letters; beyond that extra letters behave as today. A letter whose weak pointers changed or whose object was replaced is left to the game.

**When it steps aside**

- Not the game thread: hooks call the original and Settle does nothing.
- Option off: new resets do not pin; pooled pointers are restored and references dropped; attached in-use letters still finish the normal reuse path.
- Pattern missing or not unique, a field check failing, non-D3D12 device, failed detour install, or `last_text_only` not installed with its Slate tick hook: nothing installed or one warning/error.
- Reset with in-use byte still set, dead weak pointer, missing object-table item or controller: no pin.
- Object table index/serial/pointer mismatch, unusable object, or weak pointers changed: entry loses its references without calling the letter.
- Returning entry with shared count above 1: kept unchanged until detached.
- More than 1024 pinned letters: extra letters take the original path.
- Device destroy: hooks removed, pooled pointers restored, references kept.

**Measured effect**

- 12-13 subtitle lines per trace, averages, trace without the fix active -> trace with it:
  - `Text build` 3.7 -> 1.9 ms, `Create characters` 2.9 -> 1.0 ms, `Clear old characters` 0.85 -> 0.23 ms.
  - `Settle letters` costs 0.012 ms on average per call, 0.55 ms at most.
  - `Letter differences` stayed 0 over 873 comparisons. The user saw nothing wrong with subtitles, message windows and menus.
  - Limit: the first line after the game starts gains nothing, because no letters are kept yet.

**Code**

- Files: `src/games/fate-extra/letter_reuse.hpp`; settle calls in `last_text_only.hpp`; option in `options.hpp`; registration in `addon.cpp`
- Main functions: `HookCharacterReset`, `HookCharacterTake`, `Settle`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: character reset `0x1918A90`; character take `0x1901B90`
- Setting: label `Reuse Subtitle Letters`, key `ReuseSubtitleLetters`

### Skip Unchanged Animation Values

**What the game does**

Each animated mesh copies its animation curve values into its materials every frame. The game sends every curve to every material of the mesh and searches the material's value list from the start for each one. Almost all values are already there and equal, so nothing is written.

In fate51 (5.3-8.4 s, 224 frames), per frame on the main thread: `0x3507350` in total 0.99 ms; `0x34FAB70` including what it calls 0.88 ms; the value search `0x37202A0` + `0x37202E0` 0.58 ms, of which only 0.05 ms is the real send to the render thread; the material list built for each curve 0.11 ms plus 0.03 ms free; morph targets 0.04 ms; walking the curve map about 0.07 ms.

- `0x3507350` (`component, material_curves, morph_curves`) calls `0x34FAB70` for each curve in `material_curves`, then the morph targets, then calls itself for follower meshes.
- `0x34FAB70` (`component, name, value`) uses a cached list when byte `component + 0x520` bit 0 is set (about 1.4% of calls), otherwise gets the material list by vtable `+0x890`, creates a missing dynamic material for each non-null material, and calls `0x37202A0`.
- `0x37202A0` (`material, name, value`) calls `0x37202E0`, which searches the entries and first match wins. An equal or unordered (NaN) value returns without a write; a missing one appends an entry. Writes are sent by `0x37035A0`.

Layouts: curve map elements are 20 bytes each (name at `+0`, float at `+8`); slot count at `+0x08`; used-bits at `+0x10` inline or `+0x20` pointer; bit count at `+0x28`; free count at `+0x34` (valid curves = slot count - free count). Material entries at `+0xE8` with count at `+0xF0`; each entry is 36 bytes: name id at `+0`, name number at `+4`, association byte at `+8` (must be 2; bytes 9-11 are uninitialised and never compared), int32 index at `+0xC` (must be -1), float value at `+0x10`.

**What we do**

`animation_values.hpp` hooks `0x3507350` and `0x34FAB70`. Before the original runs, `WriteChangedValues` makes one pass over each material's entries with a small name table of all curves and calls the game's own setter `0x37202A0` only for values that are missing or different. While the original then runs, its per-curve calls for this component return at once. No result is kept between calls: the current value in the material always decides.

The option `Skip Unchanged Animation Values` in `Performance`, default on, applies live. When our pass cannot run, every hook calls the original with unchanged arguments.

It covers these cases without special code: other code wrote the material, the material was replaced, the mesh was destroyed, a curve disappeared (the caller adds the default value to the map before the call), and followers (the recursion enters our hook again).

In Tracy builds, an `Apply animation values` zone surrounds the outermost hook call. `OnGameTick` plots and resets the tick counters: `Animation values checked`, `Animation values written`, `Animation meshes handled`, `Animation meshes left to the game`, `Animation longest value list` and `Animation most curves`. The running total `Animation value differences` is never reset and must stay 0: every 64th handled call runs the plain linear first-match search as the game does and counts a difference when an entry is missing or differs, logging one `log::w` with the component and curve name on the first difference.

**Why it is safe**

- No result is kept between calls; the material's current entries always decide. Writes from other code, a replaced material, a destroyed mesh and a disappeared curve all fall back to the current state.
- Only values that are missing or different are written, through the game's own setter. Equal or unordered values are never written; the comparison is `<` or `>`, matching the game leaving NaN alone.
- The first matching entry is the one that counts: duplicate names are tracked per material pass, and entries are only valid with association byte 2 and index -1.
- Only materials whose class is the dynamic material class are handled. A non-dynamic material or a dynamic material created this frame leaves the whole call to the game, which takes over next frame.
- In doubt the original runs with unchanged arguments: option off, not the game thread, null component or curves, the cached-list marker, bad layout or counts, the materials getter not matching `0x34E76A0`, dynamic material class not found, used-curve count mismatch, no materials or more than 1024 curves.
- Before installation, `game_objects::Initialize` proves the shared game-object fields; `ByteCheck` lists prove the fields of `ApplyCurves`, `SetOnMaterials`, `SetValue`, `FindValue` and `GetMaterials` (including the vtable materials getter call at `SetOnMaterials + 0x3C`); `ResolveCall` resolves the calls at `ApplyCurves + 0x13B` to `SetOnMaterials`, `SetOnMaterials + 0x9A` and `+0x1E8` to `SetValue`, and `SetValue + 0x1B` to `FindValue`. A mismatch logs one warning and leaves the feature unavailable.
- The Tracy difference check compares every 64th handled call against the game's own linear search.

**When it steps aside**

- Option off, not the game thread, null component or curves, or byte `component + 0x520` bit 0 set: the original runs.
- Curve map elements null, no valid curves, more than 1024 curves, or bit count not equal to slot count: the original runs.
- The vtable materials getter is not `0x34E76A0`, the dynamic material class is not found, the material list is empty, or a non-null material is not a dynamic material yet: the original runs. Null materials are skipped, as the game does.
- The collected used curves do not equal the valid curve count: the original runs.
- A pattern is missing or not unique, `game_objects` is unavailable, or a field or call check fails: one warning, feature unavailable, nothing hooked.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes both hooks and keeps the scan targets for the next device.

**Measured effect**

- Fate52: `0x3507350` 0.91 -> 0.49 ms per frame over the visible church cutscene (fate51 -> fate52), 8490 values checked and 200 written per tick (2.4 %), 0 differences.
- Baseline, fate51 (5.3-8.4 s, 224 frames), per frame on the main thread: `0x3507350` 0.99 ms; `0x34FAB70` including callees 0.88 ms; value search `0x37202A0` + `0x37202E0` 0.58 ms (0.05 ms real send); material list built per curve 0.11 ms + 0.03 ms free; morph targets 0.04 ms; walking the curve map about 0.07 ms.
- Expected saving: about 0.5 ms per frame (0.45-0.65; pessimistic 0.35). What stays: the map walk, morph targets, real writes and our one pass. The number of curves, entries and materials is not known yet.
- Prototype: 20000 random cases (duplicates, NaN, -0, other associations, missing entries, the same material twice), 0 differences in final entries and write order per material. Search part 0.4-1.0 ms -> 0.09-0.28 ms. One case was slower: 25 curves, 100 entries, a different entry order in every material (0.385 to 0.438 ms).
- Success in the trace: `Animation value differences` = 0; `Animation values written` far below `checked`; `Animation meshes left to the game` near 0 after the first frames; `0x3507350` per frame in the same scene from about 0.99 ms to about 0.5 ms (0.65 or less counts as success). If the plots show short lists and few curves, the saving is smaller: record the measured number.
- In game (cutscene with faces, field, battle; toggle on and off): faces, mouths, eyes and glowing parts move the same.

**Code**

- File: `src/games/fate-extra/animation_values.hpp`; edits to `options.hpp`, `addon.cpp`, `game_tick.hpp`
- Main functions: `WriteChangedValues`, `HookSetOnMaterials`, `HookApplyCurves`, `HashName`, `OnGameTick`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `0x3507350` (`SkeletalMesh_ApplyAnimationCurves`, hooked), `0x34FAB70` (`UMeshComponent::SetScalarParameterValueOnMaterials`, hooked), `0x37202A0` (`UMaterialInstanceDynamic::SetScalarParameterValue`, called), `0x37202E0` (`DynamicMaterial_SetScalarParameterByInfo`, call target checked), `0x34E76A0` (`UMeshComponent::GetMaterials`, compared); send `0x37035A0`
- Setting: label `Skip Unchanged Animation Values`, key `SkipUnchangedAnimationValues`

### Split Subtitle Work

**What the game does**

A new subtitle costs the main thread twice in one frame: creating the letters (1.6-3.4 ms) and Slate's layout and shaping of them (about 0.7-2.4 ms). It often lands on a frame that is already slow because the camera cuts.

All 11 lines in fate51 follow the same order: window added, `ApplyConfig`, `GenerateText`, fade-in starts (all in the game tick), then the build at the start of the Slate tick, then layout in that same tick. The box is empty before the build, because closing the previous window cleared it (`0x190A890` calls `0x1918BE0`). The text is invisible for about 60 ms after the build because of the fade-in, so showing it one frame later is not visible.

Expected change of the slow frame (total work does not shrink; the empty window is laid out once more, a little extra):

| Line at | Now | In the line's own frame | In the next frame |
| --- | --- | --- | --- |
| 10.480 | 5.75 ms | about 3.3 | the rest |
| 12.481 | 3.63 | about 2.2 | the rest |
| 13.750 | 4.35 | about 2.5 | the rest |
| 14.437 | 1.60 | about 0.9 | the rest |
| 15.625 | 3.73 | about 1.9 | the rest |
| 16.461 | 3.44 | about 1.8 | the rest |
| 11.388, 12.831, 17.567, 19.083, 19.912 (camera cut) | 2.54, 2.45, 4.10, 3.40, 1.57 | **0** | build in the next frame, layout in the one after |

**What we do**

All in `last_text_only.hpp`, which already owns the pending text and the Slate hook. The option `Split Subtitle Work` in `Performance`, default on, applies live. It only affects subtitle lines when the subtitle window's box is empty, and only while its field and call checks are available.

- **Normal line:** keep the pending text through the layout tick, build right after it. Layout happens in the next frame.
- **Line at a camera cut:** do not build after that tick either; build after the next frame's layout tick. A line waits for a cut at most once, also with several cuts in a row.

Tick order: `FEngineLoop::Tick` (`0x881BC0`) runs the game tick at `0x88239A`, then `FSlateApplication::Tick` with type 2 (the input tick) at `0x882485`, then with type 5 (the layout tick) at `0x88268D`. Both Slate ticks come after the game tick. The input tick runs between the game tick and the layout tick, so a line has to survive both.

The tick checks:

- `CanHold(entry)` is true only if the option is on, `state.split_available` is set, the entry is alive, the box row count `widget + 0x450` is 0, the box is not in its automatic advance state (`+0x4EC == 1` and `+0x428 == 1` and float `+0x508 > 0`), and one of up to four outer widgets (`+0x20`) has a class whose 8-byte name at `class + 0x18` equals `WBP_HXCutScene_SubtitlesWindow_C`.
- `IsCameraCut(widget)` is true only if `state.views_available` is set, the camera manager is non-null and has no blend running (pointer at `+0x16E0` is null), the 6 floats of the current view at `+0x1DF0` and the 6 of the last frame's view at `+0x24B0` are finite, and the squared distance between the positions is over `200 * 200` or any axis difference of `std::remainder(a - b, 360.f)` is over 20 degrees.
- `game_objects::IsAlive(object, index, serial)` checks the object table item by index: the pointer at `item + 0`, the flags at `item + 8` (`0x30000000`), and the serial at `item + 0x10` (a stored serial of 0 matches any serial). It never reads the widget itself; a null object returns false. A widget address reused by a new object is detected by the serial and object flags.

In `HookSlateTick` on the game thread, the same test decides for both tick types: an entry stays pending when `CanHold(entry)` is true or, on a non-layout tick, when it already `waited` for a cut; all other entries are flushed with phase `before layout`. Entries that cannot be held are flushed on the input tick. On a non-nested layout tick, each held box gets its pause byte `+0x4E1` set if it was 0 and its scroll target `+0x50C` set to 0; the pause byte is only set on a layout tick. Then `letter_reuse::Settle()` runs and the original tick runs. After a non-nested layout tick, an entry that is still alive and whose camera cut is detected has its pause byte cleared, is released from our root if we rooted it, is marked `waited`, and is kept for one more frame; all other entries are built. A nested layout tick flushes everything before the original.

`AddPending` fills the object index, serial and text for both existing pending-text paths (the `GenerateText` body hook and `ApplyConfig`). `FlushEntry` checks `game_objects::IsAlive` before `Release` and skips both if not alive; if alive it releases a rooted entry, clears the pause byte if it was set, and builds as before. `HookForceLayoutPrepass` no longer checks `in_slate_tick`, so a script that measures the window while a line waits sees its text. `OnDestroyDevice` releases only rooted entries that are still alive.

New patterns and `ByteCheck` lists prove the field offsets and tick rule: `TEXT_BOX_TICK_PATTERN` proves `URecTextMultiLine::NativeTick` fields `+0x4E1`, `+0x4EC`, `+0x428`, `+0x508` and `+0x50C` (`+0x8E`, `+0x97`, `+0xA0`, `+0xD0`); the `CreateCharacters` call at body `+0x3A` is resolved with `ResolveCall` and its fields prove the row count at `+0x450`; the cutscene tick call at `+0x8D` resolves to the view target actor and proves `+0x16E0`; the current and last camera view functions resolve the same view-copy function at `+0x13` and prove the current view at `+0x1DF0` and last frame view at `+0x24B0`. A missing or mismatching text box tick or row check logs one warning: Split Subtitle Work will not split lines, and the rest of the feature works as before. A missing or mismatching view check logs one warning: lines are still split but no line waits for a cut. The cut wait also needs the camera manager from Update Visible Characters First.

In Tracy builds, the `Text build` zone carries the phase in front of the text: `before layout`, `after layout` or `after cut`. Running totals are plotted when they change: `Subtitle lines split`, `Subtitle lines held at cut`, `Subtitle lines not split`, `Subtitle lines gone` and `Subtitle split errors`, which must stay 0. When an entry of the subtitle window is flushed with phase `before layout`, it sends the message `Subtitle line not split | rows <n> | typing <n> | advance <n> | wait <.3f> | input tick <0/1>`, with the row count at `+0x450`, typing at `+0x4EC`, advance at `+0x428`, wait at `+0x508` and whether the tick had the input bit, all read before the build. An error is a box row count not 0 after the layout tick while the entry is still pending, or after the build the stored text at `+0x530` is not the pending text, or the text has visible characters and the row count is 0. The first error logs one `log::w`. Release builds contain none of this.

**Why it is safe**

- All 11 lines in fate51 have an empty subtitle box before the build, because closing the previous window cleared it. The text is invisible for about 60 ms after the build because of the fade-in, so showing it one frame later is not visible.
- Only the subtitle window, and only when its box is empty, is split. Message windows, menus and everything else behave as today.
- The game tick is followed by the input tick and then the layout tick; a line is built only after a layout tick, and survives the input tick when `CanHold` passes.
- A line waits for a cut at most once, also with several cuts in a row. Only the game's own view data decides: the current and last frame views of the camera manager, and a running blend disables the wait.
- The box is paused while its text is held, so its tick does not report typing as finished too early. The tick's automatic advance state (`+0x4EC == 1`, `+0x428 == 1`, float `+0x508 > 0`) is never held, because its tick would reset the box while it is empty. The scroll target is set to 0 as the build sets it, and the pause byte is restored before the build.
- Pending entries are validated by object table index, pointer, flags and serial without reading the widget, which may be freed. A rooted widget is always alive, so no root is lost. `Release` runs only on an alive entry. A widget address reused by a new object is detected, except the accepted risk below.
- Text box functions and `ForceLayoutPrepass` flush pending text at once, also inside the Slate tick, with the pause byte restored before the build. Other widgets, text boxes, message windows and menus are unaffected.
- The build still runs the game's own `GenerateText` body and icon functions; the stored text and icon are unchanged. Changing the text of a waiting entry keeps the wait (one extra frame at most), and the newest text wins.
- Missing text box tick pattern or row check, or missing view patterns or field check, only disables the split or the cut wait as described above; the rest of `last_text_only` and `letter_reuse` work as before.
- Accepted risks: a new text box at the same address and same table index when the stored serial was 0 could be taken for the old one within one frame, which would need the memory to be freed and reused in that frame. At very low frame rates (about 30 fps and below) the two-frame wait at a cut can reach the end of the invisible part of the fade.

**When it steps aside**

- Option off: `CanHold` is false; the next Slate tick builds pending lines before layout as today.
- Not the game thread: hooks call the original only.
- Box not empty, other window, automatic advance state, or outside the subtitle window: built before layout as today.
- Camera blend running, no camera manager, non-finite view values, or view pattern or field checks missing: no wait, still split.
- Widget gone, object table mismatch, or serial mismatch: entry dropped, widget memory not touched.
- Several cuts in a row: one extra frame only. Paused world, camera views do not move on: at most one extra frame per line.
- Text box tick pattern or row check missing or mismatched: one warning, no split, rest of the feature unchanged. View pattern or field check missing or mismatched: one warning, lines are split but no line waits for a cut.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy drops entries as today.

**Measured effect**

- Fate53: 11 of 11 cutscene lines split, 5 of them held at a cut, 0 split errors, no `Subtitle line not split` message. Phases: 6 `after layout`, 5 `after cut`.
- Fate53: longest game tick among the tick before, the tick of and the tick after each line's text build, averaged over the 11 lines: 18.8 ms (fate51), 19.2 ms (fate52, not split) -> 16.6 ms (fate53). Lines with such a tick over 20 ms: 4 (fate51), 4 (fate52) -> 1 (fate53, 21.6 ms).
- Limit: the screen frame at camera cuts hardly changed. Longest screen frame at 11 matching cuts, average 26.0 ms (fate52) -> 25.0 ms (fate53), because the render thread is busy about 18 ms in the 10 of those frames that were examined instead of about 8 ms. That is not subtitle work.
- Fate52: not split, 0 of 11, because of the wrong tick order. All 11 lines were built in the input tick (type 2) directly after the game tick; the old hook flushed every entry that had not `waited` on the type 2 tick, so `CanHold` was never asked. Directly after the build the samples were in `0x1FF0120`, which Slate only calls when bit 2 is set.
- Baseline, fate51: a new subtitle costs the main thread twice in one frame: creating the letters 1.6-3.4 ms and Slate's layout and shaping about 0.7-2.4 ms. All 11 lines follow the order above. The text is invisible for about 60 ms after the build because of the fade-in.
- Expected change of the slow frame (total work does not shrink; the empty window is laid out once more): the table above. Lines at camera cuts (11.388, 12.831, 17.567, 19.083, 19.912) move the build to the next frame and the layout to the one after, leaving 0 of the 2.54, 2.45, 4.10, 3.40 and 1.57 ms in their own frame.
- Success in the trace: every subtitle line counted as split or held; `Subtitle split errors` = 0; `Text build` lies after the layout with phase `after layout`; at a cut there is no `Text build` in the cut frame. The slow frames of fate51 lose the listed part.
- If `Subtitle lines split` stays 0, read the `Subtitle line not split` message: it shows the row count, typing, advance, wait value and whether the line was flushed in the input tick, which points to the failing `CanHold` condition.
- In game: watch the same cutscene with the toggle on and off, skip lines quickly, open the menu during a line, change the area. Every line appears complete, with its fade, no empty box or flash, no line missing. Message windows look as before.

**Code**

- Files: `src/games/fate-extra/last_text_only.hpp` (includes `visible_characters.hpp`); `game_objects::IsAlive` in `game_objects.hpp`; option in `options.hpp`; setting in `addon.cpp`
- Main functions: `HookSlateTick`, `CanHold`, `IsCameraCut`, `AddPending`, `FlushEntry`, `OnDestroyDevice`
- Target RVAs: `0x190C2C0` (`URecTextMultiLine::NativeTick`, tick fields checked), `0x385B3D0` (`APlayerCameraManager::GetCameraCacheView`, `+0x1DF0`), `0x385BF50` (`APlayerCameraManager::GetLastFrameCameraCacheView`, `+0x24B0`); camera manager getter `0x3602DA0` and blend pointer `+0x16E0`
- Setting: label `Split Subtitle Work`, key `SplitSubtitleWork`

### Slow Event Scripts In Cutscenes

**What the game does**

`BP_EventInteractComponent_C.ReceiveTick` (61 per frame) and `BP_EventLookAtComponent_C.ReceiveTick` (45 per frame) cost about 0.48 ms per frame together, including the recording. In the whole cutscene (122,822 and 90,661 runs) they changed nothing on their own component, and `SetIconOffset` only wrote the position of icons that were never visible. Their only calls that can have an effect are `SetIconOffset` and `SetAutoLookAt`; the latter does nothing while its input stays the same.

`UActorComponent::TickComponent` at RVA `0x34CD370` calls the `ReceiveTick` thunk `0x3A9B2B0`, `void(uint8_t* component, float seconds)`, at `+0x24`. The thunk's only work is the script call; its second caller is `0x189C5BB`. The native part of the components stays untouched and runs every frame.

**What we do**

`event_scripts.hpp` needs `game_objects::Initialize`; if that fails, one warning logs Slow Event Scripts In Cutscenes unavailable, and `cutscene_state` logs Hold Memory Cleanup and Slow Event Scripts unavailable. It finds `TickComponent` by `TICK_COMPONENT_PATTERN`, resolves the call at `+0x24` with `ResolveCall`, and checks the target with `ByteCheck`: the thunk head `48 89 5C 24 08 57 48 83 EC 20 48 8B 15` at `+0` and the `ProcessEvent` call `FF 93 20 02 00 00` at `+0x2D`. A mismatch logs one warning and installs nothing. It hooks only the thunk.

`HookReceiveTick` skips the original only when the option is on, a cutscene is active, it runs on the game thread and the component is non-null. The two class names `BP_EventInteractComponent_C` and `BP_EventLookAtComponent_C` are resolved once with `game_objects::MakeName`. It reads the class at `component + 0x10` and its 8-byte name at `class + 0x18`. When the component has one of those two names and `((cutscene_state::state.tick + object index at component + 0x0C) & 7) != 0`, it returns without calling the original. Otherwise it calls the original with the same component and `seconds`. An unknown name (0) means no skip. `cutscene_state::state.tick` comes from `cutscene_state.hpp`; after the scene all scripts run in the next frame again.

The option `Slow Event Scripts In Cutscenes` in `Performance`, default on, applies live and is visible when `event_scripts::state.installed` is set. In Tracy builds, `OnGameTick` plots `Event scripts skipped` and `Event scripts run` (these two classes only) every 60 ticks while a scene is active, and once 0 after it. Release builds contain none of this.

**Why it is safe**

- Only the `ReceiveTick` thunk is skipped, and only for the two event script components in an active cutscene; the native part of the components still ticks every frame.
- Each component runs on every 8th frame: the check uses the cutscene tick plus the object index, so whatever its index a component runs exactly once every 8 ticks. A change in a script's input is seen after at most 7 frames, and even if the "cutscene plays" state wrongly stays on, every script still runs on every 8th tick, so none is ever switched off.
- The original is called exactly once with the unchanged component and `seconds` on every other path: option off, no active scene, wrong thread, null component, unknown or other class, or its own 8th frame.
- The class names are resolved once; if either is unknown (0), no skip happens.

**When it steps aside**

- Option off, no active cutscene, wrong thread, null component, unknown class names, another class, or the component's 8th frame: the original runs unchanged.
- Main module `.text` unavailable, `game_objects` unavailable, tick component pattern missing or not unique, the call at `+0x24` not resolving inside `.text`, or the target field checks not matching: one warning, nothing installed, setting hidden.
- Non-D3D12 device or failed detour install: nothing installed. Device destroy removes the hook, resets the Tracy counters and keeps the target for the next device.

**Measured effect**

- Fate53: zones of the two components together 0.55 ms per frame (fate52) -> 0.15 ms per frame (fate53), about 0.4 ms saved per frame. Interact runs per 60 ticks about 3,984 before the scene -> about 458 in it, look-at about 3,024 -> about 338; in full 60-tick windows about 5,565 skipped and 795 run; skipping ended with the scene. The recorded interact and look-at runs changed 0 values during the scene.
- Baseline: `BP_EventInteractComponent_C.ReceiveTick` 61 per frame and `BP_EventLookAtComponent_C.ReceiveTick` 45 per frame, about 0.48 ms per frame together including the recording; 122,822 and 90,661 runs in the whole cutscene changed nothing on their own component, and `SetIconOffset` only wrote the position of icons that were never visible.
- Expected: about one eighth of the script time of these two components while a cutscene plays, with the same picture. Success in the trace: script time of the two components about 1/8 in the scene; `Event scripts skipped` and `Event scripts run` show about 7 skipped per run for these classes; the same picture. In game: look-at and event animation behave the same in cutscenes, the field and battles with the toggle on and off.

**Code**

- Files: `src/games/fate-extra/event_scripts.hpp`; option in `options.hpp`; registration in `addon.cpp`; call in `game_tick.hpp` (Tracy)
- Main functions: `HookReceiveTick`, `OnGameTick`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: `UActorComponent::TickComponent` `0x34CD370` (`E8` at `+0x24` to the `ReceiveTick` thunk `0x3A9B2B0`, `ProcessEvent` at thunk `+0x2D`; second caller `0x189C5BB`)
- Setting: label `Slow Event Scripts In Cutscenes`, key `SlowEventScripts`

## Addon optimizations

### Local descriptor tracking

**What the addon did**

The shared `utils::descriptor` handlers took the `DeviceData` mutex exclusively for every `update_descriptor_tables` and `copy_descriptor_tables` event. Descriptor tables are ranges of descriptors in D3D12 heaps used for shader bindings. The shared handlers filled `DeviceData::heaps`, a map from heap handle to a vector of slots holding descriptor type, resource view and buffer range. The addon's upscaling reads that data at the TAAU dispatch through `state::CopyBoundConstantBuffer` and `GetBoundResourceView`, so the contents and mutex must stay the same.

Command list translation workers fire these events concurrently. Parallel translation workers lost 5.6 ms per frame in total waiting for the shared exclusive lock in `OnCopyDescriptorTables` in the baseline trace.

**What we do**

`descriptor_tracking.hpp` does not enable `trace_descriptor_tables`. Instead it registers its own `update_descriptor_tables` and `copy_descriptor_tables` handlers, and its own `destroy_device` handler, filling the same `renodx::utils::descriptor::DeviceData` obtained with `renodx::utils::data::Get`. Both handlers return false. The shared map, mutex, slot contents and readers are unchanged.

If shared tracing is already on (`shared.data->trace_descriptor_tables`), the handlers return early because another addon has enabled the shared handler and it records everything. If shared data is null or `DeviceData` is null, they return false.

For D3D12, both updates and copies resolve heaps through one function, `ResolveHeapSlots`. Storage is allocated under the unique lock at the heap's full descriptor count from `ID3D12DescriptorHeap::GetDesc().NumDescriptors`, or the required size if larger. Writes and copies then run without holding the lock. The per-thread cache and the storage lifetime rules that make unlocked writes safe are described in the next section. Updates write the same slot fields and copies copy slots in order exactly as the shared handlers do. A source range that is not tracked is skipped, as in the shared handler. For non-D3D12 devices, the code keeps the locked path on `DeviceData::heaps`.

The addon's `destroy_device` handler bumps the heap storage generation. Device data cleanup remains with the shared handler on the same event.

**Why it is safe**

- The map, mutex and slot contents are the same `DeviceData` that upscaling already reads, so readers get the same answers.
- Only the addon's two handlers write. D3D12 forbids racing writes to the same descriptor, and concurrent writers touch different slots; only the map and vector structure need protection. That protection is kept for misses and growth.
- Storage that a worker may hold is never freed or resized in place. Growth moves old storage to a retired list that lives until process end, and a generation bump makes all thread caches drop stale entries.
- Shared tracing from another addon stays first, so enabling DevKit or another shared tracer keeps the shared behaviour. Non-D3D12 devices keep the old locked path.

**When it steps aside**

- `trace_descriptor_tables` is on: early return, shared handler records.
- Count is 0, shared data or `DeviceData` is null: return false.
- A copy source heap is unknown or its range is outside storage: that copy is skipped, as before.
- Non-D3D12 device: locked path.
- Device destroy: generation bumped and cache invalidated.

**Measured effect**

- Before: parallel translation workers lost 5.6 ms per frame in total waiting for the exclusive lock in the shared `OnCopyDescriptorTables`.
- A later capture still showed about 7 ms per frame of shared-lock time across workers, including 0.93 ms in this addon's descriptor tracking. That remaining time led to the per-thread heap cache below.
- The post-change effect of this part alone is not measured separately.

**Code**

- File: `src/games/fate-extra/descriptor_tracking.hpp`
- Main functions: `OnUpdateDescriptorTables`, `OnCopyDescriptorTables`, `ResolveHeapSlots`, `OnDestroyDevice`; registration in `src/games/fate-extra/addon.cpp`
- Target RVA: none; ReShade descriptor table events, no game hook
- Toggle: none

### Per-thread descriptor heap cache

**What the addon did**

After local descriptor tracking was added, every descriptor table update or copy still resolved its heap through `DeviceData::heaps` under a shared lock. Workers contend on that shared lock. In the baseline before this change, the addon's descriptor tracking lock cost 0.93 ms per frame, and the translation workers spent 22.7 ms per frame in total in one capture.

**What we do**

`descriptor_tracking.hpp` adds a trivially destructible 64-entry direct-mapped `thread_local` heap cache. Each entry holds the heap handle, a pointer to the slot storage, and the slot count. The cache also holds the device pointer and the storage generation it was filled for. The cache is indexed by a hash of the heap handle (`(handle * 0x9E3779B97F4A7C15) >> 58`). On a device or generation mismatch, the entry table is cleared.

A cache hit with `required_size <= entry.count` returns a span without any lock. On a miss, the thread takes the shared lock and looks the heap up in `DeviceData::heaps`; on success it fills the cache entry and returns. If the heap is missing or too small, it takes the unique lock and repeats the lookup. On the first sight of a heap, the vector is sized to at least the heap's full descriptor count, so later copies do not grow it. If a known heap needs more room, the old vector is copied to a new vector, the old vector is moved into `retired_heap_storage` under its own mutex and kept until process end, the new vector is stored, and the global atomic `heap_storage_generation` is incremented. Workers never lose storage they may hold.

The addon's `destroy_device` handler increments the generation, which invalidates every thread's cache entry. Retired storage is independent of `DeviceData` and remains allocated until process end.

**Why it is safe**

- A cache entry is only used when its device and generation match the current values, the heap handle matches, the slot pointer is non-null, and the requested range fits in the cached count.
- Storage pointed to by a cache entry is never freed, resized or reused while any worker could hold it. Growth retires the old vector instead of freeing it. Device destroy bumps the generation so old entries are ignored.
- The cached span contains the same slots as the map lookup would return, and writes or copies happen without a lock only to different descriptor slots, as D3D12 requires.
- For non-D3D12 devices and when shared tracing is on, the same paths as above apply without the cache.

**When it steps aside**

- Cache missing, heap handle differs, required range larger than cached count, device changed or generation changed: clear on device/generation mismatch and do the locked lookup.
- Heap missing and this is a copy source (no create): return empty and skip the copy.
- Heap missing on update or copy destination: unique lock allocates the vector at the full heap count or required size.
- Heap too small: unique lock creates replacement, retires old storage and bumps generation.
- `trace_descriptor_tables` on, non-D3D12, count 0, null shared data or null `DeviceData`: as above, no cache.

**Measured effect**

- Baseline descriptor tracking lock: 0.93 ms per frame.
- Per-thread heap cache plus no vertex and index buffer tracking: translation worker time fell from 22.7 to 17.7 ms per frame, summed over all workers. These are two different captures.
- The heap cache change alone is not measured separately.

**Code**

- File: `src/games/fate-extra/descriptor_tracking.hpp`
- Main functions: `ResolveHeapSlots`, `OnDestroyDevice`; state `heap_cache`, `retired_heap_storage`, `heap_storage_generation`
- Target RVA: none
- Toggle: none

### Keep buffer views out of resource view tracking

**What the addon did**

The shared `utils::resource::OnInitResourceView` inserts every created resource view handle into `ResourceInfo::resource_view_handles`, an `unordered_set<uint64_t>` per resource. The engine renames dynamic buffer SRVs constantly, so the sets of upload buffers grew to thousands of handles with long hash chains (identity hash with 32-byte-aligned handles in power-of-two buckets). This addon never reads those sets. Dynamic buffer SRV renaming took 2.28 of a 4.1 ms stall; about 1.0 ms per frame of that was this addon's `utils::resource::OnInitResourceView`, and 0.7 ms was inside `resource_view_handles`.

**What we do**

`resource_tracking.hpp` registers its own `init_resource_view` event handler instead of relying on the shared handler's set growth. For a non-zero resource it calls `renodx::utils::resource::UpdateResourceInfo`; when the resource description type is buffer, it clears `resource_info->resource_view_handles`. Textures are left untouched. The handler runs as its own ReShade event handler, not inside an `on_init_resource_view_info` callback that runs under the view entry lock. It returns nothing and does not alter the resource info description or callbacks.

**Why it is safe**

- This addon never reads `resource_view_handles` for any resource, and the separate `renodx-ue-extended` addon is not changed or hooked; its behaviour stays the same.
- The set is cleared only for buffer resources. Texture resource view handle sets are unchanged for other readers.
- `UpdateResourceInfo` still runs on the resource, so the shared resource info is updated as before.

**When it steps aside**

- Resource handle is 0: return without updating.
- Resource description type is not buffer: the update lambda does nothing and the set stays as shared tracking left it.
- Resource has no info entry: `UpdateResourceInfo` finds nothing and does nothing.
- No pattern or hook, so no installation failure path. No toggle.

**Measured effect**

- Baseline: about 1.0 ms per frame of dynamic buffer SRV renaming was this handler, 0.7 ms inside `resource_view_handles`.
- The standalone frame-time effect of this change is not measured separately.

**Code**

- File: `src/games/fate-extra/resource_tracking.hpp`
- Main function: `OnInitResourceView`; registration in `src/games/fate-extra/addon.cpp`
- Target RVA: none; ReShade `init_resource_view` event
- Toggle: none

### No Streamline frame generation work while frame generation is off

**What the addon did**

On NVIDIA devices, `streamline::Initialize` loaded Streamline features based on "not FSR": DLSS, DLSS-G, Reflex and PCL were loaded and their functions resolved even when Frame Generation was off. Streamline's DLSS-G plugin costs about 0.84 ms in Present and about 3 ms per frame on its own thread even with Frame Generation off. Present runs on the RHI thread.

**What we do**

`streamline.hpp` checks the startup frame generation setting, not the live setting: `dlss_frame_generation` is true only when `startup_frame_generation` is DLSS. If true, it loads `{DLSS, DLSS_G, Reflex, PCL}` (4 features). Otherwise it loads only `{DLSS}` (1 feature). It resolves DLSS-G and latency functions only when `dlss_frame_generation` is true; otherwise it sets `dlssg_supported` and `latency_supported` false. DLSS super resolution loading and the device interface upgrade still happen when DLSS is supported, so DLSS upscaling with Frame Generation off still works. FSR frame generation and DLSS frame generation after a restart follow their existing paths.

The addon's DLSS-G event handlers check `Active()`, which requires both `dlssg_supported` and `latency_supported`, and `OnFinishPresent` checks the DLSS-G state pointer for null before calling it. With unresolved feature functions, those paths return early. When Frame Generation is switched live from Off or FSR to DLSS, the existing `Needs Game Restart.` line shows and no DLSS-G work runs until restart.

**Why it is safe**

- The startup setting is fixed for the process, the same setting the UI already uses to show `Needs Game Restart.`. Features are loaded according to that setting.
- DLSS-G, Reflex and PCL function pointers are only resolved when those features are loaded, and no code path calls them when their support flags are false or their pointers are null.
- DLSS upscaling still loads only DLSS as before; FSR frame generation and DLSS frame generation after a restart keep their existing loading and swapping paths.

**When it steps aside**

- Startup frame generation is not DLSS: only the DLSS feature loads; DLSS-G/Reflex/PCL pointers stay null and support flags false.
- DLSS-G or latency unsupported on the adapter: the corresponding support flag stays false and `Active()` is false.
- Live Frame Generation changed away from the startup mode: shows `Needs Game Restart.`; the loading decision does not change until restart.
- Streamline DLL missing or initialization fails: logs once and disables DLSS as before.
- No pattern and no toggle; this is controlled by the Frame Generation startup setting.

**Measured effect**

- With Frame Generation off, before this change: about 0.84 ms in Present and about 3 ms per frame on Streamline's own thread.
- The post-change saving is not measured separately; validation expected no DLSS-G plugin threads with Frame Generation off.

**Code**

- File: `src/games/fate-extra/streamline.hpp` (startup setting saved in `src/games/fate-extra/addon.cpp`; guards in `src/games/fate-extra/frame_generation/dlssg.hpp`)
- Main function: `Initialize`
- Target RVA: none; no game hook
- Toggle: none

### No vertex and index buffer tracking

**What the addon did**

Setting `renodx::utils::state::use_snapshot = true` makes the shared state tracker subscribe to every state event, including `bind_vertex_buffers` and `bind_index_buffer`. The addon only uses the snapshot around the TAAU compute dispatch, which never touches input assembler state; frame generation only reads render targets. The extra event subscriptions made command translation workers run ReShade's address lookup on every vertex and index buffer bind: 1.23 ms of lock time for vertex buffers and 1.26 ms for index buffers in the baseline trace.

**What we do**

`addon.cpp` keeps `use_snapshot = true`. On `DLL_PROCESS_ATTACH`, after `renodx::mods::shader::Use` (which calls `state::Use`, possibly more than once), it calls `renodx::utils::state::shared.UnregisterEvent` for `bind_vertex_buffers` (`state::OnBindVertexBuffers`) and `bind_index_buffer` (`state::OnBindIndexBuffer`). This deactivates only this module's event records in the shared tracker; other addons keep their subscriptions. Detach needs no extra call because the later unregister is a no-op for an inactive event.

`GetSnapshot` now has no known vertex buffer slots and no known index buffer, so `Apply` leaves both untouched on the command list. Updating the shared `state.hpp` is not part of this change; the snapshot is still used for compute state.

**Why it is safe**

- The snapshot is only consumed around the TAAU compute dispatch, which has no vertex or index buffer state. Frame generation only reads render targets.
- No other path in this addon reads vertex or index state or replays a snapshot around a draw.
- Unregistering the event only removes this addon's subscription in the shared tracker; shared `src/utils` code and other addons are unchanged.

**When it steps aside**

- Process detach: this addon's shared state unregistration removes remaining events; the explicitly inactive vertex and index events need no extra unregister.
- Frame generation and upscaling paths that read render targets or compute state are unaffected.
- No pattern and no toggle; always active after attach.

**Measured effect**

- Baseline worker lock time for ReShade's lookup: 1.23 ms for vertex buffers and 1.26 ms for index buffers.
- Per-thread heap cache plus no vertex and index buffer tracking: translation worker time fell from 22.7 to 17.7 ms per frame, summed over all workers, in two different captures.
- The vertex/index event change alone is not measured separately.

**Code**

- File: `src/games/fate-extra/addon.cpp` (`DLL_PROCESS_ATTACH`, after `renodx::mods::shader::Use`)
- Main functions: `DllMain`; shared tracker events `state::OnBindVertexBuffers`, `state::OnBindIndexBuffer`
- Target RVA: none; ReShade/shared state events
- Toggle: none

### Engine Settings

`engine_settings.hpp` sets 50 engine console variables that the Ultra+ mod used to set. The values come from Ultra+. All of the user's earlier recordings ran with Ultra+ and the effect of each value alone was not measured. In the table, `f` is a float value and `i` is an int value. In Release every group is always on and there are no menu entries. In Tracy builds each group has one toggle in the `Performance` section, visible when the settings and the game tick hook are installed; turning a group off restores that group's values and turning it on applies them.

| Group | Variable | Kind | Value |
| --- | --- | --- | --- |
| Loading Settings | `s.AsyncLoadingTimeLimit` | f | 2.5 |
| Loading Settings | `s.AsyncLoadingUseFullTimeLimit` | i | 0 |
| Loading Settings | `s.LevelStreamingActorsUpdateTimeLimit` | f | 2 |
| Loading Settings | `s.PriorityLevelStreamingActorsUpdateExtraTime` | f | 0.5 |
| Loading Settings | `s.PriorityAsyncLoadingExtraTime` | f | 1 |
| Loading Settings | `s.UnregisterComponentsTimeLimit` | f | 1.5 |
| Loading Settings | `s.LevelStreamingComponentsRegistrationGranularity` | i | 8 |
| Loading Settings | `s.LevelStreamingComponentsUnregistrationGranularity` | i | 4 |
| Loading Settings | `s.MaxReadyRequestsToStallMB` | i | 400 |
| Loading Settings | `s.MaxLevelRequestsAtOnceWhileInMatch` | i | 2 |
| Loading Settings | `s.ProcessPrestreamingRequests` | i | 1 |
| Loading Settings | `s.MaxPrecacheRequestsInFlight` | i | 3 |
| Texture Streaming Settings | `r.Streaming.MaxNumTexturesToStreamPerFrame` | i | 25 |
| Texture Streaming Settings | `r.Streaming.AmortizeCPUToGPUCopy` | i | 1 |
| Texture Streaming Settings | `r.Streaming.LimitPoolSizeToVRAM` | i | 1 |
| Texture Streaming Settings | `r.Streaming.NumStaticComponentsProcessedPerFrame` | i | 25 |
| Texture Streaming Settings | `r.Streaming.AllowParallelStreamingRenderAssets` | i | 0 |
| Memory Cleanup Settings | `gc.TimeBetweenPurgingPendingKillObjects` | f | 61.1 |
| Memory Cleanup Settings | `gc.IncrementalGCTimePerFrame` | f | 0.002 |
| Memory Cleanup Settings | `gc.NumRetriesBeforeForcingGC` | i | 1 |
| Memory Cleanup Settings | `gc.LowMemory.IncrementalGCTimePerFrame` | f | 0.002 |
| Memory Cleanup Settings | `gc.LowMemory.MemoryThresholdMB` | f | 300 |
| Memory Cleanup Settings | `gc.LowMemory.TimeBetweenPurgingPendingKillObjects` | f | 15.1 |
| Memory Cleanup Settings | `gc.MinDesiredObjectsPerSubTask` | i | 16 |
| Memory Cleanup Settings | `gc.MinGCClusterSize` | i | 5 |
| Shader Precompile Settings | `r.ShaderPipelineCache.BatchSize` | i | 10 |
| Shader Precompile Settings | `r.ShaderPipelineCache.BatchTime` | f | 4 |
| Shader Precompile Settings | `r.ShaderPipelineCache.BackgroundBatchSize` | i | 2 |
| Shader Precompile Settings | `r.ShaderPipelineCache.BackgroundBatchTime` | f | 1 |
| Shader Precompile Settings | `r.ShaderPipelineCache.PrecompileBatchTime` | f | 10 |
| File Reading Settings | `pakcache.MaxRequestsToLowerLevel` | i | 4 |
| File Reading Settings | `pakcache.MaxRequestSizeToLowerLevellKB` | i | 4096 |
| File Reading Settings | `pakcache.MaxBlockMemory` | i | 512 |
| File Reading Settings | `pakcache.UseNewTrim` | i | 1 |
| File Reading Settings | `pakcache.NumUnreferencedBlocksToCache` | i | 20 |
| CPU And GPU Settings | `a.ForceParallelAnimUpdate` | i | 1 |
| CPU And GPU Settings | `r.DownsampledOcclusionQueries` | i | 1 |
| CPU And GPU Settings | `D3D12.MaxCommandsPerCommandList` | i | 20000 |
| CPU And GPU Settings | `r.SkinCache.SceneMemoryLimitInMB` | f | 256 |
| CPU And GPU Settings | `a.Budget.Enabled` | i | 1 |
| CPU And GPU Settings | `a.Budget.BudgetMs` | f | 1.5 |
| Motion Blur Settings | `r.MotionBlur.Max` | f | 3 |
| Motion Blur Settings | `r.MotionBlurSeparable` | i | 1 |
| Motion Blur Settings | `r.MotionBlurScatter` | i | 0 |
| Motion Blur Settings | `r.MotionBlur.TargetFPS` | i | 0 |
| Sky Settings | `r.SkyAtmosphere.SampleCountMin` | f | 8 |
| Sky Settings | `r.SkyAtmosphere.DistanceToSampleCountMax` | f | 25 |
| Sky Settings | `r.SkyAtmosphere.FastSkyLUT` | i | 0 |
| Sky Settings | `r.SkyAtmosphere.AerialPerspectiveLUT.FastApplyOnOpaque` | i | 0 |
| Scene Color Settings | `r.SceneColorFormat` | i | 4 |

The two sky additions apply only while `sg.EffectsQuality` is 3 or higher. Below 3 they are restored like a switched-off group, so a quality change in the game's menu takes effect on the next tick in both directions. `sg.EffectsQuality` is read once per apply pass from the game thread copy (the first of its two values).

`a.Budget.Enabled` and `a.Budget.BudgetMs` enable UE 4.27's Animation Budget Allocator for `USkeletalMeshComponentBudgeted` NPCs. Verified working in-game with no visual regressions and a ~16-20% Game Thread reduction in crowded scenes.

**How they are found and proven**

`named_variable.hpp` finds and proves console variables by name for Engine Settings, LOD Distance, View Distance and Chromatic Aberration. Every console variable is registered once by a small static initializer. In all 55 cases (these 50, the two LOD variables, `r.ViewDistanceScale`, `r.SceneColorFringeQuality` and `sg.EffectsQuality`) there is exactly one `48 8D 15 <disp32>` (`lea rdx, name`) inside one of two shapes. Shape 1 has `C7 44 24 20 <flags32>` at `L-8` and the call `FF 50 <slot>` at `C = L+7`; its scan pattern is `C7 44 24 20 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? FF 50 ??`, with `L = match + 8`. Shape 2 has `C7 44 24 20 <flags32>` at `L+7` and the call at `C = L+15`; its scan pattern is `48 8D 15 ?? ?? ?? ?? C7 44 24 20 ?? ?? ?? ?? FF 50 ??`, with `L = match`. Both patterns are searched once per process in the main module `.text` section, once per shape for the whole name list, with a collecting accept callback that returns false. The name is the zero-terminated UTF-16 string at the `lea` target; it is compared as a whole including the zero by the shared name comparison after checking that it lies inside the module.

`sg.EffectsQuality` is looked up in the same scan and kept separately; it is not one of the 50 settings and is never applied or restored. It is an int variable with the same registration shape at `L` = `0x8181C4` and is only read there. Changing `r.SceneColorFormat` at run time is safe: the scene render target allocation at `0x252EFC0` reads it for every view family (`0x252F109`), compares it with the format in use (`0x252F387`, object `+0x1DC`), and on a difference stores it and rebuilds all scene textures (`0x252F46E`); the only other reader is the high resolution screenshot code (`0x3A21817`).

The call slot gives the registration type: `0x10` float variable, `0x18` int variable, `0x30` float reference, `0x38` int reference; any other slot is refused. The request only asks for a float or int value: a slot must be a known one of that value type (float slots `0x10`/`0x30`, int slots `0x18`/`0x38`), and whether the setting is a variable or a reference follows from the slot. A name is accepted only if exactly one registration has the name, its slot has the wanted value type, and every check below passes before the first value is written:

- For variable slots (`0x10` or `0x18`), `48 89 05` at `C+10` stores the object pointer global and `48 89 05` at `C+40` stores the data pointer global. Both instructions must fit in `.text` and resolve inside the module, the data global must equal the object global + 8, both pointers must be non-null, and the data pointer must equal the object pointer + `0x48` (compared before reading through either pointer). The data holds two 4-byte values (game thread and render thread); different readers use different ones, so both are written.
- For reference slots (`0x30` or `0x38`; only seen with the `C = L+7` shape), `4C 8D 05` at `L-15` is the address of the plain 4-byte value the engine reads; it must lie inside the module, fit 4 bytes and be 4-byte aligned. There is one value and no thread copy.
- Every current value must be plausible for the kind: float finite, zero or magnitude `1e-6` to `1e6`; int `-1` to `200000000`. This also refuses a float read as int and the other way round.

A variable that is not accepted is left alone and the others still work. All failures of the scan go into one warning line: `fate-extra engine_settings: N of 50 settings left unchanged: <name> (<reason>), ...`. If `sg.EffectsQuality` is not accepted, the settings that need it are left unchanged with reason `effects quality not found` and the other settings still work.

**How values are applied and restored**

Per value the state `applied`, `written` and `original` are 32-bit patterns and the shared value is accessed with `std::atomic_ref<uint32_t>` relaxed.

- Restore: if `applied`, put `original` back only if the value still holds `written` (compare-exchange), then clear `applied`.
- Apply `wanted`: if `applied` and current equals `written`, do nothing when `written` equals `wanted`; otherwise write `wanted` and keep `original`. Otherwise, if current equals `wanted`, clear `applied` and leave it; else remember current as `original`, write `wanted`, set `written` and `applied`.

`OnInitDevice` (D3D12) scans once per process and applies the accepted values immediately, so they count before the first map loads. `OnGameTick` applies them again because the game's quality settings can change some of them. `OnDestroyDevice` restores them and keeps the proven variables for the next device. A restore never overwrites a value somebody else set. Group toggles off restore only that group's values and on apply them. There is no allocation, string work or log per tick. In Tracy builds, when an apply changes a value while Tracy is connected, one message `Engine setting: <name> <old> -> <new>` is sent, which records what the game itself had set; no message is sent per tick when nothing changes. In Release there are no group toggles and the values are always applied.

**Left out on purpose**

- `r.Streaming.MaxTempMemoryAllowed` is owned by `texture_loading.hpp` and stays 20.
- `GeometryCache.OffloadUpdate`, `s.MinBulkDataSizeForAsyncLoading` and `r.ReadBuffer.MaxRenderingBytesAllocatedPerFrame`: nothing in the exe reads them.
- `s.IoDispatcher*` and `D3D12.ZeroBufferSizeInMB`: only read at startup, before the addon can set them.
- `p.RemoveFarBodiesFromBVH` and `r.ParallelGeometryCollectionBatchSize`: Chaos physics; the game ships PhysX.
- Ultra+'s debug, crash and log variables and those that do not exist in this game.

See the Engine Settings line in `README.md` for manual verification.

## Tracy recording

All Tracy use in this folder includes `tracy_zones.hpp`, never `<tracy/Tracy.hpp>` directly. Hooks run at `init_device` before the swapchain starts the manual-lifetime profiler, so the header keeps `TracyIsConnected`, `ZoneScopedN`, `TracyPlot` and `TracyMessage` inactive until `TracyIsStarted` is true.

### Recording pass

| Name | Kind | What it answers | Source file |
| --- | --- | --- | --- |
| `Class.Function` zones, text = object name; Kismet library calls skipped | Zone | Which script functions ran, on which object, and what each cost | `script_stats.hpp` |
| Component and actor update zones, text = `owner class\|owner name\|component name` or actor name | Zone | Which objects and components updated, including nested updates, and what each cost | `update_stats.hpp` |
| `Game tick`, text = tick number; plot `Game objects` | Zone, plot | Game tick cost and object count | `game_tick.hpp` |
| Plots `Camera X`, `Camera Y`, `Camera Z`, `Camera yaw`, `Camera pitch`, `Field of view`, `Camera distance moved`; messages `Camera cut: <actor class>\|<actor name> <x y z> <pitch yaw roll> fov <f> moved <d> turned <deg>` and `Camera blend started` / `Camera blend ended` | Plot, message | Where the camera is, when it cuts or blends, and which actor it follows | `camera_stats.hpp` |
| `Finish map switch` (type, missing before/after), `Add map part` (name, time limited, visible after, slot), `Hide map actors`, `Show map actors`, `Hide map part` (name, delayed, time limited) and `Create light textures early` (name, brick size) zones | Zone | Map switch cost, map part add/hide/show work and early light texture creation | `map_part_stats.hpp`, `spread_loading.hpp`, `early_light_textures.hpp` |
| Messages `Map part <name>: state a -> b, target t, visible v, lighting part l, should be visible s, block b, by <source>`, `Map part being added`, `Map part being removed`, `Map part delayed`, `Lighting part moved first`; plots `Map parts visible`, `Map parts missing` | Message, plot | Map part state changes, the part being added or removed, missing parts and delayed parts | `map_part_stats.hpp`, `spread_loading.hpp`, `lighting_part_first.hpp` |
| `Rebuild lighting` zone, text `<n> updates batched, <k> objects kept, <r> rebuilt, <x> not drawn, light volumes <before> -> <after>, mixed <0/1>, active <same\|changed>`; messages `Lighting rebuild merged`, `Lighting rebuild not needed`, `Lighting rebuild skipped` and `Light volumes changed during a frame: <a> -> <b> by <frame end\|object update>` | Zone, message | Lighting rebuild cost, kept/rebuilt/not drawn objects, dropped rebuilds and light volume, active level and data changes | `lighting_updates.hpp` |
| `Remove hidden objects early` zone, text `<n> objects of <m> changed` | Zone | Cost of taking hidden map objects out of the scene right after the map switch, how many objects were handled and how many had the dirty bits before the mark and class filters | `hidden_objects.hpp` |
| `Update render scene` (added/removed) and `Wait for render thread` zones | Zone | Render scene update and game wait for the render thread | `scene_stats.hpp` |
| `Update distance field atlas` zone (only when new meshes are pending) and message `Distance field atlas remade: texture <old> -> <new>, contents before AxBxC, after AxBxC, N new meshes, M existing` (old texture prints as `none` when null) | Zone, message | Distance field atlas update cost, old and new texture size, contents size before and after, and new and existing mesh counts | `distance_field_atlas.hpp` |
| `Size object list` zone, text `<objects> objects, <instances> instances` | Zone | Distance field object list resize, object and instance counts | `distance_field_objects.hpp` |
| Message `GPU passes (8 frames ago): <start ms>\|<name>\|<ms>\|<draws>\|<dispatches>;…`; plots `GPU busy ms`, `GPU span ms`, `Draw calls`, `Dispatches`, `Copies` | Message, plot | Which GPU passes ran in time order, their size, duration and draws or dispatches, and per-frame command counts | `profiling.hpp` |
| 480x272 SDR picture of each presented frame, sent 8 frames later | Picture | What was on screen frame by frame (sRGB, scRGB or HDR10 PQ back buffer converted with soft highlight compression to 203-nit white) | `frame_images.hpp`, `frame_images/frame_image.cs_5_0.hlsl` |
| Messages `Capture info: game base 0x… addon base 0x… build <date time> output WxH format colorspace`, `Settings: key=value;…` and `Settings changed: key=old->new` | Message | Game and addon base addresses, build time, output size, format and color space, and addon settings at connect and when changed | `profiling.hpp` |
| Zones `Rebuild character materials`, `Gather character materials`, `Request files`, `Wait for files` (details below) | Zone | Character material rebuilds and background file requests at cutscene starts | `material_rebuild_stats.hpp` |
| Plot `Cutscene playing`; messages `Cutscene started` and `Cutscene ended \| <s> s` | Plot, message | Whether a cutscene plays and how long it lasted | `cutscene_state.hpp` |
| Messages `Memory cleanup held` and `Memory cleanup hold ended \| <scene end/time/memory/request/option> \| <s> s`; plot `Memory cleanup held` | Message, plot | Whether a timed cleanup is held in a cutscene, why it ended and for how long | `memory_cleanup.hpp` |
| Plots `Event scripts skipped` and `Event scripts run` | Plot | Interact and look-at script ticks run or skipped in a cutscene | `event_scripts.hpp` |

### Material rebuilds and file requests

**What the game does**

In the first frame of a cutscene, about 40 character material rebuilds run in the manager tick `0x18670A0`, which ticks every toon component in the area, not only the cutscene characters. Each rebuild calls `0x150F480(component, quality)`, which creates a new material instance per material and copies all values. A cutscene wait at `0x151A310` calls `0x39D93F0(handle at component + 0x4C0, 0, true)`, the engine's wait for a background file request, and then rebuilds the materials. The requested files are an array of soft paths at `handle + 0x68` (count at `+0x70`), filled by the engine's `FStreamableManager::RequestAsyncLoad` at `0x39CF330`. `0x151F660(component, in_background)` gathers the character materials and requests their files.

**What we record**

`material_rebuild_stats.hpp` hooks the four functions in Tracy builds only. There is no toggle, and the recording stays in the Tracy build. Release builds contain nothing from the file.

| Zone | Target RVA | Text |
| --- | --- | --- |
| `Rebuild character materials` | `0x150F480` | `<owner name> \| <owner class> \| quality <old> -> <new> \| from 0x<caller> \| fade <value> \| hidden <0/1> \| drawn <0/1> \| meshes <n> \| files pending <0/1>` |
| `Gather character materials` | `0x151F660` | `<owner name> \| in background <0/1> \| files requested <n>` |
| `Request files` | `0x39CF330` | debug name, file count, then one path per line |
| `Wait for files` | `0x39D93F0` | file count, then one path per line |

- `Rebuild character materials` reads the values before the original runs: owner at `component + 0xA0`, class at `owner + 0x10`, old quality byte at `component + 0x502`, fade float at `component + 0x508`, mesh count at `component + 0xC0`, files pending from the pointer at `component + 0x4C0`, and hidden from owner byte `+0x58` bit `0x20`. The caller is `_ReturnAddress()` minus the main module base. `drawn` calls the game's own `WasRecentlyRendered(owner, 0.2)` at `0x3387BD0` (only called, not hooked); if its pattern is missing the text shows `drawn ?`.
- `Gather character materials` reads the owner name before the original, calls the original, then reads the requested file count at `handle + 0x70` (0 when `component + 0x4C0` is null).
- `Request files` forwards all eight arguments unchanged and returns the original result. It reads the debug name (`FString`: data pointer at `+0`, length with terminator at `+8`) and the files array (`TArray` header: data pointer at `+0`, count at `+8`; each entry is `0x18` bytes with the `FName` at entry `+0`) before the original runs, because the original moves the arrays.
- `Wait for files` forwards all arguments unchanged and returns the original result. If byte `handle + 0x10` is set (already loaded) or the handle is null, it forwards without a zone. Otherwise it records the array at `handle + 0x68` and count at `handle + 0x70` before the original runs.
- Text is built only when `TracyIsConnected` and on the game thread; off the game thread or when Tracy is not connected, each hook forwards only. Zone text is cut at 4000 bytes with the full count kept at the start.
- Each pattern is checked on its own: a missing pattern logs one warning and only that zone is missing. Missing `WasRecentlyRendered` only changes `drawn` to `?`. Patterns use wildcards on RIP displacements, and the RVAs in the table are for checking only.

**Why it is safe**

- Every hook forwards all arguments and the original result unchanged.
- Pointers are checked before any field is read; null owner, null component, null handle, null array and empty lists produce text without reading invalid memory.
- `WasRecentlyRendered` only reads. It is called only on the game thread while Tracy is connected, with a non-null owner.
- The file is entirely inside `#ifdef FATE_EXTRA_TRACY`; the release build includes none of it.

**Code**

- Files: `src/games/fate-extra/material_rebuild_stats.hpp`; include and device events in `src/games/fate-extra/addon.cpp`
- Main functions: `HookRebuildCharacterMaterials`, `HookGatherCharacterMaterials`, `HookRequestFiles`, `HookWaitForFiles`, `OnInitDevice`, `OnDestroyDevice`
- Target RVAs: rebuild `0x150F480`, gather `0x151F660`, request files `0x39CF330`, wait for files `0x39D93F0`, `WasRecentlyRendered` `0x3387BD0`
- Setting: none

## Picture quality

### Smooth Portraits

`portraits.hpp` is a picture quality feature, not an optimization. It draws the dialogue portrait draw call into its own 2x or 3x resolution RGBA8 sRGB target, filters the art texture in linear light over its pixel footprint, and composites a linear-light `N x N` box downsample (replacing the tent filter and `sqrt`/square color space) back over the game target. It matches portrait draws by viewport aspect, render target format, and pipeline state (blend state), so it works across all Spine vertex and pixel shader permutations, with eager art-filtered replacements for `0x703E1A8A` and the effect shader `0xA8073CBB` and lazy generic supersampling for any other Spine portrait pixel shader. It batches consecutive portrait draws into one clear and one composite. The target stores premultiplied color and coverage alpha (about 32 MB at 2x and 73 MB at 3x at the usual portrait size). A background job prepares the composite objects, replacement pipelines and target before they are needed. Draws are rejected on their render target and pipeline before any state copy, because the full copy cost about 1.5 us per draw on every shadow map draw. In a standalone RTX 4070 test with simple art, the GPU cost for one 1400x1440 portrait was about 0.1 ms at 2x and 0.2 ms at 3x. The in-game result is not measured yet. The user confirmed the M49 look.

- Code: `src/games/fate-extra/portraits.hpp`; setting label `Smooth Portraits`, key `SmoothPortraits`, section `Characters`; wiring in `addon.cpp`.

### Fade Character Outlines

`outline_fade.hpp` is a picture quality feature, not an optimization. Character outlines are separate skeletal mesh components (`OutlineMesh`, `FaceOutlineMesh`, `HairOutlineMesh`, `BangsOutlineMesh`, `LegOutlineMesh`, `ShoeOutlineMesh` and accessory `Outline`). Each has a draw limit; past it the whole mesh is removed in one frame, so the outline pops. The game stores the limit divided by the view distance scale and the renderer multiplies it back, so the real limit in metres is `LDMaxDrawDistance * current view distance scale / 100`; both values are read live. Outline width comes from the outline vertex shaders, which read six values from `MPC_CharaCommonAndDissolve` (or from the material instance for a few face outlines and cutscene materials): `a = NearSize + (FocusSize - NearSize) * sat((d - NearDistance) / FocusDistance)` and `width = d * (a + (FarSize - a) * sat((d - FocusDistance) / (FarDistance - FocusDistance)))`.

The feature hooks `UPrimitiveComponent::SetCullDistance` to find the outline components and reads their draw limits; it also marks the list dirty when a tracked component's stored draw distance changes during the call. It uses the limit that most live outline components share: components without a usable limit (not finite, at most 0, or outside 1..1000 m after scaling) count together as one "no limit" group, and if that group is the largest there is no shared limit; a tie takes the larger limit, and further distinct limits beyond 16 are ignored. This keeps a newly created character's temporary limit (6000 or `FLT_MAX` for up to about 0.9 s) from changing the fade for everybody. It fits a new curve for the shared limit: the original width up to 70% of the limit (at most about 8.3% different), then a straight line to zero width exactly at the limit. The fit is cached by the six values and limit (32 entries, shared with the per-material path) and runs only when the input changes. The six shared values are set through the collection's scalar setter. The fade also works in cutscenes: the full pass runs on the tick a cutscene starts or ends and on the next 10 ticks, because the outline materials are swapped around that moment, and otherwise every 30th tick.

Dynamic material instances whose parent material instance holds all six names (the face outlines of a few named characters and the `*_CS` cutscene materials) use their own component's limit, independent of the shared limit; a component without a usable limit gets the parent's originals. If the fitted curve's error is at most 0.1 (the crowd values), the fitted values are written to the instance, as before. Otherwise a far curve keeps the original values exactly where the original far segment is valid up to 70% of the limit, then falls linearly to zero at the limit: the instance gets the far curve when its component's bounds origin is at least the midpoint between those two distances from the camera, and the originals when it is nearer; both curves meet there, so the switch is not visible. The distance is checked every tick and values are written only when the side changes. The camera location comes from Update Visible Characters First's camera manager (used only when that feature and Build Only Last Text's camera view check are installed); without a usable camera these instances keep their originals and one warning is logged once, while the crowd values and the shared fade still work. The addon checks component and material with `IsAliveNamed` before touching them, keeps values on an alive instance that is not in use right now (it returns in the next cutscene), drops dead materials and entries whose component is dead without writing, and restores the parent values when the option is turned off, the component is alive but its limit is no longer usable, or room is needed. Shared (non-dynamic) materials are never written. With the option off, the original values are used.

- What it relies on: byte patterns for the limit site, `SetCullDistance`, the collection scalar setter, the world collection lookup, the material scalar setter and its by-info setter. `ByteCheck` lists prove the draw distance, world and scalar array fields. The `OverrideMaterials` offset is found by name from `MeshComponent` and checked against `LDMaxDrawDistance` at `0x2B0` from `PrimitiveComponent`; if that check fails, only the per-material part is off. The camera location at `+0x1DF0` and component bounds origin at `+0x100` come from Build Only Last Text and Update Visible Characters First, whose checks prove those offsets; `camera_manager` is only set after the bounds check passed, and the per-material distance check also requires Update Visible Characters First installed.
- After a game update: a missing pattern or failed field check logs one warning naming Fade Character Outlines and turns the feature, or only the per-material part, off; the game runs unmodified. No real game update was tested.
- Limits: a cutscene camera cut still changes outlines at once; for one frame after a cut the side chosen for a character with its own values comes from the previous camera. One shared curve per level uses the most common limit, so a character whose limit differs from the shared one still pops at its own limit when it uses the shared values. If no outline is alive, the view distance scale is not finite, or the shared limit is outside 1..1000 m, the shared collection keeps its originals. A single log line reports the shared limit once per process, on the first use of the fade.
- Code: `src/games/fate-extra/outline_fade.hpp` and `src/games/fate-extra/outline_fade_curve.hpp`; setting label `Fade Character Outlines`, key `FadeCharacterOutlines`, section `Characters`.

### Smooth Character Movement

`character_movement.hpp` changes both main characters' locomotion animation state without changing the input or engine code. It also covers the prologue character with the run part only; the female and male main characters' values and code path results stay unchanged. It runs on the game thread in `HookEngineTick` before the engine tick and uses reflection to find the objects. The male arm blend in `arm_blend.hpp` adds one exe pattern (the blend space pose function) and one detour, installed and removed with the device hooks; the rest of the feature has no exe pattern or hook.

| value | female | male | prologue |
| --- | --- | --- | --- |
| `WalkLoopAnim` name | `A_MaWma00_Fl_Walk_L` | `A_MaMan00_Fl_Walk_L` | `A_NpMan00_Fl_Walk_L` |
| walk speed / extra to run speed (cm/s) | 134 / 448 | 128 / 463 | - |
| walk step length / extra to run (cm per cycle) | 156 / 181 | 150 / 193 | - |
| original walk marker times R, LF, L, RF | .003 .349 .615 .988 | .00035 .34685 .61198 .98463 | - |
| walk start clip: hand-over allowed after / RF contact time | 0.3 / 0.398 | 0.25 / 0.348 | - |
| run stop clip speeds left / right / short (cm/s) | 260 / 431 / 230 | 235 / 240 / 230 | 390 / 390 / 390 |
| `run_stop_level` | `WALK_LEVEL` (1.25) | 1.75 | 1.75 |
| `stop_long_level` / `stop_long_time` (s) | 2.08 / 0.2 | 2.2 / 0.1 | - |
| `walk_stop_run_clips` | false | true | - |
| `arm_calm` | 0 | 0.75 | - |
| `run_only` | false | false | true |

All other tuning (thresholds, hand-over windows, phase mapping, blend times, start positions 0.6 / 0.76, `stoppos`, landing divisor 590, new marker times and U-turn speed 400) is shared. The binding holds a pointer to the selected profile.

**What the game does and what we change**

- The stick value comes from `MovementInputStrength` and the live left stick dead zone: `v = (s > 0 ? z + (1 - z) * s : 0)`, where `z` is the `LowerThreshold` of the live `InputModifierDeadZone` modifiers on left-stick gamepad mappings, or 0.25 when none is found or the value changed. Keyboard gives `s = 1`; from standing it goes through the walk start like a full stick push.
- Smooth run start (always on with Smooth Character Movement): from standing, a full push of the stick or a key press first plays the walk start (about 0.3 s), then hands over to the run on the matching foot and speeds up with level interp speed `RUN_START_INTERP` 4 instead of 6 or 7, near full speed after about 0.7 s in total (before this change the run started at once, 3 m/s after 0.2 s). Standing means `horizontal_speed` below `STANDING_SPEED` 60 cm/s; the walk start state itself does not depend on speed, so it does not rely on the character still being below 60 cm/s there. It does not apply in the air (where the old immediate run remains), when already moving at 60 cm/s or more (walk end or the runstop clip while still rolling), walking and then pushing fully, a push within 0.2 s of a release or while still moving, light pushes, U-turns, stopping, jumping and landing. Confirmed in game by the user ("this feels good").
- Smooth stop (always on with Smooth Character Movement, both characters): in the Run state (not in the air) the level target is `run_stop_level` while `run_stop` is true (female `WALK_LEVEL` 1.25, male 1.75) and `level_of(v)` otherwise, and the hand-over to the walk also requires `!run_stop`. Releasing the stick with `DesiredWalkSpeedLevel >= 2.1` sets `run_stop` for that release; while `run_stop` is true `rest_time` follows the current tick, so the 0.2 s and 0.9 s rest times count from the start of the stop clip. The stop clip is short when `RunStopAnima` equals `RunFwdStopLeft2` and that differs from `RunFwdStopLeft`, or equals `RunFwdStopRight2` and that differs from `RunFwdStopRight`; the clips are compared by pointer because the property values are the shared animation asset objects, and the male short slots hold the same clips as his long slots (his `stop_short_speed` 230 is unused), while the female short clips are separate hard brakes of 230 cm/s. A stop is allowed from 0.05 s after release when `desired_level <= stop_long_level` (female 2.08, male 2.2) or the time reaches `stop_long_time` (0.2 s female, 0.1 s male) for a long clip, or `desired_level <= STOP_SHORT_LEVEL` 1.7 or `STOP_SHORT_TIME` 0.3 s for a short clip; before that `CanBlendIntoRunStop` is cleared and `owed` set as in the 0.05 s hold, and after `STOP_MAX_TIME` 0.45 s an owed bit is set back. A release with `DesiredWalkSpeedLevel < 2.1` keeps the 0.05 s hold. On entering runstop the clip speed from the profile (left / right / short) gives `stop_scale = clamp(horizontal_speed / speed, STOP_MIN_SCALE 0.35, 1)` with 1 for any other clip; while in runstop the root motion scale is `1 - (1 - stop_scale) * BlendWeight` of the runstop player, or the smaller value when a landing scale is active. The tick reads `stick` as `MovementInputStrength` only while the game's own `HasMovementInput` bool is set (else 0), so the stop follows the game's input decision instead of its 1-2 frames later strength reading. Confirmed in game by the user.
- Male walk stop (always on with Smooth Character Movement, male profile only; the female profile is unchanged): his `A_MaMan00_Fl_Walk_E` clip slides the right toe into the idle stance (female under 1 cm), while his run stop clips `RunFwdStopLeft` / `RunFwdStopRight` end exactly in the idle stance. `WalkEndAnim` on the locomotion instance (8-byte object property, original value kept for restore, patched by `p_walk_end_anim`) is set to the chosen run stop clip. In the walk start state (phase 0), the walk loop state (phase as today, loop phase + 0.015), and at the run-to-walk hand-over, one chooser sets both clip and start time from the loop phase p: p < 0.34 or p > 0.81 uses `RunFwdStopRight` with start 0.26 for p <= 0.18 or p > 0.81, linear through (0.18, 0.26) (0.24, 0.38) (0.34, 0.56); otherwise `RunFwdStopLeft` with start 0.30 for p <= 0.62, linear through (0.62, 0.30) (0.72, 0.39) (0.81, 0.54). The clip is written only when it changes, and neither clip nor start time is written while the walk end state is active. If the wanted run clip pointer is null, the original clip and `stoppos` are used. Entering the walk end state with a run clip scales root motion by `clamp(horizontal_speed / (right 154, left 133), STOP_MIN_SCALE 0.35, 1)` weighted by the walk end player's blend weight, combined with the other scales by min; the original clip is unscaled (1) and the scale is 1 again after leaving the walk end state. Cutscenes, lost control, option Off and binding drop restore the clip pointer. Confirmed in game by the user.
- Prologue character (always on with Smooth Character Movement; run part only, profile `run_only`): he always runs in the original game, so there is no walking for him (walking was offered and not chosen). His `WalkLoopAnim` is `A_NpMan00_Fl_Walk_L` (1.1667 s, no sync markers) and his run blend space `BS_NpMan00_Move_Loop` has 15 samples: 5 stand (y 0), 5 run (y 2.5, 0.6667 s) and 5 sprint (y 5), with no walk sample at 1.25; any stick strength gives `v` 1 (else 0), level 2.5 and 586 cm/s, 1.725 cycles/s. The run start uses the same smoothing as the main characters (speed no longer falls to 0 for about 76 ms; measured 15 of 15 starts). His stop clips move 390 cm/s at their start, and his long and short slots hold the same clip per side; a stop is allowed only at the matching step: `RunStopAnima` equals `RunFwdStopLeft` with run phase < 0.12, or equals `RunFwdStopRight` with phase 0.5..0.62 (his `run_stop` is set on every release with target level `run_stop_level` 1.75; the 0.05 s, level and time rules do not apply, the 0.45 s fallback stays). While `OnLand` is in Flip, the run loop start position follows the flip clip every tick: `frac(end_phase + (clip_time - contact) / RUN_LOOP_LENGTH + 0.03)`, with `RunFlipLeft` / `SprintFlipLeft` ending at phase 0 and `RunFlipRight` / `SprintFlipRight` at phase 0.5, and contacts 0.766 s (run) and 0.65 s (sprint); the reset after the turn compares with the last written value. Walk rates, the three walk-flag branches (run-to-walk, rested, has-rest), the sync marker reading and patching, and the walk stop clip are skipped; 0 walk samples are expected, no walk rate is patched and more than one matching landing player leaves the landing player unresolved instead of failing the binding. His air speed and landing speed stay the game's own. Confirmed in game by the user.
- Walk key (always on with Smooth Character Movement, setting `Walk Key` / `WalkKey` in section `Movement`, default Left Alt, choices Off, Left Alt, Caps Lock, C and X): while the key is held, the stick value `v` becomes `min(v, WALK_KEY_STICK)` 0.25 (the raw `stick` is unchanged), so a full keyboard push walks; `walk_key::IsHeld()` in `walk_key.hpp` checks the key first and only reads the foreground window when it is down, so the key has no effect while the game window is not in front. Confirmed in game by the user.
- Walk turning (always on with Smooth Character Movement, both characters): while our walk flag is set and the character is not in the air, `CorrectMeshRotation` turns with `min(GAME_TURN_SPEED, rate / max(angle, 1))` instead of the game's constant turn speed, where `angle` is `DeltaAngleControlAndCapsule` in absolute degrees and `rate` is `RUN_START_TURN_RATE` 500 when `v > 0.9` (the walk step before a run has to get under the 60 degree hand-over limit within the 0.3 s walk start) or `WALK_TURN_RATE` 320 otherwise; the write is skipped unless the value differs by more than 0.05 or returns exactly to `GAME_TURN_SPEED` 6, and small steering corrections under about 53 degrees while walking or 83 degrees at the run start keep the game's 6. The constant lives in the `CorrectMeshRotation` script of the owner component class, where `1E` float 4.0 `1E` float 6.0 appear in that order; the 6.0 is patched and the 4.0 stays untouched. Running and sprinting keep the game's turning because only our walk flag outside the air changes it, and cutscenes, lost control, option off and binding drop restore 6.0. Confirmed in game by the user.
- Finish turn after a released push (always on with Smooth Character Movement, both characters): `CorrectMeshRotation` turns only while `ControlInputDir` is not near zero, and `GetDeltaAngles` sets `ControlInputDir` to a 12-byte zero vector constant without input, so a flicked walk step stopped turning partway. `ControlInputDir` is read by name on the owner component class (struct property, 12 bytes, read only); the constant is found in the `GetDeltaAngles` script as `01 <ControlInputDir property pointer> 23 <12 zero bytes>` and patched by `p_release_dir`. While `HasMovementInput` is set and the direction length is above 0.1, the tick copies the 12 direction bytes of the strongest push in the last 0.1 s (replace when the current `stick` strength is >= the remembered one, or when the remembered one is older than 0.1 s) and the last `DeltaAngleControlAndCapsule`; it also keeps the last direction bytes. When the input bit goes off on the ground outside Flip, the release angle is the last angle corrected by the yaw difference between the last direction and the remembered one; if it is above 10 degrees, the remembered direction bytes are written into the constant for `min(0.6, ln(angle / 3) / 6)` seconds. The game's 6.0 turn speed then finishes the turn; the walk turning limit does not apply because `DeltaAngleControlAndCapsule` reads 0 without input. The constant is exactly 12 zero bytes while nothing is being finished, is written only on start and end, and returns to zero on time over, new input, jump/fall, Flip, cutscene or lost control, option Off and binding drop. Confirmed in game by the user.
- Calmer male arms between walk and run (always on with Smooth Character Movement, male profile only): `BS_Move_Loop_Man` has only a walk sample (y 1.25) and a run sample (y 2.5), averaged, so at level 1.57-1.68 (stick 0.47-0.51) his wrists swing 36 cm and move 106 cm/s (walk 16 / 30); with the arms 75% closer to the walk pose (`arm_calm` 0.75) the measured swing is 23 cm and 67 cm/s. `arm_blend.hpp` hooks `UBlendSpaceBase::GetAnimationPose` (one exe pattern, one detour, installed and removed with the device hooks) for the male run blend space only. The object check reads the interface table pointer at +0x80 (must be inside the main module before it is followed), verifies slot 0 and its call at +0x7D, the class size 0xD8..0x400, reflected `PerBoneBlend` / `SampleData` offsets 0xB0 / 0xC8, an empty `PerBoneBlend`, and the `LeftArm` / `RightArm` names; any failure logs one `calmer arms unavailable` warning per process and leaves the rest of Smooth Character Movement working. The hook changes samples only when its target is set, strength > 0.001, the samples array is inside the run node, 2..16 samples are active and every sample index is in range; it sums walk weight `W`, run weight `R` and total weight `T` (walk + run + other), keeps the fallback for `W` or `R` < 0.001, computes `fade = clamp((W / T - 0.1) / 0.5, 0, 1)` and `cut = strength * arm_calm * fade` (without other samples this is the old curve); when `cut` is not above 0 it calls the original unchanged without copying. The arm weight of a run sample is `weight * (1 - cut)`, of a walk sample `weight * (W + R * cut) / W`, and other samples keep their weight, keeping the sum. A bone gets that arm weight when its chain of at most 64 parents contains `LeftArm` or `RightArm` (the bone itself counts), walking the reference skeleton bone array from the bone container; all other bones keep `TotalWeight`. It copies the samples, the per-bone float, the array header and the blend space object (class size bytes, 16-byte aligned) locally and never writes the game's objects or samples; every failing condition calls the original with the unchanged arguments. `arm_strength` (0..1) is stepped per tick by 3 per second (real time since the last tick, capped at 0.1 s) and published each tick: toward 1 in the Run state, not our walk flag, on the ground, no `run_stop`, `LIGHT_STICK` < `v` <= 0.9; unchanged while the stick is released (`v <= LIGHT_STICK`), `run_stop` or in the air while the run player's blend weight is above 0; 0 when that blend weight is 0; toward 0 otherwise. The blend space has its walk sample at direction 0, and its grid points at direction +-45 and level 1.25 are 1/3 stand, 1/3 walk, 1/3 run, so a direction of only 0.2-0.3 degrees already gives a stand (other) share above 0.001; rejecting any other weight made the hook fall back to the unchanged pose in 93 % of poses (41 switches in 40 s), and all 25 arm jumps of 4-18 cm in one pose were at such a switch, while the body pose is the same either way. So other weights are kept and the fade reaches zero before the walk share does. `ResetRuntimeState` sets and publishes 0; the target is set at the end of a successful bind and cleared in `DropBinding`, on device destroy and whenever the binding goes away. Female `arm_calm` 0 sets no target; full pushes, the run start, stops and all speeds, levels, step rates, legs and body stay unchanged. Limits: the pattern, interface, reflection and bone checks must hold; the bone lookup answers by name and uses the mesh bone index chain. Confirmed in game by the user.
- The movement level runs from 1.25 to 2.5 with `level(v) = 1.25 + 1.25 * clamp((v - 0.35) / 0.55, 0, 1)`. The walk and five run blend samples are driven by `c = (walk_speed + walk_extra * w) / (walk_step + walk_step_extra * w)` with `w = clamp((d - 1.25) / 1.25, 0, 1)` and the profile values above: walk sample rate `c * 1.1667 / 1.15`, run samples `c * 0.6667 / 1.15`. `MaxWalkSpeedLevelWhileWalking`, `WalkSpeedLevelInterpSpeedWalking`, `bWalkOnly`, the walk/run switch `BlendTime`, start positions and `InitialState` are driven with the same hand-over rules as the tested prototype: walk/run switches on the same foot, the 0.12 s hand-over, `stoppos`, the standing and rolling cases, and the 0.8 s safety net that drops our walk flag if the character still moves after release.
- Constant patches: zero the `GroupName` of the runbegin, runstop and Flip players; `Run` blend space `startPosition` 0 -> 0.6; OnLand crossfades runbegin->Run 0.1 -> 0.4, Run->runstop 0 -> 0.15, runstop->runbegin 0 -> 0.12, runbegin->runstop 0 -> 0.10, Run->Flip 0 -> 0.12, Flip->Run 0 -> 0.20; OnLand has two runbegin->Run transitions, and only the one with CrossfadeDuration > 0 (0.1) is patched while the 0 one stays untouched; U-turn speed constant 50 -> 400 in the `ExecuteUbergraph_ABP_RecLocomo` script; walk loop sync markers R/LF/L/RF at the profile's original times -> .098/.392/.680/.975.
- On the first tick of an active OnLand transition, a trigger value equal to 0.4 or 0.2 is shortened to 0.1 and the single remaining-time value in the 0.04 s range is lowered by trigger - 0.1 (minimum 0.001). The 0.4 trigger also sets `TargetWeightInterpolationSpeedPerSec` of `MoveStartBS` to 0.5 until the blend ends or 0.15 s. The 0.2 trigger is only shortened while the U-turn is tracked.
- U-turn: entering Flip remembers `FlipAnima` and starts the run loop at 0.76; while in Flip and for 0.15 s after leaving, another chosen flip animation is replaced with the remembered one. `FlipTurn` is cleared in runbegin and Flip, `CanBlendIntoRunStop` in Flip; after leaving Flip for 0.05 s with no hand-over the run loop returns to 0.6. A stick at rest in Run without walking or falling holds `CanBlendIntoRunStop` off for 0.05 s (a crossing of the centre is not a stop), then sets it back.
- `FlipTurn`, `CanBlendIntoRunStop` and `FlipAnima` are momentary values the game writes itself; they are never stored in the patch table and no old value is written back, because a stale flag could start a U-turn or stop. They are cleared/set directly in their masked bit and `FlipAnima` is written directly during the turn. If a crossing hold ends for a reason other than the stick being pushed again (leaving Run may forget it), or if control is released or the binding is dropped while `CanBlendIntoRunStop` is held off, the bit is set back while A is alive.
- Air (MovementMode 3): `MaxWalkSpeed = min(original, walk_speed + walk_extra * clamp((v - 0.35) / 0.55, 0, 1))` for `v <= 0.9`, else original. The original is read on the ground (537.5); if first bound in air it waits for the ground. Landing root motion scale is `1 - (1 - k) * BlendWeight` while the landing player's time advances in the 0.04 s window, with `k = clamp((walk_speed + walk_extra * clamp((v - 0.35) / 0.55, 0, 1)) / 590, 0.2, 1)` for `v < 0.9`, else 1.
- Left and Right Stick Dead Zone (0-25 %, default 10, works without the movement toggle and with any pawn): each stick has its own option, action prefix (`IA_Axis_Left_` or `IA_Axis_Right_`), live modifiers, last slider and patch table, sharing one mapping layout and one mapping-change check/scan. A gamepad mapping whose action matches the stick prefix patches every `InputModifierDeadZone` whose `LowerThreshold` is 0.25 to that stick's slider / 100; mouse and keyboard mappings stay at 0.25. At 25 % only that stick's originals are restored and its patches are cleared; the other stick is unaffected. The live `EnhancedActionMappings` array pointer, count and first modifier are compared each tick; the mappings are scanned again only when they change or a slider moves. `EffectiveDeadZone()` uses the left stick only.
- While a cutscene is active, or while the story's walk-only mode is on, the driven values are restored to their originals, our walk flag is off, and the constant patches stay. `bWalkOnly` is a whole-byte bool (field size 1, byte offset 0, byte mask 1, field mask 0xFF, at Proxy + 0x91B in the animation instance); the game's script write stores exactly 0 or 1, the engine copy counts any non-zero value as on, and no other exe code reaches the byte. Our walking writes `0x03`: on for the engine and distinct from the story's 1; `UpdatePatch` refuses to overwrite or clear a byte that is neither the original nor ours. Without control, a non-zero byte waits; with control, a cutscene or a byte other than our expected 0 or 3 restores the driven originals. When that ends, control is taken again. Turning the movement option off restores all movement patches (reverse order, owners alive and still holding our bytes) and keeps the dead-zone slider patches. Not tried in a story scene yet.

**Safety and limits**

- Every pointer is checked for null, counts are bounded, owners and animation classes are checked with `IsAlive`, and every write verifies the expected old bytes (original or ours) before writing. Restores run in reverse order only on a living owner that still holds our bytes. Patch tables are fixed size (64 movement patches, 64 dead-zone patches per stick).
- Binding to both main characters is by reflection: node structs derive from `AnimNode_Base`, state machines are `OnLand`, `WalkMachine` and `RecLocomoBaseLayerStates`, states/transitions/markers/samples are found by name and checked against the expected counts, types and lengths (walk loop 1.1667, run loop 0.6667; markers R, LF, L, RF). The profile is selected by the `WalkLoopAnim` name from the table above; a name matching none of the three profiles is ignored silently. `StateMachineIndexInClass` must be at +0x10; runtime state and transition count must be in range (0..states, 0..8). WalkStart, WalkLoop, WalkEnd and Landing use the unique sequence player of their state; the game fills a player's `Sequence` only when its state first plays, so the walk loop `Sequence` is not compared and `WalkLoopAnim` supplies that asset (male flip, walk and landing players are likewise empty until first used and are not checked). Run uses the state's unique `AnimNode_RotationOffsetBlendSpace` and resolves its `BasePose` link id (a direct index into the node list, not reversed) to the `AnimNode_BlendSpacePlayer` that is also in the Run state's players; runbegin requires exactly one `AnimNode_BlendSpacePlayer`.
- Binding retries: current state -1 or a null needed object pointer (`WalkLoopAnim`, `MoveLoopBS`, `MoveStartBS`, `RunJumpLand`, the flip animations, `OwnerRecLocomoComp`, `CharacterMovement`) is NOT_READY, retried every 0.25 s without limit and without a log. NOT_APPLICABLE is retried every 1 s without a log. FAILED is retried every 1 s for the same A; only if it still fails 5 s after the first failure for that A, one warning per process logs `Smooth Character Movement` and the first failed name and the retries stop for that A. No binding is attempted while a cutscene is active. Turning the setting Off or changing the pawn/A/M key forgets the retry state. A false return from an active binding tick drops the binding, logs once and stops for that A. A failed dead-zone lookup logs one warning per process naming `Stick Dead Zone`.
- Limits: stairs, slopes, dash and other frame rates are not covered. If the game changes any checked reflection name, type, value or structure size, that feature or the specific binding is turned off. The game creates new mapping copies when switching keyboard/controller, so the dead-zone scan rebuilds then. The tutorial or other external writes to the same animation values while controlled are protected by the original/ours byte check (writes stop for a value whose owner changed it away).
- In Tracy builds: zone `Smooth movement`; plots `Movement stick`, `Movement level`, `Movement OnLand state`, `Movement walk flag`, `Movement arm calm`.
- Code: `src/games/fate-extra/character_movement.hpp`, `src/games/fate-extra/arm_blend.hpp` and `src/games/fate-extra/walk_key.hpp`; setting labels `Smooth Character Movement` (`SmoothCharacterMovement`), `Walk Key` (`WalkKey`), `Left Stick Dead Zone` (`LeftStickDeadZone`) and `Right Stick Dead Zone` (`RightStickDeadZone`) in section `Movement`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`; shared property lookup in `game_objects.hpp`.

### LOD Distance

`lod_distance.hpp` is a picture quality feature, not an optimization. It sets the engine's two Unreal console variables `r.StaticMeshLODDistanceScale` and `foliage.LODDistanceScale` to the presets of the Ultra+ mod. Lower static mesh values keep static mesh LODs detailed further away; higher foliage values keep foliage detailed further away. The default option `Game` writes nothing, so the value set by the game, Engine.ini or another mod is left alone. It uses the shared lookup and apply/restore code in `named_variable.hpp`, the same code Engine Settings uses.

| Option (index) | `r.StaticMeshLODDistanceScale` | `foliage.LODDistanceScale` |
| --- | --- | --- |
| Game (0) | not touched | not touched |
| High (1) | 0.5 | 2.0 |
| Very High (2) | 0.5 | 2.5 |
| Epic (3) | 0.25 | 3.0 |

Both are UE float console variables with the engine default 1.0 and no change callback. The value data is `float[2]` (game-thread and render-thread copies); different readers use different slots, so both slots are written and restored. Registration writes two neighbouring globals: the variable object pointer, then 8 bytes later its data pointer. The object's value data is at `+0x48`, so the data pointer equals the object pointer + `0x48`.

**How they are found and proven**

Both names are found by `named_variable::Scan` in one scan of the two registration shapes in the main module `.text` section, with the name comparison and all registration, pointer and plausibility checks described under Engine Settings. Both must be float settings (a float slot: `0x10` float variable or `0x30` float reference), and the variable or reference layout follows from the slot; there are no fixed patterns in `lod_distance.hpp`, so the lookup follows the names if a game update only moves code. Both settings are needed. If either fails, one warning names the variable and the reason and ends `LOD Distance unavailable.`, nothing is written and the setting stays hidden.

**How values are applied and restored**

On every game tick after the game's own tick, both slots of each variable use the shared per-value rules in `named_variable.hpp` with `std::atomic_ref<uint32_t>` relaxed accesses. With `Game` selected, an applied slot gets `original` back only if it still holds `written` (a compare-exchange), then `applied` is cleared; a slot that is not applied is not touched. With a preset selected, an applied slot still holding `written` is updated to the new preset and keeps `original`. Otherwise (first use or the value was changed by someone else), if the current value already equals the wanted value the slot is marked not applied and left alone; else `original` is set to the current value, the wanted value is written, `written` is set to it and `applied` is set. The option index is clamped to the table before use. There is no allocation, log line or string work per tick, and no Tracy messages. On destroy of our device the same restore as for `Game` runs, then `device` and `installed` are cleared; the proven variables are kept for the next device. If the option is `Game` from the start, or when turning it back to `Game`, the game's values are never overwritten if someone else changed them in the meantime.

**Verification and cost**

In game, select a preset and compare distant static meshes and plants with `Game`; Epic keeps the most detail far away. Switch between presets and back to `Game`; a value changed by the game or another mod while a preset is active is not overwritten when returning to `Game`. With nothing failing, `ReShade.log` has no `lod_distance` warning; a failed proof logs one warning naming the variable and reason ending `LOD Distance unavailable.` and the setting stays hidden. The FPS cost was not measured; Epic is expected to cost the most because it keeps the most detailed meshes and foliage in view.

- Code: `src/games/fate-extra/lod_distance.hpp` (variable lookup and apply/restore shared in `named_variable.hpp`); setting label `LOD Distance`, key `LodDistance`, section `Level of Detail`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

### View Distance

`view_distance.hpp` is a picture quality feature, not an optimization. It multiplies the engine's Unreal console variable `r.ViewDistanceScale` by 2 or 3 so objects and plants are drawn further away. The default option `Game` writes nothing, so the value set by the game, Engine.ini or another mod is left alone. It uses the shared lookup and apply/restore code in `named_variable.hpp`, the same code Engine Settings uses. Confirmed by the user in game: no stutters, and the x2/x3 outlines are fine; the FPS cost was not measured.

| Option (index) | `r.ViewDistanceScale` |
| --- | --- |
| Game (0) | not touched |
| x2 (1) | game value × 2 |
| x3 (2) | game value × 3 |

`r.ViewDistanceScale` is a UE float console variable with the engine default 1.0 and two value slots (game-thread and render-thread copies), so both slots are written and restored. Nothing draws from it directly. One engine function with no arguments and no return value, called on the game thread only, reads it, copies it into a cached struct every draw-distance check uses, does nothing when the values are unchanged, and flushes the render thread once when they change.

**Outline poses**

Character outlines are separate meshes drawn up to 20 m. The game stores their draw limit divided by the view distance scale (`CachedMaxDrawDistance`, mesh `+0x2B4`: 2000 at scale 1, 667 at scale 3) and the renderer multiplies it back, but the game function that decides once per character per tick which hidden meshes keep their pose fresh (`0x16E00A0` for reference) compares the camera distance with the stored limit plus 10 cm and forgets the scale. At x3, hidden outlines get fresh poses only within 6.77 m though they are drawn from 20 m, so they can appear for a moment in a pose hundreds of frames old. `outline_poses.hpp` hooks that function. The hook always calls the original first with all arguments unchanged. Then, only when View Distance is x2 or x3 (with Game it only forwards), it repeats the game's mesh loop without the `SetKeepPose(mesh, false)` step, using the real limit `stored limit * scale + 100` (1 m early, because a running character covers more than 10 cm per frame), compares squared distances, and skips meshes whose stored limit is not finite or at most 0. Meshes the original already kept need no special case. The hook runs on the game thread only and has no allocation, logging, strings or Tracy output; it needs no game tick. Outlines still end at the game's own 20 m because the game divides their limit by the scale; this hook only keeps their poses fresh up to the distance where they are drawn. Confirmed by the user in game: no stutters, and the x2/x3 outlines are fine; the cost was not measured.

The function is found by its unique start pattern. `ResolveCall` at `+0x7F` (mesh component), `+0xDE` (skinned mesh class), `+0x10E` and `+0x1B0` (`SetKeepPose`; both must resolve to the same function), and 15 `ByteCheck` entries prove every field used and the distance comparison. Any failure logs one warning `fate-extra outline_poses: <reason>; outlines can appear in an old pose with View Distance x2 or x3.` and nothing is hooked; View Distance stays available.

**How it is found and proven**

The variable is found by `named_variable::Scan` with one FLOAT request, with the same registration, pointer and plausibility checks described under Engine Settings. That engine function is the only one that looks up all three names `r.ViewDistanceScale`, `r.ViewDistanceScale.SecondaryScale` and `r.ViewDistanceScale.ApplySecondaryScale`; each lookup is `48 8D 15 <rel32 to UTF-16 name> 41 B0 01` (`lea rdx, name; mov r8b, 1`), followed later by the lookup call. `r.ViewDistanceScale` has one other `lea rdx` use with different bytes after it, which the pattern does not match. The main module `.text` section is scanned for the 10-byte lookup pattern with the displacement wildcard; each hit's name is resolved with `pattern_scan::ResolveRelative` inside the main module and compared exactly including its terminating zero with the shared comparison in `named_variable.hpp`. The hit is turned into a function start with `RtlLookupFunctionEntry`, following chained unwind info to the primary entry. Exactly one lookup per name, and the same function start for all three, is required. Any failure logs one warning `fate-extra view_distance: <what>: <reason>; View Distance unavailable.`, nothing is written and the setting stays hidden.

**How values are applied and restored**

On every game tick after the game's own tick, both slots use the shared per-value rules in `named_variable.hpp` with `std::atomic_ref<uint32_t>` relaxed accesses. With `Game` selected, an applied slot gets `original` back only if it still holds `written`, then `applied` is cleared. With x2 or x3 selected, the game's own value is `original` while the slot is applied and still holds `written`; otherwise it is the value the slot holds now (the game or another mod changed it, so it is the new base). The wanted value is that base times 2 or 3, never an already multiplied value, and is written with the same `Apply` rules as LOD Distance. The engine function is called once at the end of the tick only when a slot was really written or restored in that tick, or a refresh is still owed; it is never called on ticks with no change. There is no allocation, log line or string work per tick, and no Tracy messages. On destroy of our device the slots are restored with the same restore as for `Game`, but the engine function is not called there (it flushes the render thread; wrong thread and moment); a refresh is owed and made at the next game tick once installed again. The proven variable and function are kept for the next device. If the option is `Game` from the start, or when turning it back to `Game`, the game's values are never overwritten if someone else changed them in the meantime.

**Verification and cost**

Confirmed by the user in game: no stutters, and the x2/x3 outlines are fine. In game, select x2 or x3 and compare distant objects and plants with `Game`; switch between x2, x3 and back to `Game`. A value changed by the game or another mod while a preset is active becomes the new base and is not multiplied again; returning to `Game` leaves a newer value changed by someone else alone. With nothing failing, `ReShade.log` has no `view_distance` warning; a failed proof logs one warning naming what failed and the reason ending `View Distance unavailable.` and the setting stays hidden. The FPS cost was not measured; x3 is expected to cost more than x2 and `Game`. Switching View Distance can cause one short hitch because the engine function flushes the render thread once when the value changes.

- Code: `src/games/fate-extra/view_distance.hpp` (variable lookup, apply/restore and name comparison shared in `named_variable.hpp`); setting label `View Distance`, key `ViewDistance`, section `Level of Detail`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

### Custom FOV

`custom_fov.hpp` is a picture quality feature, not an optimization. Normal play measured one camera actor, `BP_HXPlayerCameraBase_C`, the only loaded subclass of `/Script/Record/RecPlayerCameraBase`; in the church the live FOV was 55 and its table `DT_CameraParam` has 55 to 70 (horizontal, 16:9). Cutscenes, battles and talks use other camera actors and keep the game's own view. Exception: a story beat turns to the heroine on the play camera, sets `SkipFOVControl`, drives the FOV itself and clears it again; that beat also keeps the game's own view.

`UCameraComponent::GetCameraView` is detoured using `visible_characters`' `CINE_CAMERA_VIEW_PATTERN` call at `+0x26`, `CAMERA_VIEW_CHECKS` and the extra `+0xEFA` `F3 0F 11 47 18` check. The original runs first with unchanged arguments; unless Custom FOV is Off and the ease is finished, the component owner at `+0xA0` is tested with `visible_characters::IsA` against the native class. Only view FOV at `+0x18` is changed, never a game object. `FOVOrigin` (float) and `SkipFOVControl` (bool with mask) offsets are looked up per actor class with `FindProperty` and cached, validating the cached class by index, serial and name; a missing or invalid property warns once and leaves that camera at the game's view.

Target is `Camera FOV * FieldOfView / FOVOrigin` (ratio 1 when `FOVOrigin` is not finite or not positive), clamped to 5..170; a non-finite game FOV leaves the view alone. `cutscene_state.active` or `SkipFOVControl` targets the game view. The weight eases over about 0.35 s using real elapsed time once per game tick (`cutscene_state::state.tick`; all calls in one tick use the same weight) and snaps to its target when the play camera was not evaluated in the previous tick. Turning Custom FOV On or Off uses the same ease; moving Camera FOV changes the target at once. Installing needs `cutscene_state::state.installed`; a failed proof logs one warning ending `Custom FOV unavailable.` and hides the settings. Confirmed in game by the user (2026-12-23).

- Code: `src/games/fate-extra/custom_fov.hpp`; setting labels `Custom FOV` and `Camera FOV`, keys `CustomFOV` and `CameraFOV`, section `Camera`; wiring in `options.hpp` and `addon.cpp` (and the `game_tick.hpp` install condition).

### Raw Mouse Input

`raw_mouse.hpp` is an input feature, not an optimization. MouseX and MouseY map to `IA_Axis_Right_X` and `IA_Axis_Right_Y` through a scalar modifier of `0.07` and an `InputModifierDeadZone` with threshold `0.25` (own modifier objects per mapping). The dead zone value is 16 bytes: three floats and a type byte at `+0xC`; the mouse actions are 1D with the value at `+0`. In 1790 moving frames, 91.2 % of frames were capped at 1 and 1.3 % of movement was lost in the dead zone. `AHXCharacter::Tick` calls `BP_HXCharacter.UpdateCameraRotation`, which multiplies the value by the game's MouseSensitivity setting (including invert) and adds it to controller yaw/pitch input after the controller tick, so the camera uses it on the next tick. In the recording, a one-tick lag fits best (correlation 0.986 below the cap against 0.942 and 0.947; turns without input 1 against 9 and 13). `RecPlayerCameraManager::ProcessViewRotation` calls at `+0x80` the event thunk (RVA `0x1A9E440`) for Blueprint `BP_HXPlayerCameraBase.ModifyDeltaControlRotator`, whose `+0x1E` instruction loads the `ModifyDeltaRotator` FName. Per axis, that event eases toward `YawSpeedMax` / `PitchSpeedMax` times `dt * 60`, and returns 0 while `bEnableInput` is off. Aim mode sets `YawSpeedMax` and `PitchSpeedMax` to slower values; outside aim mode all four speed properties of the camera Blueprint are equal in pairs. Other readers use the same input value: `AdjustCameraDistance` moves the camera arm by it and `IsStickInput` tests it, so the value must stay within -1..1. `/Script/Engine.Default__InputSettings` has `bEnableMouseSmoothing` set true (a bool with mask); it does not reach the camera, because Enhanced Input takes the raw counts, but it is still disabled while the option is On.

`DeadZoneModifyRaw` is detoured using the unique pattern and the checks at `+0x23` and `+0x62`; `RecPlayerCameraManager::ProcessViewRotation` is found by its unique pattern, its event thunk is resolved from the call at `+0x80`, the thunk's `+0x1E` name load is checked against `MakeName(L"ModifyDeltaRotator")`, and the hook is placed on the thunk. Both hooks or neither: any failure logs one `fate-extra raw_mouse: <reason>; Raw Mouse Input unavailable.` warning and hides both settings. On every game tick while On, it clears `bEnableMouseSmoothing` (remembering the original and restoring it when Off or on device destroy, only if the value is still ours; a missing property logs one warning and leaves smoothing unchanged while the rest works), resolves the live player input and mapping layout through `character_movement`, and finds the `InputModifierDeadZone` object of the MouseX mapping with action `IA_Axis_Right_X` and of the MouseY mapping with action `IA_Axis_Right_Y` by FName values made once. Not found leaves the modifier null (the game's own behaviour). Off clears both modifiers and all stored ratios without scanning.

The dead zone hook copies the 16-byte input to the result when its modifier is one of the two and the type byte is not 0, clamps x to -1..1, and stores `full / clamped` (0 when x is 0 or not finite). The event hook calls the original first; per axis, when On, its pending ratio is not 0 and the original output for that axis is not 0, it sets `out = in * pending * gain * aim`, where `gain = 0.03 / 0.07 * MouseSensitivity / 100` (0.03 degrees per count at 100 %, 0.07 is the game's scalar). Aim is `YawSpeedMax / YawSpeed` for yaw and `PitchSpeedMax / PitchSpeed` for pitch of the view target when it is a `/Script/Record.RecPlayerCameraBase`, all four properties are found as floats, finite and positive; otherwise it is 1. The view target comes through `visible_characters::state.view_target_actor(manager)`; without it, aim is 1. The four property offsets are cached per actor class and validated like Custom FOV's class cache. After both axes, `pending = current` and `current = 0`: the one-tick delay is the game's own and is kept. The other axis (roll), gamepad stick movement and keyboard camera keys keep the original result.

Only the camera turn gets the full movement: the shared value stays clamped because `AdjustCameraDistance` would jump if it were uncapped, and the modifiers cannot lift the cap at 1. Applying the movement one tick earlier would skip the game's own checks (blocked input, menus, story).

Settings in section `Camera`: `Raw Mouse Input` (`RawMouseInput`, boolean, default On) and `Mouse Sensitivity` (`MouseSensitivity`, integer 100, 10..400 %, shown only while Raw Mouse Input is on). Confirmed in game by the user (2026-12-23).

- Code: `src/games/fate-extra/raw_mouse.hpp`; setting labels `Raw Mouse Input` and `Mouse Sensitivity`, keys `RawMouseInput` and `MouseSensitivity`, section `Camera`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

### Turbo Battle

`turbo_battle.hpp` is a gameplay feature, not an optimization. `AWorldSettings::GetEffectiveTimeDilation` (`0xFD9F10`) returns `MatineeTimeDilation * TimeDilation * DemoPlayTimeDilation`; `DemoPlayTimeDilation` belongs to replays, is 1.0 in this game and is separate from the game's own slow motion (`TimeDilation`), so it can speed up battles while the battle's own hit stops (`RecordBattleInstance + 0x6DC`) still happen on top. A live test for 60 s at 2.0 measured 2.003 world seconds per real second, real and audio clocks at 1.0, and the value restored to 1.0 afterwards; a full player attack and enemy turn ran through. Sound is CRI Atom: the attack sequence sound code sets volume and pitch from its own curves, not from world speed, so music, voices and sound effects keep their normal speed and pitch; voice lines can be cut off or overlap at higher speed. The game's own in-battle check (`HXGameManager::CheckIsInBattle`, `0x1674530`) is `RecordBattleInstance` set and alive. Every object is reachable by property name: `GameEngine.GameSingleton` (the game manager) -> `RecordBattleInstance` -> outer `Level` -> `OwningWorld` -> `PersistentLevel` -> `WorldSettings` -> `DemoPlayTimeDilation`.

`RecordBattleInstance -> BattleManagerComponent.CurrentBattleStage` (`EBattleStage`, by name) was measured as 4, 5 and 7 `EnemyExtraAction_*`, 8 `PreEnemyAction` and 9 `EnemyAction`; 6 is `PlayerAction` and 0..3 are setup. In the 2x run one enemy turn was stage 7 for 1.8 s, 9 for 2.0 s, then setup 1.4 s before the player; several enemies and extra attacks were not seen. Battle input from the player key state: `Gamepad_Special_Left` (Select) and `Caps Lock` are in none of the loaded input lists, and Select is the only gamepad button without an action in the game's battle input lists; Tab is `IA_Start` and the battle HUD and `RecordBattleManagerComponent::OnInputEvent` (`0x17E5710`) have no case for it (other listeners were not all read). Start (`Gamepad_Special_Right`) and V are `IA_Skip`, which shows the prompt for 3 s and skips attack scenes, so they are not offered as Turbo shortcuts. `APlayerController::IsInputKeyDown` (`0x38907D0`) reads the game's own key state, so it covers every pad the game accepts; after the user pressed Select live, `Gamepad_Special_Left` was in the player's key state table with the newest press time, and `Gamepad_Special_Right`, `Caps Lock`, Tab and V were already in it.

At install, `turbo_battle.hpp` reads `GetEffectiveTimeDilation`'s three offsets at `+4`, `+12` and `+20` from its unique pattern and finds `UPlayerInput::IsPressed` by its prefix pattern with the `+0x25D` and `+0x265` checks. On every game tick before the engine tick it applies the speed and reads the shortcuts (a fresh 24-byte `FKey` with null detail pointers per call). In battle with Turbo Battle On it writes Battle Speed, or Enemy Turn Speed while `CurrentBattleStage` equals one of the five enemy stage enum values read once from `/Script/Record.EBattleStage` (`+0x40` names data, `+0x48` count, 16-byte `EBattleStage::<name>` entries with int64 value, count 0..64 and values 0..255); if `CurrentBattleStage` is missing or an enum value is missing, one warning is logged and Battle Speed is used; a missing or dead `BattleManagerComponent` uses Battle Speed for that tick without a warning. It writes `DemoPlayTimeDilation` only when the current value is 1.0 or the value it last wrote to the same `WorldSettings`, and only when it differs from the wanted speed; if the `WorldSettings` object changed it restores the old one first. Turning Turbo Battle Off, leaving battle and device destroy on the game thread write 1.0 back only if the object is still alive and still holds our value; device destroy on another thread keeps the record for the next game tick. The `DemoPlayTimeDilation` property offset must equal one of the three `GetEffectiveTimeDilation` offsets; otherwise one warning is logged and the feature does nothing from then on. Property offsets are resolved once per class in a fixed cache; the object chain is followed every tick, with no name building or allocation per tick. A missing `GetEffectiveTimeDilation` pattern logs one warning and leaves the feature uninstalled; a missing `IsPressed` pattern or shortcut key names logs one warning and leaves the speeds working with the two shortcut settings hidden. On the press edge of the chosen key (`CapsLock`, `Tab`) or button (`Select`), in battle and with the game in front, the shortcut flips the `TurboBattle` setting itself with `UpdateSetting`, so the overlay shows the real state; the first tick of a battle and a changed choice only record the held state. In Tracy builds `Battle speed %` is plotted while connected, 100 outside a battle. Confirmed in game by the user (2026-12-23): 1x with 3x enemy turns, 3x to the end of a battle, the shortcuts and walking afterwards all worked. Not seen live: a battle with a cutscene in it, or a battle with several enemies or extra attacks.

Settings in section `Battle` (visible while the feature and the game-tick hook are installed; Turbo Key and Turbo Button also need `IsPressed`; all stay visible while Turbo Battle is Off): `Turbo Battle` (`TurboBattle`, boolean, default Off), `Battle Speed` (`BattleSpeed`, integer 4, 1x to 3x in 0.25x steps for index 0..8), `Enemy Turn Speed` (`EnemyTurnSpeed`, integer 4, same), `Turbo Key` (`TurboKey`, Off/Caps Lock/Tab) and `Turbo Button` (`TurboButton`, Off/Select).

- Code: `src/games/fate-extra/turbo_battle.hpp`; setting labels `Turbo Battle`, `Battle Speed`, `Enemy Turn Speed`, `Turbo Key` and `Turbo Button`, keys `TurboBattle`, `BattleSpeed`, `EnemyTurnSpeed`, `TurboKey` and `TurboButton`, section `Battle`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

### Chromatic Aberration

`chromatic_aberration.hpp` is a picture quality feature, not an optimization. It leaves the engine's Unreal console variable `r.SceneColorFringeQuality` alone when On, or writes 0 when Off to remove the color fringes at the edges of the picture. The default option On leaves the game's own setting unchanged. It uses the shared lookup and apply/restore code in `named_variable.hpp`, the same code Engine Settings uses. Confirmed by the user in game: Off removes the fringes and the picture is fine with UE Extended HDR.

`r.SceneColorFringeQuality` is a UE integer console variable. The engine reads it every frame when it finishes the camera's picture settings and sets the fringe strength to 0 when it is 0 or less.

**How it is found and proven**

The variable is found by `named_variable::Scan` with one INTEGER request, with the same registration, pointer and plausibility checks described under Engine Settings. A failed lookup logs one warning `fate-extra chromatic_aberration: r.SceneColorFringeQuality: <reason>; Chromatic Aberration unavailable.`, nothing is written and the setting stays hidden.

**How values are applied and restored**

On every game tick, with the option Off, `Apply` writes 0 to every slot; with On, `Restore` returns an applied slot to the game's original value. No refresh call is needed because the engine reads the variable every frame. On destroy of our device the slots are restored as in LOD Distance. If the option is On from the start, or when turned back to On, the game's value is never overwritten if someone else changed it in the meantime.

**Verification and cost**

Confirmed by the user in game: Off removes the fringes and the picture is fine with UE Extended HDR. In game, turn Chromatic Aberration Off and compare the edges of the picture with On; with Off the fringes disappear and `r.SceneColorFringeQuality` is 0, and with On the game's value returns. With nothing failing, `ReShade.log` has no `chromatic_aberration` warning; a failed proof logs one warning naming the variable and reason ending `Chromatic Aberration unavailable.` and the setting stays hidden. With it Off the engine may use another version of its final color shader, so check HDR with UE Extended. The FPS cost was not measured and is expected to be negligible.

- Code: `src/games/fate-extra/chromatic_aberration.hpp`; setting label `Chromatic Aberration`, key `ChromaticAberration`, section `Post Processing`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

### Film Grain

`film_grain.hpp` is a picture quality feature, not an optimization. The game's last pass before the UI adds a fixed 512x512 noise texture to the picture using scalar `GrainStrenght` in collection `MPC_PPMGlobalParameter`. On leaves the game's own value and call unchanged; Off passes only 0 to the collection setter and remembers the game's requested value, restoring it when turned back On. Confirmed by the user in game: Off removes the noise.

It detours the collection setter using `outline_fade`'s `CollectionSetScalarFn`, `COLLECTION_SET_SCALAR_PATTERN` and `COLLECTION_SET_SCALAR_CHECKS`. Calls with another scalar name pass straight through. For `GrainStrenght`, the hook checks the collection at instance `+0x30` by object name, remembers the instance (pointer, index, serial and object name) and requested value, and calls the original with 0 when Off or the value unchanged when On. On an option change the next game tick calls the original with 0 or the remembered value. On destroy the detour is removed and scan results are kept. A failed proof logs one warning ending `Film Grain unavailable.` and hides the setting; there is no per-call logging.

- Code: `src/games/fate-extra/film_grain.hpp`; setting label `Film Grain`, key `FilmGrain`, section `Post Processing`; wiring in `game_tick.hpp`, `options.hpp` and `addon.cpp`.

## Correct Occlusion Depth

**What the game does**

With Keep Scene Texture Size and Size Scene Textures Early on, the shared scene textures are 2560x2048. The game runs occlusion queries against half resolution depth (`r.DownsampledOcclusionQueries` 1, `r.HZBOcclusion` 0). Pixel shader `0xDC3991AB` (Unreal DownsampleDepth) writes that depth once per frame. In filter mode 1 (farthest depth) it samples at texel borders with offsets of two texels, so rounding picks which texels are read and the rounding depends on the texture size. When it rounds down the screen, the stored depth is nearer than the surface, and the brick ground in the school entrance scene occludes itself in about 35% of frames.

**What we do**

`occlusion/occlusion_depth_0xDC3991AB.ps_5_0.hlsl` replaces that shader through a plain custom shader entry. Modes 0 and 2 are the same as the original. Mode 1 reads the four texels around the border with `GatherRed` and keeps the farthest (smallest) depth. There is no toggle and no `on_replace`; `on_replace` would change shared shader data used by other addons.

**Why it is safe**

`GatherRed` always reads the four texels around the border, so the result no longer depends on rounding. Modes 0 and 2 are unchanged. Occlusion queries still run, and the replacement was tested live with occlusion culling still working.

**Evidence**

Original 41 of 116 samples bad; sampling 1/4 texel down 4 of 18 bad; 1/4 texel up 0 of 18 bad; `GatherRed` of the four texels around the border 0 of 78 bad, with occlusion culling still working.

**Code**

- File: `src/games/fate-extra/occlusion/occlusion_depth_0xDC3991AB.ps_5_0.hlsl`; registration in `src/games/fate-extra/addon.cpp`
- Shader: `0xDC3991AB` (Unreal DownsampleDepth)
- Setting: none

## Tried or checked, and not used

- **Skipping identical bone uploads**: only about 3% of bone uploads are identical, so this idea was dropped. The bone upload hook does not compare old and new bone matrices.
- **Skipping a material update as a whole when only unused parameters changed**: measured 400,930 such updates with 0 changed results in the capture, but 8 changed results were logged before the capture, all in the texture pointer part of the buffer. Skipping the full update was rejected. Only expression evaluation is reused; texture lookup, upload and bookkeeping still run.
- **Keeping enlarged world bounds for same-place object updates (bounds wobble)**: measured in Tracy with margin plots (since removed) for margins 0.05, 0.10 and 0.20. No code change was made; the hook currently requires all four input buffers to be identical.
- **Hair shadow view statistics and other counters**: the hair shadow view statistics and the other check and count toggles, counters and plots were removed, so the current builds no longer measure them. No skipping of hair shadow views was implemented. The implemented feedback buffer change only reuses the hair shadow view's buffer creation, and hidden characters are handled later through the engine's deferred skeleton setting.
- **Heavy measurement hooks**: the material update measurement hook added about 1 ms per frame and was removed. The broad unchanged-work counters cost 1.5 ms per frame and were removed. Later all checkers and counters were removed as well; the Tracy build keeps only zones, messages and the per-frame creation plots.
- **Reusing a bounding sphere cached inside the light element**: not used. The replacement walk still calls the virtual `GetBoundingSphere`, so overridden implementations keep working; caching is done per job in the hook-local cache.
- **Create Battle Characters One By One** (`battle_characters.hpp`): made the "character files are loaded" callback get false from `CreateAtOnce`, so the game itself put each character into `URecBattleLoadManager`'s queue (5 ms budget per tick) instead of creating them all in one tick. Removed: the file, setting and hooks were deleted. Fate42 has pictures of every frame: at 3.3067 and 3.3189 s the battle map is shown from the fallback camera, because the field animation ends in the tick that switches the map and only the start of the battle turns the battle camera on (characters queued 3.2440, start delayed 3.2795, battle camera 3.3072). In fate36, before this change, all four characters and the battle start ran in one tick (3.6516-3.6725). Baseline kept for later: that single tick was 80.5 ms.

## How to verify a change

Build both the Release addon and the Tracy addon. All plots, toggles and messages below exist only in the Tracy build; the Release build always has every optimization on and no plots or toggles. All game improvement toggles are in the `Performance` section, default on, and are hidden when their hooks did not install. When a hook is not installed, our code is present but never called, and the game runs the original functions. Logs report failures only; the shader rule lines under Game updates also appear, and the Tracy build also logs slow loading, early file and texture progress and the early-load limits.

| Optimization | Tracy plots and zones | On screen |
| --- | --- | --- |
| Fast Bone Upload | No dedicated plot or zone; watch upload cost in Tracy | Characters and skeletal meshes animate normally: no exploded or frozen limbs. A/B the toggle. |
| Skip Render Target Wait | No dedicated plot; verify no wait left under `TransitionTargetsWritable` or `TickPoolElements` on captures | No flicker, wrong or missing textures. Test A/B standing near NPCs, running, area change, loading, cutscene, menu, resolution change, quit. |
| Fast Light Interactions | No dedicated plot; Tracy zone time for the light job at `0x25B75B0` | Lights and shadows on characters and objects are correct: no missing or wrong lights. A/B near NPCs, running, area change, loading, cutscene, menu, resolution change, quit. |
| Fast Material Updates | Tracy plots `Material fills`, `Material fills reused`, `Material values evaluated`, `Material values copied` and `Material reuse mismatches` | Expressions, dissolve and fade, lighting on skin and clothes look the same with toggle on and off. A/B through area changes, menu and cutscene; at camera switches `Material fills reused` should rise and `Material reuse mismatches` must stay 0. |
| Parallel Material Updates | Tracy zone `Update materials` with text `<fills> materials, <values> values`, inner zone `Evaluate materials in parallel`; plot `Material values parallel`; running total `Material reuse mismatches` | Material updates with the toggle on and off must produce the same image. Test battle starts, cutscene camera cuts, menus, area changes and quit; `Material reuse mismatches` must stay 0. With the option on, the render thread spends less time in `UpdateDeferredCachedUniformExpressions` and worker threads do the value work; with it off, behaviour matches Fast Material Updates alone. |
| Fast Material Copies | Tracy plots `Material copies`, `Material copies fast` and running total `Material copy mismatches`; zones `Copy material values` and `Check material copy` | Characters, costumes and character changes look the same with toggle on and off; check `Material copy mismatches` stays 0, `Material copies fast` is at least 95% of `Material copies` in the start frame, and `0x370C220` work in the start frame falls from about 25 ms to 10 ms or less with the check excluded. Test cutscene start and end, costume/character change, battle, menu, area change. |
| Fast Buffer Updates | No dedicated plot; watch view update time on the RHI thread in Tracy | Characters are not exploded or frozen (bone data goes through these views). A/B through NPCs, area changes, menu, cutscene. |
| Skip Unchanged Objects | No dedicated plot; watch render-thread object updates in Tracy | No motion blur or ghosting on objects that just stopped; cloth moves correctly; shadows and lights update when objects start moving again. A/B standing near NPCs, running, camera turned away, area change, cutscene, menu. |
| Reuse Feedback Buffer | No dedicated plot; watch feedback buffer creation in Tracy | Textures must not stay blurry or show missing virtual texture pages. Test area changes and cutscenes. |
| Skip Render Thread Stop | No dedicated plot; watch render-thread waiting in Tracy | No crashes, flicker, wrong or missing textures; input should not feel heavier. Test standing near NPCs A/B, running, area change, loading, cutscene, menu, resolution change, quit. |
| Large Upload Pool | No dedicated plot; existing `CreateResource` zones show 4194304 byte buffers; watch for repeated `buffer 67108864 bytes` creations | Characters look the same; bone data passes through these views. Test NPC area, area change, menu, cutscene. At most a few 64 MB block creations per session and none repeated in a cutscene. Remember the pool size change fully applies after a game restart. |
| Skip Hidden Skeletons | No dedicated plot; watch skeleton uploads in Tracy | Characters near and far, quick camera turns toward NPCs that were behind, shadows of characters outside the view, cutscene, area change, quit. Expected from the engine code: when a character is drawn again after skipped updates, its motion vectors can lack the animation part for one frame. |
| Keep Scene Texture Size | Existing `CreateResource` zones and Hitch messages show the result | Portraits appear and disappear several times with the toggle on, then off/on, resolution and upscaler quality change, frame generation, cutscene, area change, menu, quit. Expected: no `CreateResource` burst after the first portrait. The first portrait of a session still stutters once, and so does a later larger size; textures stay large after lowering the render scale or resolution until the option is turned off or the game restarts; turning it off live causes one more resize. |
| Keep Atlas Room | Tracy zone `Update distance field atlas` (only when new meshes are pending); message `Distance field atlas remade: texture <old> -> <new>, contents before AxBxC, after AxBxC, N new meshes, M existing`; existing `CreateResource` zones show the larger texture | Enter a battle, finish it, return to the map, then a second battle with the toggle on and off. Expected with the toggle on: the atlas texture has 64 spare layers (32 MB more video memory), the first battle-end rebuild does not happen or is recorded once with the larger texture, and distance field shadows look the same. Toggle off: atlas creations and arguments pass through unchanged. |
| Size Object List Once | Tracy zone `Size object list` with text `<objects> objects, <instances> instances`; watch the time at `0x2278E70` | Play through a battle to its end and return to the map, with the toggle on and off. Expected with the toggle on: the distance field object list is sized once at the start of the add loop instead of growing in steps; objects, distance field shadows and effects look the same; capacity only grows, contents and count are unchanged. Toggle off: all arguments pass through unchanged. Baseline (fate47, battle end): `0x2278E70` 6.0 ms, 2.7-3.1 ms of it growing the data array. |
| Pool Lighting Textures | No dedicated plot; watch render-thread texture creation in Tracy | Lighting on characters looks the same with the toggle on and off after reloading the area. Test one tutorial pop-up, two battles including the way back to the map, an area change, and quit. Expected: about 64 textures pooled at battle start. Limits: helps only when a map with this lighting loads; portraits and render targets are not affected. |
| Split Object Setup | Tracy zone `Set up objects` with text `<count> objects, <groups> groups` | Objects and characters appear correctly in battles, area changes, cutscenes and menus; no crash; Tracy shows more groups at battle start with the toggle on. A/B the toggle. |
| Spread Battle Loading | Tracy zones `Capture sky` and `Hide map part` with text; Tracy messages `Sky capture delayed` and `Map part delayed` | Battles (camera, characters, lighting, map), return, area changes, loading a save, toggle off and on, capture. Check the zones and messages; fate27: the 73.3 ms frame became 46, 24 and 16 ms. Hiding a map part and a sky light capture can happen up to a few frames later. |
| Add Lighting Part First | Tracy message `Lighting part moved first: <level name>` | Battle starts, area changes and returns to the map: every map part appears, including the big battle map; lighting on both maps and characters looks the same with the toggle on and off; toggle off and on, nested loads, quit. Expected: entry about 3-5 ms less on the main thread and 8-10 ms less on the render thread; the end gain is uncertain and needs the lighting part to be loaded before the big field parts. Risk: the lighting part's actors start before the other parts' actors. |
| Delay Battle Start | Tracy zone `Finish character load` with text `delayed 0/1`; Tracy message `Battle start delayed` | Several battles, watch the last character at the start, toggle off and on, capture. Expected: the last character can exist for one frame before the battle sets it up. Only acts when the game loads the characters through its own job queue; battles that create them directly do not delay. |
| Batch Lighting Updates | Tracy zone `Rebuild lighting` with text `<n> updates batched, <k> objects kept, <r> rebuilt, <x> not drawn, light volumes <before> -> <after>, mixed <0/1>, active <same\|changed>`; Tracy messages `Lighting rebuild merged`, `Lighting rebuild not needed`, `Lighting rebuild skipped` and `Light volumes changed during a frame: <a> -> <b> by <frame end\|object update>` | Battle start and return, lighting and objects of both maps, characters' lighting, toggle off and on, area change, capture. Check one rebuild at the end of the frame, merged requests and dropped rebuilds when nothing changed; check the kept, rebuilt and not drawn counts, light volume values and active same/changed. |
| Rebuild Only Changed Lighting | Tracy zone `Rebuild lighting` with text `<n> updates batched, <k> objects kept, <r> rebuilt, <x> not drawn, light volumes <before> -> <after>, mixed <0/1>, active <same\|changed>`; message `Lighting rebuild not needed`; setting hidden when its patterns are unavailable | Battle start and return with Batch Lighting Updates on: lighting on both maps and on characters looks the same with the toggle on and off; kept objects stay in the scene; check kept, rebuilt and not drawn counts, that no object keeps stale lighting, and that an unchanged pending rebuild is dropped. Toggle off and on. Limits: needs Batch Lighting Updates; any changed light data, light volume state, active lighting level or data rebuilds as before. |
| Remove Hidden Objects Early | Tracy zone `Remove hidden objects early` with text `<n> objects of <m> changed` (`<m>` counts dirty components before the mark and class filters); existing `Update render scene` zone and `Wait for render thread` zone | Battle start and return, area change, cutscene, toggle off and on. Expected with the toggle on: the hidden map objects are removed from the scene right after the map switch instead of in the end-of-tick scene update; the `Remove hidden objects early` zone carries the handled and dirty counts; both maps, characters, lighting, shadows and effects look the same, and nothing stays in the scene or is missing. Limits: handles the static mesh, instanced mesh and hierarchical instanced mesh families on the game's game thread list (`(byte[+0x8B] & 0x30) == 0x20`) in a plain game-thread loop without ParallelFor; the parallel list mark `0x10` is not used; characters, effects and lights stay with the game's end-of-tick pass; during a batched rebuild, components with no scene proxy at `+0x4D8` are skipped when the option is on. The first version matched nothing in fate48 because it checked `0x10`. Baseline (fate46): 3266 objects left the scene at 3.7356 in a 12.79 ms scene update (7.5 ms removal). |
| Spread Memory Cleanup | Tracy messages `Memory cleanup spread` and `Full memory cleanup requested` | Battle end and return, area changes, loading a save, toggle off and on. Expected: the long garbage collection tick after a battle is spread over frames; no crash, missing objects or corrupted objects. No visual change expected. |
| Hold Memory Cleanup In Cutscenes | Tracy messages `Memory cleanup held` and `Memory cleanup hold ended \| <scene end/time/memory/request/option> \| <s> s`; plot `Memory cleanup held`; setting hidden when its patterns are unavailable | Play a cutscene longer than 60 s with the toggle on and off: same picture, no crash; no `Memory cleanup start` with reason `timer` between `Cutscene started` and `Cutscene ended`; the cleanup runs in the first frame after the scene ends; after 180 s or low memory no new hold starts until the next cutscene. |
| Restore Field Objects One By One | Tracy zone `Restore field objects` with text `<removed> done, <left> left` | After a battle, return to the map: field objects appear one per frame in the original order and are fully set up; toggle off and on and compare with the game's 2-per-call queue; no missing or wrong objects. Expected: one object per frame instead of up to two. |
| Create Textures Early | Tracy zone `Create texture early` with text `WxHxD format F, K KB`; Tracy message `Early texture used`; Tracy log lines for the battle set summary and ready fill | One battle to learn, then restart or go back to the map, then a second battle in a capture; battle fog, shadows, reflections; toggle off and on. Limits: the first battle is not helped; about 20 MB more video memory (limit 64 MB); other resolution settings are learned again. |
| Create Light Textures Early | Tracy zone `Create light textures early` with text `WxHxD bricks`; Tracy plot `Hidden maps with light textures` | Battles and area changes: light textures are created while the map waits hidden, about one map per frame; lighting looks the same with the toggle on and off; toggle off and on, quit. Expect the switch frame to no longer create the map's light textures, including the big part's 1280x130x5 found through the lighting part's registry and the 1075x5x5 in another loaded part's registry. Plot counts hidden parts whose light data was found in any searched registry and already has its textures. Limits unknown: video memory for hidden maps never shown; about 2.5 ms render per map part moved to hidden frames; with a lighting scenario level active the early textures may be unused. |
| Limit Texture Loading | Tracy message `Texture loading limit lowered: <old> -> 20 (<game thread or render thread>)`; watch unpacking time in Tracy | The game starts normally with no console command; the game's texture loading still works and textures arrive a little later. Largest unpacking in one frame is near 58 ms. Limits: always on; fixed cap 20, values at or below 20 stay; lowered values are restored at device destroy. |
| Keep Render Textures | Tracy plots `Render texture pool MB` and `Render texture pool limit MB` | Cutscene camera switches with Tracy: after the first switch, no burst of `CreateResource` for the same screen textures, and the pool stays below the raised limit; textures, shadows and reflections look the same; toggle on and off to see the limit restored, and watch it drop back when video memory runs low (below 512 MB free; on again above 1024 MB); test area changes, menu, resolution change, quit. With Test Video Memory 8 GB `Video memory low` stays 0; with 6 GB it becomes 1. Limits: the limit keeps the highest value since the last restore (up to 384 MB more video memory than in use at that peak); no effect when video memory is low, when the limit is already at or above the wanted value, or before the first `TickPoolElements` call. |
| Keep Upload Memory | Existing `CreateResource` zones show 4194304 byte buffers | Same capture as Create Textures Early; toggle off and on. Expected: fewer or no new pages at a battle start once the game has loaded textures before; the first heavy load still creates them. |
| Load Files Early | Tracy zone `Load file early`; Tracy plots `Early files kept`; Tracy log lines for the final counts and memory numbers and for a video memory release | Start, wait on the map for about a minute, trigger several pop-ups and notifications, two battles in a row including using the buttons, return, change area, toggle both off and on, quit; then a second launch because the learned lists help from then on. Check the Tracy log for the final counts and memory numbers, including video memory usage and budget. With Test Video Memory 8 GB nothing is released; with 6 GB the kept packages are released once and `Early files kept` falls to 0. Limits: creating the pop-up, its text layout and scripts remain; more memory. |
| Build Menus Early | Tracy zones `Build menu early` and `Create menu` | Same run: menu buttons appear and work, scripts and player context are right, no crash on menu open/close, area change, toggle off and on, and quit. Limits: first use of a menu never seen is not helped; more memory. |
| Check Reflections First | Tracy zone `Draw reflection` with text `waiting for visibility check` or `original` | Mirrors and floor reflections appear correctly. Turning the camera so a reflection comes into view can show a visible reflection up to two frames late; hidden reflections are not drawn. Test the school hallway spot by turning, battles, area changes, toggle off and on. |
| Keep Screen Textures | Tracy zone `Free screen textures` with text `skipped` or `original` | Walk through the school hallway: textures, lighting and shadows look correct, no crash, and no frame recreates about 40 screen and shadow textures. A/B the toggle, area change, battle, menu, resolution change, quit. Limits: unused textures below the pool limit stay in memory, also after a real map change; the cost of adding the map part itself stays. |
| Skip Hidden Reflection Objects | Tracy zone `Prepare reflection` with text `limited` or `original`, mirror coverage and visible object count | Stand at the toilet mirror, toggle on and off, compare the picture at the mirror's edges and the shadows in it; then a Tracy run. Limits: floors and ceilings unchanged; the first frames of a reflection still create textures and pipelines; a strongly bumpy wall reflection could miss an object near the mirror's edge. |
| Skip Hidden Shadows | No dedicated plot; Tracy zones `DynShadow: 3_26977c0` and `DynShadow: 4_2688020` when Tracy is connected | Shadows on visible objects look correct with the toggle on and off; check off-screen objects no longer set up dynamic shadows and that the game does not crash or lose visible shadows in areas, battles, cutscenes and camera turns. |
| Create Character Shadows When Needed | Tracy zones `Delay character shadow` and `Create character shadow` | Run the hallway to the toilets and watch shadows on characters as they appear; toggle the setting on and off. Expected: shadow textures are created when the character is first needed (unpacked) instead of when the character is switched on. |
| Reuse Overlap Results | Tracy zone `Overlap query` with text `reused n` or `new n` | Play through the busy area and the cutscene camera switch; characters, shadows and cutscene camera targets look the same with the toggle on and off. Expected: `Overlap query` mostly `reused`, no extra or missing characters. Limits: only lists of more than 12 overlaps, only inside one game update. |
| Size Scene Textures Early | Tracy zone `Size scene textures early` with text `WxH -> WxH`; existing `CreateResource` zones show the result | Start a fresh session after one portrait was seen, open a portrait, toggle the setting on and off, change resolution and quit. Expected: no `CreateResource` burst on the first portrait of the second session; textures are created at the remembered size from the start. Limits: needs one portrait at that resolution first (learned once, then remembered across sessions); keeps the textures large from the start. |
| Correct Occlusion Depth | No plot or zone; shader replacement | Ground and objects stay visible in the school entrance scene with Keep Scene Texture Size and Size Scene Textures Early both on. |
| Build Only Last Text | Tracy zones `Text build` with text `dropped <n> chars <num> text=<first 40 characters>` and `Text box call` | Play through dialogue with novel messages, multi-line and single-line text, typing, next icons, auto mode, skipping dialogue, closing the window, toggle on and off, quit. Expected: the same final text and icon on screen, with fewer rebuilds inside one game tick and no missing or stale text. |
| Update Visible Characters First | Tracy zone `Update characters at cut` with text for at-once, delayed and drawn counts and view reason; zone `Update delayed characters`; plots `Characters waiting for update`, `Delayed characters drawn early` and `Characters updated twice at cut` | Cutscene camera switches: `Delayed characters drawn early` stays 0 and nothing wrong was seen. Toggle on and off; test cutscenes, battles, area changes, menus, quit. |
| Reuse Subtitle Letters | Tracy zone `Settle letters` with `kept`, `reused` and `rebuilt` counts; plots `Letters kept` and `Letter differences` | Subtitles, message windows and menus: `Letter differences` stays 0 and nothing wrong was seen. Toggle on and off; test typing, next icons, menus and closing a window. |
| Skip Unchanged Animation Values | Tracy zone `Apply animation values`; plots `Animation values checked`, `Animation values written`, `Animation meshes handled`, `Animation meshes left to the game`, `Animation longest value list`, `Animation most curves` and running total `Animation value differences` | Faces, mouths, eyes and glowing parts move the same in cutscenes, the field and battles with the toggle on and off. Check `Animation value differences` stays 0, `Animation values written` is far below `checked`, `Animation meshes left to the game` is near 0 after the first frames, and `0x3507350` falls from about 0.99 ms to about 0.5 ms per frame (0.65 or less counts as success; record the measured number if the plots show short lists and few curves). |
| Split Subtitle Work | Tracy zone `Text build` with phase `before layout`, `after layout` or `after cut`; zone `Text box call`; plots `Subtitle lines split`, `Subtitle lines held at cut`, `Subtitle lines not split`, `Subtitle lines gone` and `Subtitle split errors`; message `Subtitle line not split \| rows <n> \| typing <n> \| advance <n> \| wait <.3f> \| input tick <0/1>` | Watch the same cutscene with the toggle on and off, skip lines quickly, open the menu during a line, change the area: every line appears complete, with its fade, no empty box or flash, no line missing; message windows look as before. Check every subtitle line is counted as split or held, `Subtitle split errors` stays 0, `Text build` lies after the layout with phase `after layout`, and there is no `Text build` in a cut frame; if `Subtitle lines split` stays 0, read the `Subtitle line not split` message for the row count, typing, advance, wait value and input tick. |
| Slow Event Scripts In Cutscenes | Tracy plots `Event scripts skipped` and `Event scripts run` every 60 ticks in a cutscene and once 0 after it; setting hidden when its pattern or target checks fail | Watch the same cutscene, field and battles with the toggle on and off: look-at and event animations look the same; `Event scripts skipped` and `Event scripts run` show about 7 skipped per run for the two classes in a cutscene, and all run after it. |
| Material rebuilds and file requests | Tracy zones `Rebuild character materials`, `Gather character materials`, `Request files` and `Wait for files` with the text above | In game: the start frame of a cutscene shows about 40 `Rebuild character materials` zones with character names; the cutscene wait shows the requested file paths. No game behaviour change expected. |
| Local descriptor tracking | No dedicated plot; watch translation-worker lock time and RHI waits in Tracy | Image with DLSS and FSR upscaling, frame generation, resolution change, area change, menu, quit. No visual change expected. |
| Per-thread descriptor heap cache | No dedicated plot; watch translation-worker time in Tracy | Same image with all upscaling modes; no visual change expected. |
| Keep buffer views out of resource view tracking | No dedicated plot; watch RHI thread time in Tracy | Same image with DLSS/FSR upscaling and frame generation; no visual change expected. |
| No Streamline frame generation work while off | No dedicated plot; verify no DLSS-G plugin threads with Frame Generation off | No DLSS-G/Reflex/PCL work with Frame Generation off. With Frame Generation off, DLSS upscaling works. FSR frame generation and DLSS frame generation after restart look the same as before. Switching Frame Generation live shows `Needs Game Restart.`. Test game exit. |
| No vertex and index buffer tracking | No dedicated plot; watch translation-worker lock time in Tracy | TAAU, FSR and DLSS upscaling images, frame generation, resolution change, area change, menu, quit all look the same as before. |
