# Changelog

## 0.7.6

- Added Windows GDI-compatible text-run measurement while retaining HarfBuzz
  shaping and FreeType rasterization. Styled and karaoke-split CJK/Latin runs
  now use the same advance-width model as VSFilterMod.
- Used GDI ascent and descent for line baselines, preserving the font's text
  cell leading instead of placing top-aligned glyph ink against the frame edge.
- Centered unpositioned subtitles inside the authored left/right margin area,
  matching VSFilterMod and libass when the margins are asymmetric.
- Based same-layer collision separation on the ASS/GDI text-cell height rather
  than the smaller visible alpha bounds, matching bilingual karaoke baselines.
- Tightened the target-frame comparison: Japanese is now 533x47 pixels versus
  VSFilterMod's 538x44, and romanized text is 687x41 versus 694x39. Horizontal
  placement differs by at most four pixels and the second baseline by three.
- Added regressions for asymmetric-margin center alignment, GDI-height collision
  spacing, and font/style-sensitive shape-cache entries.
- Kept the D3D11 compute path at 14.93 ms/frame over the 240-frame 1280x720
  target sequence after the added compatibility measurement.

## 0.7.5

- Normalized ASS font sizes to the VSFilterMod/libass-compatible FreeType
  scale instead of treating script font sizes as raw FreeType EM pixels.
- Converted each resolved font's GDI text-cell height to its actual FreeType
  EM size, preventing fonts with unusually large ascent/descent metrics from
  appearing larger than other families at the same ASS size.
- Applied identical pixel metrics during HarfBuzz shaping and FreeType
  rasterization so measured alignment, wrapping, and rendered glyphs agree.
- Added real-frame comparison against the installed VSFilterMod renderer. On
  the target karaoke frame, the romanized line is now 689 pixels wide versus
  694 pixels in VSFilterMod, down from 919 pixels before this correction.
- Retained the wrap-mode regression under the corrected compatibility scale.
- Replaced the legacy packaged D3D compiler runtime that forced the renderer
  onto its CPU fallback. The packaged target sequence now uses the D3D11
  compute backend at 16.65 ms/frame for the 120-frame 1280x720 benchmark.

## 0.7.4

- Fixed UTF-8 BOM handling at the start of ASS files. Script Info values such
  as `PlayResX`, `PlayResY`, and `WrapStyle` are no longer skipped, preventing
  the target 1920x1080 script from being laid out as the 384x288 fallback.
- Added document `WrapStyle` parsing and per-event `\q0`-`\q3` overrides.
- Distinguished forced `\N` breaks from lowercase `\n`, which is a space for
  smart/end-of-line modes and a forced break only for no-wrap mode.
- Added VSFilter-style word wrapping within the authored left/right margins,
  including balanced mode and the lower-line-wider mode.
- Kept layout measurement fragments merged into their original style and
  karaoke raster runs to avoid increasing full-frame mask work.
- Added active-event inspection diagnostics and regressions for BOM-prefixed
  files, wrap modes, soft breaks, and centered multi-line layout.

## 0.7.3

- Added `\k`, `\K`, `\kf`, and `\ko` karaoke timing with secondary-to-primary
  color transitions and left-to-right sweep highlighting.
- Implemented equivalent CPU and D3D11 karaoke clipping while retaining the
  cached glyph and raster masks.
- Excluded time-varying karaoke frames from the stable scene bitmap cache so
  MPC-HC receives progressing highlights instead of a frozen first frame.
- Extended same-layer collision placement to dynamic whole-frame rendering,
  keeping simultaneous Japanese and romanized karaoke events on separate
  baselines throughout the animation.

## 0.7.2

- Resolved installed fonts through HKCU/HKLM registration, per-user font
  storage, real family/style/PostScript names, and TTC face indices.
- Added a `font-audit` diagnostic command and skipped invalid Windows Fonts
  shell placeholders safely.
- Added stable scene/bitmap-ID caching, bounded Full-HD subtitle surfaces for
  4K playback, shared raster caches, and look-ahead rendering for the next
  subtitle event.
- Cached fully opaque event images so fade transitions only recomposite the
  subtitle bounding boxes instead of reshaping and blurring glyphs.
- Moved geometry animations to a non-blocking 30 fps worker path at a bounded
  720p subtitle surface, keeping the 4K video presentation thread responsive.
- Reduced animated spacing work by reusing HarfBuzz shaping and restricting
  blur, shadow, and CPU blend loops to actual subtitle regions.
