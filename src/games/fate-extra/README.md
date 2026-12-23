# Fate/EXTRA Record: DLSS and FSR

This addon replaces Unreal's temporal upsampling with FSR or DLSS and adds FSR or DLSS frame generation. HDR is not part of this addon; use `renodx-ue-extended` for HDR. Currently targets the demo (Steam app 4379410).

## Setup

Select TAA in the game's graphics options, because the addon replaces its upsampling pass. Choose the render scale with **Internal Resolution** in the overlay; no Engine.ini edit is needed. If a game update breaks the automatic setup, the **Setup** section shows the manual Engine.ini steps instead.

## Runtime files

FSR needs `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` from AMD FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) next to `Record-Win64-Shipping.exe`.

FSR frame generation needs `amd_fidelityfx_framegeneration_dx12.dll` from AMD FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) next to `Record-Win64-Shipping.exe`. A Frame Generation change that needs a restart shows `Needs Game Restart.` in the overlay until the game is restarted.

DLSS needs the Streamline 2.14.16 production DLLs `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll` and `nvngx_dlss.dll` next to `Record-Win64-Shipping.exe`.

DLSS frame generation needs the Streamline 2.14.16 production DLLs `sl.dlss_g.dll`, `nvngx_dlssg.dll`, `sl.reflex.dll` and `sl.pcl.dll` from the Streamline SDK `bin/x64` folder next to `Record-Win64-Shipping.exe`.

DLSS frame generation needs an RTX 40/50 GPU; Reflex is turned on with it.

## Anti-ghosting

Anti-ghosting is built in and always on with FSR and DLSS, with no settings.

## Manual verification

Build with `cmake --build --preset ninja-x64-release --target fate-extra` after `vcvars64` and `cmake --preset ninja-x64`, and confirm `renodx-fate-extra.addon64` is produced. Link it into `Record\Binaries\Win64` next to `renodx-ue-extended.addon64` and launch the game. Confirm `ReShade.log` lists both add-ons and the overlay shows the five settings in Upscaling and Frame Generation, Smooth Portraits and Fade Character Outlines in the Characters section, LOD Distance and View Distance in the Level of Detail section (LOD Distance hidden until both of its variables are proved and the game-tick hook is installed, View Distance hidden until its variable and function are proved and the game-tick hook is installed), Custom FOV and Camera FOV in the Camera section (hidden until Custom FOV is proved and the game-tick hook is installed; Camera FOV shown only while Custom FOV is on), Chromatic Aberration and Film Grain in the Post Processing section (hidden until each feature is proved and the game-tick hook is installed), Smooth Character Movement, Walk Key, Left Stick Dead Zone and Right Stick Dead Zone in the Movement section (hidden until `game_objects` and the game-tick hook are installed), plus Setup, Required Files (collapsed by default) and About, with Internal Resolution visible, DLSS Preset visible only when Upscaler is DLSS and Frame Multiplier hidden. Selecting a different Frame Generation mode than at startup shows the red `Needs Game Restart.` line; switching to Off or back to the startup mode hides it.

Movement manual verification: with Smooth Character Movement On, test both the female and male main characters: push the stick lightly to walk and further to run, check smooth speed changes, run start/stop, single U-turns, jumps and landing speed; from standing, a full push of the stick or a W press first plays the walk start (about 0.3 s), then goes over to the run on the matching foot and speeds up smoothly, near full speed after about 0.7 s. With Left Alt held (or the chosen Walk Key) a full push of the stick or a W press walks as a light push and releasing it runs again; Off disables the key. Release a full run at different steps: it slows down first and never brakes hard; both characters. With the male character, hold the stick about halfway: the arms swing calmly. With the prologue character, check the run start, stops and U-turns, and that a light push still runs. In a scene where the story only allows walking, a full push still walks. With Smooth Character Movement Off, movement matches the original game and all movement values show the originals. Left and Right Stick Dead Zone work independently: 0 / 10 / 25 % read 0 / 0.10 / 0.25 on live left-stick and right-stick modifiers after keyboard/controller switches; 25 % restores that stick's 0.25 and leaves the other stick alone. With nothing failing, `ReShade.log` has no `character_movement` warning.

