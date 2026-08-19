# ModASS-NG

ModASS-NG is an experimental modern ASS subtitle renderer that treats
VSFilterMod effects as first-class materials instead of silently discarding
their tags.

The current `0.7.6` milestone adds native MPC-HC playback and AviSynth+/MeGUI
encoding integration. It
includes:

- complete section scanning for Script Info, V4+ Styles, and Events;
- UTF-8 BOM-safe Script Info parsing, including PlayRes and WrapStyle;
- style inheritance for fonts, colors, scaling, spacing, borders, shadows,
  alignment, and margins;
- named `\rStyleName` resets and string-valued `\fnFont Name` overrides;
- VSFilter-compatible `WrapStyle`/`\q` word wrapping and `\N`/`\n` semantics;
- UTF-8 text runs and immutable style snapshots;
- standard `\1c`-`\4c`, `\fad`, `\fsp`, `\blur`, `\bord`, and `\shad` tags;
- VSFilterMod `\1vc`-`\4vc` and `\1va`-`\4va` quad-gradient materials;
- sequential `\t(...,\fsp...)` evaluation;
- FreeType glyph coverage masks, HarfBuzz shaping, and FriBidi base direction;
- VSFilterMod-compatible ASS font-size normalization with per-font GDI
  text-cell-to-FreeType-EM metric conversion;
- Windows GDI-compatible run advances, ascent/descent baselines, and
  margin-aware centered alignment while retaining HarfBuzz/FreeType output;
- installed-font coverage detection with CJK fallback;
- CPU outline, blur, shadow, quad-gradient composition, and PPM output;
- FreeType Stroker outline masks and separable Gaussian blur;
- `\pos`, timed `\move`, rectangular `\clip` and `\iclip`;
- active-event selection and stable ASS Layer ordering at a global timestamp;
- VSFilter-compatible collision placement for simultaneous unpositioned events;
- timed `\k`, `\K`, `\kf`, and `\ko` karaoke highlighting on CPU and D3D11;
- alpha-correct multi-event source-over composition;
- `\frz`/`\fr` rotation around an explicit `\org` or the alignment anchor;
- vector `\clip`/`\iclip` paths with lines and cubic Bézier flattening;
- bilinear coverage-mask rotation;
- thread-local font resolution, HarfBuzz shaping, and static raster caches;
- cache hit/miss statistics and a sequence benchmark command;
- a backend-independent stream of Fill, Outline, and Shadow composite commands;
- a D3D11 compute-shader compositor with hardware-device and WARP fallback;
- R8 coverage/clip textures, quad-gradient sampling, clipping, fades, and
  straight-alpha source-over blending on the GPU;
- bounded GPU mask texture caching for static subtitle geometry;
- CPU/GPU pixel-difference regressions and explicit backend diagnostics;
- a 64-bit COM/DirectShow subtitle provider using the `ISubRenderProvider` ABI;
- per-user filter registration, an independent COM probe, and a simulated
  MPC-HC end-to-end provider/consumer contract test;
- premultiplied BGRA frame delivery at the video renderer's requested size;
- same-basename `.ass` sidecar discovery for the first playable integration;
- an MPC-HC `develop` patch adding a distinct `ModASS-NG` renderer option;
- an AviSynth+ filter for MeGUI in both x86 and x64 builds;
- direct RGB32 and planar 8-bit YUV 4:2:0/4:2:2/4:4:4 composition with
  selectable BT.601/BT.709 matrices;
- material-only previews and end-to-end regression tests.

The CPU compositor is a semantic reference backend. FreeType outline masks and
Gaussian blur are closer to the intended geometry than the earlier morphology
prototype, but the blur kernel is not yet pixel-identical to VSFilterMod.

## Build

