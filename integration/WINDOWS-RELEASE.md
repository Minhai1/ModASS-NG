# ModASS-NG 0.7.6 Windows integration package

This archive contains self-contained Windows binaries for MPC-HC playback and
MeGUI/AviSynth+ hard-subtitle encoding. The C/C++ runtime must be available on
the system; FreeType, HarfBuzz, FriBidi, and their compression dependencies are
linked into the distributed DLLs.

## MPC-HC x64

Use the separate `MPC-HC-ModASS-NG-0.7.6-x64-Full` archive for playback. It
contains the patched full player plus LAV Splitter/Video/Audio and MPC Video
Renderer; the earlier Lite archive cannot open formats such as HEVC Main10 MKV.

1. Run `START-MPC-HC-ModASS-NG.cmd`.
2. Apply `MPC-HC\mpc-hc-modass-ng.patch` to the official MPC-HC `develop`
   source and build x64, or use a player build that already contains this patch.
3. In MPC-HC select `Options > Playback > Output > Subtitle Renderer >
   ModASS-NG`.
4. Put `video.ass` next to `video.mkv`; the base filenames must match.

Run `unregister-portable.ps1` before permanently moving or deleting the DLL.

## MeGUI / AviSynth+

Run:

```powershell
.\MeGUI\install-megui.ps1 -MeGUIPath 'C:\path\to\MeGUI'
```

The installer detects whether `MeGUI.exe` is x86 or x64, copies the matching
plug-in, and creates an AviSynth+ import helper. Add the printed `Import(...)`
line to the start of the MeGUI AVS script. You can also load
`MeGUI\x86\ModASSAvisynth.dll` or
`MeGUI\x64\ModASSAvisynth.dll` explicitly from an AVS script. See
`MeGUI\README.md` and `MeGUI\modass-megui-template.avs`.

The x86 and x64 plug-ins have been loaded by their matching AviSynth+ 3.7.5
runtimes. Release validation includes real frame requests and an AVS-to-H.264
encode.
