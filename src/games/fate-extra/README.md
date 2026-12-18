# Fate/EXTRA Record: DLSS and FSR

This addon replaces Unreal's temporal upsampling with FSR or DLSS and adds FSR or DLSS frame generation. HDR is not part of this addon; use `renodx-ue-extended` for HDR. Currently targets the demo (Steam app 4379410).

## Engine.ini

Edit `%LOCALAPPDATA%\typemoon\Fate EXTRA Record Demo\Saved\Config\WindowsNoEditor\Engine.ini`:

```ini
[SystemSettings]
r.TemporalAA.Upsampling=1
r.ScreenPercentage=67
```

`r.ScreenPercentage` sets the render resolution; `r.TemporalAA.Upsampling=1` is required for every upscaler option. Select TAA in the game's graphics options, because the addon replaces its upsampling pass.

## Runtime files

FSR needs `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` from AMD FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) next to `Record-Win64-Shipping.exe`.

FSR frame generation needs `amd_fidelityfx_framegeneration_dx12.dll` from AMD FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) next to `Record-Win64-Shipping.exe`. A Frame Generation change that needs a restart shows `Needs Game Restart.` in the overlay until the game is restarted.

DLSS needs the Streamline 2.14.16 production DLLs `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll` and `nvngx_dlss.dll` next to `Record-Win64-Shipping.exe`.

DLSS frame generation needs the Streamline 2.14.16 production DLLs `sl.dlss_g.dll`, `nvngx_dlssg.dll`, `sl.reflex.dll` and `sl.pcl.dll` from the Streamline SDK `bin/x64` folder next to `Record-Win64-Shipping.exe`.

DLSS frame generation needs an RTX 40/50 GPU; Reflex is turned on with it.

## Anti-ghosting

With FSR or DLSS, `Anti-Ghosting: Marked Pixels` (default On) reduces history on pixels the game marks as responsive, `Anti-Ghosting: Lost Motion` (default On) drops history where movement data disappears, `Anti-Ghosting: Moving Objects` (default On) limits moving pixels to colours present in the current frame, `Anti-Ghosting Strength` (default 90) sets the strength of the masks and the limit, `Anti-Ghosting Stability` (default 80) keeps colours from previous frames allowed for a few frames, with higher values steadier on thin lines and lower values reducing ghosting, and `Show Anti-Ghosting Mask` (default Off) overlays marked pixels in red, lost motion in green and pixels with movement data in blue.

## Manual verification

Build with `cmake --build --preset ninja-x64-release --target fate-extra` after `vcvars64` and `cmake --preset ninja-x64`, and confirm `renodx-fate-extra.addon64` is produced. Link it into `Record\Binaries\Win64` next to `renodx-ue-extended.addon64` and launch the game. Confirm `ReShade.log` lists both add-ons and the overlay shows the ten settings in Upscaling and Frame Generation, plus Setup, Required Files (collapsed by default) and About, with DLSS Preset visible only when Upscaler is DLSS, the anti-ghosting settings visible only when Upscaler is FSR or DLSS, and Frame Multiplier hidden. Selecting a different Frame Generation mode than at startup shows the red `Needs Game Restart.` line; switching to Off or back to the startup mode hides it.

With Upscaler = FSR, the image is upscaled with the HUD and post-processing intact.

With an RTX GPU and the Streamline DLLs present, DLSS is available; without them the Upscaler list has no DLSS entry.

When nothing fails, `ReShade.log` has no fate-extra lines.
