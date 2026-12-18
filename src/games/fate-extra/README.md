# Fate/EXTRA Record: DLSS and FSR

This addon replaces Unreal's temporal upsampling with FSR or DLSS and adds FSR or DLSS frame generation. HDR is not part of this addon; use `renodx-ue-extended` for HDR. Currently targets the demo (Steam app 4379410).

## Engine.ini

Edit `%LOCALAPPDATA%\typemoon\Fate EXTRA Record Demo\Saved\Config\WindowsNoEditor\Engine.ini`:

```ini
[SystemSettings]
r.TemporalAA.Upsampling=1
r.ScreenPercentage=67
```

`r.ScreenPercentage` sets the render resolution; `r.TemporalAA.Upsampling=1` is required for every upscaler option.

## Runtime files

FSR needs `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` from AMD FidelityFX SDK v2.4.0 (`Kits/FidelityFX/signedbin`) next to `Record-Win64-Shipping.exe`.

## Manual verification

Build with `cmake --build --preset clang-x64-debug --target fate-extra` and confirm `renodx-fate-extra.addon64` is produced. Link it into `Record\Binaries\Win64` next to `renodx-ue-extended.addon64` and launch the game. Confirm `ReShade.log` lists both add-ons and the overlay shows the four settings, with DLSS Preset visible only when Upscaler is DLSS and Frame Multiplier hidden.

With Upscaler = FSR, `ReShade.log` shows `fate-extra FSR: provider ...` (FSR 4 on supported AMD GPUs, FSR 3.1 elsewhere) and the image is upscaled with the HUD and post-processing intact.