LOD Distance manual verification: with Game selected, both game settings stay at whatever the game, ini or another mod set; with High, Very High or Epic selected, distant static meshes (`r.StaticMeshLODDistanceScale` lower) and foliage (`foliage.LODDistanceScale` higher) stay detailed further away, with Epic keeping the most detail. Switch between presets and back to Game; a value changed by the game or another mod while a preset is active is not overwritten on returning to Game, and a failed proof logs one `fate-extra lod_distance:` warning naming the variable and reason ending `LOD Distance unavailable.` and hides the setting.

View Distance manual verification: with Game selected, `r.ViewDistanceScale` stays at whatever the game, ini or another mod set; with x2 or x3 selected, distant objects and plants are drawn further away, and switching between x2, x3 and back to Game never multiplies an already multiplied value; a value changed by the game or another mod while a preset is active becomes the new base, and a failed proof logs one `fate-extra view_distance:` warning naming what failed and reason ending `View Distance unavailable.` and hides the setting. Switching View Distance can hitch once, and the FPS cost was not measured. Outlines must not flash in an old pose when characters come closer than 20 m or step out from behind walls.

Custom FOV manual verification: in normal play, Custom FOV On shows Camera FOV (40 to 110) at once as the slider moves and Off returns to the game's own view; cutscenes, talks, battles and photo mode keep the game's own view, and going in and out has no jump. The heroine story beat on the play camera keeps the game's own view too. Installing needs `cutscene_state`; a failed proof logs one `fate-extra custom_fov:` warning ending `Custom FOV unavailable.` and hides both settings. Not tested in game yet.

Chromatic Aberration manual verification: with On, `r.SceneColorFringeQuality` and the color fringes at the edges of the picture match the game's own setting; with Off, `r.SceneColorFringeQuality` is 0 and the fringes are gone; turning it back on restores the game's value, and a failed proof logs one `fate-extra chromatic_aberration:` warning naming the variable and reason ending `Chromatic Aberration unavailable.` and hides the setting. With Chromatic Aberration Off the engine may use another version of its final color shader, so check the picture with UE Extended HDR.

Film Grain manual verification: with On, the game's static noise over the picture matches the game's own setting; with Off, the noise is gone; turning it back on restores the game's value, and a failed proof logs one `fate-extra film_grain:` warning ending `Film Grain unavailable.` and hides the setting. Confirmed by the user in game: Off removes the noise.

Engine Settings manual verification: in the Tracy build the `Performance` section lists Loading Settings, Texture Streaming Settings, Memory Cleanup Settings, Shader Precompile Settings, File Reading Settings, CPU And GPU Settings, Motion Blur Settings, Sky Settings and Scene Color Settings (hidden until `engine_settings` and the game-tick hook are installed). Turning one group off restores only its engine variables to the values the game had set and turning it on writes its values again, including after the game applies its quality settings; with all groups accepted, `ReShade.log` has no `engine_settings` warning, and a failed lookup logs one `fate-extra engine_settings: <N> of 48 settings left unchanged: <name> (<reason>), ...` line while the other settings still apply. In Release there are no group toggles and all values apply from the start; the values come from Ultra+ and the effect of each value alone was not measured.

With Upscaler = FSR, the image is upscaled with the HUD and post-processing intact.

With an RTX GPU and the Streamline DLLs present, DLSS is available; without them the Upscaler list has no DLSS entry.

When nothing fails, `ReShade.log` has no fate-extra lines, except that `destroy_device` logs which of upscaling, frame generation and depth were never seen (ending `(normal if no scene was loaded)`), the shader rules log lines starting `fate-extra shader rules:` when a shader changed or is close to one of ours, and the outline fade logs one line starting `fate-extra outline_fade:` the first time the fade is used in the process.
