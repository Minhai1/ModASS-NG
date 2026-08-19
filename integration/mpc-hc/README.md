# MPC-HC integration prototype

This directory contains the first native MPC-HC integration layer for
ModASS-NG. It uses the BSD-licensed `ISubRenderProvider` ABI also used by
XySubFilter, but has its own CLSID and does not replace XySubFilter.

## Current capability

- 64-bit in-process COM/DirectShow filter DLL;
- per-user registration without administrator rights;
- MPC-HC provider/consumer connection and requested-frame delivery;
- premultiplied BGRA subtitle frames at the renderer's output size;
- automatic loading of a same-basename `.ass` sidecar;
- an MPC-HC `develop` patch that adds a `ModASS-NG` output option.

For example, `video.mkv` automatically uses `video.ass` when ModASS-NG is the
selected subtitle renderer. Embedded subtitle streams, arbitrary manual track
selection, property pages, and secondary subtitles are not connected yet.

## Register and verify

```powershell
.\integration\mpc-hc\register-filter.ps1 -Configuration Release
```

To remove the per-user COM registration:

```powershell
.\integration\mpc-hc\unregister-filter.ps1 -Configuration Release
```

The standalone binary archive uses `register-portable.ps1` and
`unregister-portable.ps1`; keep all DLL files in that archive together.

## Patch MPC-HC

Apply the patch to a clean checkout of `clsid2/mpc-hc` on the `develop`
branch, then build MPC-HC x64 normally:

```powershell
git apply C:\path\to\modass-ng\integration\mpc-hc\mpc-hc-modass-ng.patch
```

After restarting the patched MPC-HC, select `Options > Playback > Output >
Subtitle Renderer > ModASS-NG`.
