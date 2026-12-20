# cramsdf Testbed

Interactive 3D viewer and batch frame-export tool for inspecting `cramsdf` 2-channel MSDF (`cmsdf`) and single-channel `sdf` glyph atlases.

It extracts vector glyph outlines directly on Windows via **DirectWrite**, generates distance buffers with `cramsdf`, uploads them straight into **Direct3D 11** textures, and renders the glyph on a double-sided quad in a 3D scene.

## Building

Requires CMake and Visual Studio 18 (uses only built-in Windows SDK libraries: Direct3D 11, DXGI, D3DCompiler, DirectWrite, and WIC):

```powershell
cmake -S . -B out/build/windows-debug -G "Visual Studio 18 2026" -A x64
cmake --build out/build/windows-debug --config Debug
```

The executable and a copy of `testbed.conf` are placed in `out/build/windows-debug/testbed/Debug/`.

## Configuration (`testbed.conf`)

One `key = value` parameter per line (`#` or `;` starts a comment):

| Key | Default | Description |
| :--- | :--- | :--- |
| `font` | `C:\Windows\Fonts\arial.ttf` | Path to `.ttf` / `.otf` font file |
| `letter` | `A` | Character, or hex codepoint (`U+0041` / `0x41`) |
| `size` | `32` | Glyph em size in points |
| `dpi` | `96` | DPI used with `size` |
| `spread` | `4` | SDF spread radius in pixels (`>= 1`) |
| `threshold` | `3.0` | Sharp-corner threshold passed to `cmsdf` |
| `algorithm` | `cmsdf` | `cmsdf` or `cmsdf_legacy` |
| `mode` | `cmsdf` | Initial display mode: `cmsdf`, `sdf`, `ch0`, `ch1`, `flag` |
| `width` | `1280` | Viewport width in pixels |
| `height` | `720` | Viewport height in pixels |
| `save_png` | `false` | If `true`, also dump raw atlas buffers (`sdf.png`, `cmsdf.png`) |

## CLI Usage

```text
cramsdf_testbed [path/to/testbed.conf] [options]
```

If no config path is passed, the tool looks for `testbed.conf` in the current working directory, then next to `cramsdf_testbed.exe`, and otherwise falls back to defaults.

### Options

- `--export-modes <list>`: Render and export PNG frames without showing the interactive window, then exit. `<list>` is `all` or a comma-separated subset of `cmsdf,sdf,ch0,ch1,flag`. Outputs `render_<mode>.png`.
- `--export-dir <dir>`: Output directory for `--export-modes`, `--save-png`, and `P`/`S` hotkeys (created if missing; defaults to current working directory).
- `--front`: Set a straight-on camera (`yaw = 0`, `pitch = 0`, `distance = 1.6`) for repeatable comparisons.
- `--save-png`: Also write raw generated atlas buffers (`sdf.png`, `cmsdf.png`).
- `--frames <N>`: Render `N` interactive frames and exit.
- `-h`, `--help`: Print usage summary.

### Examples

Launch interactively:

```powershell
.\out\build\windows-debug\testbed\Debug\cramsdf_testbed.exe .\testbed\testbed.conf
```

Export all 5 debug views head-on into `captures\`:

```powershell
.\out\build\windows-debug\testbed\Debug\cramsdf_testbed.exe .\testbed\testbed.conf --export-modes all --export-dir captures --front
```

Export only CMSDF, single-channel SDF, and raw flags, plus raw atlas PNGs:

```powershell
.\out\build\windows-debug\testbed\Debug\cramsdf_testbed.exe .\testbed\testbed.conf --export-modes cmsdf,sdf,flag --export-dir captures --save-png
```

## Interactive Controls & Debug Modes

- **Mouse**: Left-drag to orbit, Right/Middle-drag to pan, Wheel to zoom.
- **Keyboard**: `W/A/S/D/Q/E` moves camera target, `R` resets camera, `F5` reloads `testbed.conf` and regenerates the atlas, `S` saves the current frame (`render_<mode>.png`), `P` saves raw atlas PNGs (`sdf.png`, `cmsdf.png`), `Esc` quits.
- **Modes (`1`–`5` or `M`)**:
  - `1` (`cmsdf`): 2-channel CMSDF reconstruction using bilinear `sd0`/`sd1` and unfiltered channel-0 LSB flag (`min` if `flag == 1`, `max` if `flag == 0`).
  - `2` (`sdf`): Baseline single-channel SDF rendering.
  - `3` (`ch0`): Raw channel 0 (`sd0`) grayscale values.
  - `4` (`ch1`): Raw channel 1 (`sd1`) grayscale values.
  - `5` (`flag`): Raw unfiltered channel-0 LSB flag (`red/orange` for `flag == 1`, `cyan/blue` for `flag == 0`).
