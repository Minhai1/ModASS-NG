# MeGUI / AviSynth+ integration

ModASS-NG is exposed as a native AviSynth+ filter so MeGUI can burn supported
ASS and VSFilterMod effects directly into encoded frames.

## Install into a portable MeGUI folder

From the release archive, run:

```powershell
.\install-megui.ps1 -MeGUIPath 'C:\path\to\MeGUI'
```

The script reads the PE architecture of `MeGUI.exe`, selects the matching x86
or x64 `ModASSAvisynth.dll`, installs it in `tools\avisynth_plugin`, and writes
`ModASS-NG-load.avsi` containing the correct absolute `LoadPlugin` call.
Override detection with `-Architecture x86` or
`-Architecture x64` if a launcher executable does not match its worker process.
The installer prints the `Import(...)` line to place at the start of the MeGUI
AVS script.

To remove it:

```powershell
.\uninstall-megui.ps1 -MeGUIPath 'C:\path\to\MeGUI'
```

## Add it to an encode script

Use an explicit `LoadPlugin` line, or import the generated helper. This avoids
depending on version-specific AviSynth autoload registry settings. Start from
`modass-megui-template.avs` and replace its three placeholder paths.

```avs
Import("C:\path\to\MeGUI\ModASS-NG-load.avsi")
```

```avs
LoadPlugin("C:\path\to\ModASSAvisynth.dll")
video = LWLibavVideoSource("C:\video\input.mkv")
return video.ModASS("C:\video\input.ass", backend="auto", matrix="bt709")
```

`backend` accepts `auto`, `cpu`, `gpu`, or `d3d11`. `matrix` accepts `bt709`
or `bt601`. Place `ModASS` after resize/crop operations when the ASS script was
authored for the final encode dimensions.

Supported input formats are RGB32 and planar 8-bit YUV 4:2:0, 4:2:2, and
4:4:4. Convert higher bit-depth clips before calling `ModASS`, for example with
`ConvertBits(8)` in AviSynth+.

The release smoke tests load the x86 plug-in through 32-bit AviSynth+ and the
x64 plug-in through 64-bit AviSynth+, request an actual YV12 frame, and verify
that subtitle pixels were composited. A real AVS-to-H.264 test is also used for
release validation.