```powershell
$env:VCPKG_ROOT = 'C:\path\to\vcpkg'
$toolchain = "$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake"
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE=$toolchain
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

## MPC-HC prototype

Build and register the x64 provider for the current Windows user:

```powershell
.\integration\mpc-hc\register-filter.ps1 -Configuration Release
```

Stock MPC-HC hard-codes its subtitle renderer choices, so the bundled
`integration/mpc-hc/mpc-hc-modass-ng.patch` must be applied to the MPC-HC
`develop` source before building the player. Detailed instructions and an
unregister script are in `integration/mpc-hc/README.md`.

The current playable path automatically pairs `video.mkv` with `video.ass`.
Embedded subtitle pins, arbitrary manual track selection, property pages, and
secondary subtitles are the next integration milestone.

## MeGUI / AviSynth+ encoding

Use the plug-in with the same architecture as the MeGUI/AviSynth process. The
release archive contains separate `MeGUI\x86` and `MeGUI\x64` DLLs and an
installer that detects `MeGUI.exe` automatically:

```powershell
.\MeGUI\install-megui.ps1 -MeGUIPath 'C:\path\to\MeGUI'
```

Alternatively load the DLL explicitly in an AviSynth script:

```avs
LoadPlugin("C:\path\to\ModASSAvisynth.dll")
video = LWLibavVideoSource("C:\video\input.mkv")
return video.ModASS("C:\video\input.ass", backend="auto", matrix="bt709")
```

Use `matrix="bt601"` for SD sources that use a Rec.601 matrix. The plug-in
bakes the rendered subtitle into every frame, so it can be placed after source,
resize, and colorspace filters in a MeGUI video encode script. See
`integration/megui/README.md` for packaging and validation details.

Inspect the bundled sample at the midpoint of its second spacing transform:

```powershell
./build/Release/modass-inspect.exe inspect samples/vsfiltermod-gradient.ass 5150
./build/Release/modass-inspect.exe preview samples/vsfiltermod-gradient.ass out/material.ppm 5150
./build/Release/modass-inspect.exe render samples/vsfiltermod-gradient.ass out/text.ppm 5150
./build/Release/modass-inspect.exe frame samples/timeline-positioning.ass out/frame.ppm 2500
./build/Release/modass-inspect.exe frame samples/rotation-vector-clip.ass out/transform.ppm 2500
./build/Release/modass-inspect.exe gpu-frame samples/timeline-positioning.ass out/frame-gpu.ppm 2500
./build/Release/modass-inspect.exe benchmark samples/timeline-positioning.ass 30 cpu
./build/Release/modass-inspect.exe benchmark samples/timeline-positioning.ass 30 gpu
```

The optional final argument to `render` is an explicit `.ttf`, `.otf`, or
`.ttc` font path. Without it, ModASS-NG checks the requested style font for
glyph coverage and then searches platform fallback fonts.

## Architecture direction

The stable boundary is `TextRun geometry + per-layer Material`, converted to
backend-independent composite commands. The next milestones add:

1. MPC-HC ASS/SSA input pins and embedded/manual subtitle track selection;
2. a GPU-resident whole-frame command submission path and glyph-mask atlas;
3. mixed-direction FriBidi run segmentation, line breaking, and font fallback
   inside a single shaped run;
4. exact VSFilter-compatible blur kernels and karaoke masks;
5. perspective transforms plus image and specialized blend materials;
6. VSFilterMod spline movement, distortion, jitter, and image tags;
7. libass and VSFilterMod screenshot differential test corpora.

Vector clips currently support `m`, `n`, `l`, and cubic `b` commands. `s` and
`p` are accepted as straight point sequences; exact B-spline semantics remain
on the compatibility roadmap. Raster cache entries are limited and only used
for geometry-static events, so `\move` does not fill the cache with per-frame
surfaces.

Rare extension effects will select a specialized render path per event. Normal
ASS dialogue remains on the standard cached path.

`gpu-frame` currently uses the GPU for each event's material composition, then
reads the event surface back for the existing CPU layer merge. It therefore
reports `d3d11-hybrid-frame`. This is a correctness-first bridge to the planned
single-submit, GPU-resident frame compositor; it is not expected to outperform
the CPU reference on short scenes yet.