- Fixed ASS string-tag parsing for named `\\rStyleName` resets and `\\fnFont`
  overrides, including restoration of the target style's alignment and margins.
- Added VSFilter-style collision placement for simultaneous unpositioned events
  on the same layer, preventing bilingual Japanese/Chinese lines from sharing a
  baseline while preserving authored left-, center-, and right-aligned anchors.

## 0.7.1

- Replaced the MPC-HC Lite delivery with a full build containing LAV Splitter,
  LAV Video, LAV Audio, MPC Video Renderer, and their runtime dependencies.
- Validated playback of a 31.8 GB 3840x2160 HEVC Main10 MKV with 24-bit PCM,
  PGS, and a same-basename external ASS file.
- Added ASS `\\N`/`\\n` multiline layout and `\\h` non-breaking spaces.
- Positioned and aligned each ASS line independently while preserving styled
  runs, PlayRes scaling, margins, explicit positions, and rotation anchors.

## 0.7.0

- Moved MPC-HC graph insertion to the fully constructed graph, preventing the
  early critical-section crash found during real-player validation.
- Validated patched MPC-HC x64 Lite playback with EVR/D3D11 and a live
  ModASS-NG provider loaded in the player process.
- Added `ModASSAvisynth.dll` and the `ModASS`/`ModASSNG` AviSynth+ functions for
  MeGUI hard-subtitle encoding.
- Added x86 and x64 plug-in builds with direct RGB32 and planar 8-bit YUV
  4:2:0/4:2:2/4:4:4 composition.
- Added selectable limited-range BT.601 and BT.709 YUV conversion.
- Added MeGUI installer/uninstaller scripts and an editable AVS template.
- Added real AviSynth+ host tests for both process architectures and an FFmpeg
  encode smoke test.

## 0.6.0

- Added an x64 COM/DirectShow subtitle provider with a unique ModASS-NG CLSID.
- Implemented the BSD `ISubRenderProvider`, `ISubRenderFrame`, and option ABI
  used by MPC-HC-compatible video renderers.
- Added transparent premultiplied BGRA frame delivery using the existing CPU/GPU
  renderer pipeline.
- Added current-user registration/unregistration scripts and a COM probe.
- Added automatic loading of a same-basename `.ass` sidecar.
- Added an MPC-HC `develop` patch with a distinct `ModASS-NG` output option,
  registration checks, graph insertion, and pinless-filter preservation.
- Added a simulated MPC-HC graph test that validates a real 640x360 subtitle
  request and non-empty delivered bitmap.
- Avoided unloading D3D11 objects under the Windows loader lock, fixing a DLL
  unload deadlock discovered by the integration test.

## 0.5.0

- Added backend-independent Fill, Outline, and Shadow composite commands.
- Added a D3D11 compute compositor with hardware-device and WARP fallback.
- Added GPU quad-gradient materials, rectangular/vector clips, fades, and
  straight-alpha source-over blending.
- Added bounded caching for immutable GPU coverage and clip textures.
- Added `gpu-frame` and CPU/GPU selection to `benchmark`.
- Added direct-event and layered-timeline CPU/GPU pixel regressions.
- Reports the current full-frame path as `d3d11-hybrid-frame` because event
  surfaces are still read back for the final CPU layer merge.

## 0.4.0

- Added `\frz`/`\fr` and `\org` rotation semantics.
- Added vector `\clip` and `\iclip` rasterization for line and cubic paths.
- Added bilinear rotation of Fill, Outline, and Shadow coverage surfaces.
- Added thread-local font-resolution and HarfBuzz shaping caches.
- Added bounded static-event raster caching and cache statistics.
- Added the `benchmark` command and deterministic cache regressions.
- Added a rotation/vector-clip sample scene.

## 0.3.0

- Added `\pos`, `\move`, rectangular `\clip`, and rectangular `\iclip`.
- Added global timestamp rendering of all active events in stable Layer order.
- Replaced morphological outlines with FreeType Stroker masks.
- Replaced box blur with separable Gaussian blur.
- Added alpha-correct source-over composition for transparent event surfaces.
- Added ASCII, movement, clipping, inactive-event, and multi-layer regressions.

## 0.2.0

- Added V4+ style and event parsing.
- Added FreeType, HarfBuzz, and FriBidi integration.
- Added installed-font coverage checks and CJK fallback.
- Added real glyph Fill, Outline, and Shadow material composition.

## 0.1.0

- Added VSFilterMod quad-gradient material parsing and time evaluation.
- Added the diagnostic material preview and initial sample regression.
