# Photo Lab

![Photo Lab showing two imported photos, a luminance histogram, and six effects sliders](docs/photo-lab.webp)

Photo Lab is a Qt Quick photo editor for Omarchy. Import local images via the native file picker or drag and drop. Select a photo in the filmstrip, adjust exposure, contrast, highlights, shadows, saturation, and warmth, or crop and rotate it. In crop mode, drag a box over the area to keep and press Enter. Reopen Crop to expand the selection or clear it. Use the Effects tab to adjust texture, clarity, dehaze, vignette, grain, and glow. Compare your edits with the original and export a full-resolution JPEG or PNG copy.

Photo Lab saves the filmstrip, selected photo, and current edits in a local catalog. The originals stay in their folders. Undo history is available during the current session. Export a JPEG or PNG copy to use the edited image outside Photo Lab. JPEG, PNG, and AVIF are supported for import, as are other formats provided by Qt image plugins and camera RAW formats supported by LibRaw. RAW images are developed to 8-bit sRGB for editing.

## Shortcuts

| Shortcut | Action |
| --- | --- |
| Ctrl+O | Import photos |
| Ctrl+S | Export the selected photo |
| Space | Toggle the original preview |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| E | Switch between Develop and Effects |
| C | Open crop mode |
| Enter / Esc | Apply or cancel the crop |
| Ctrl+R / Ctrl+Shift+R | Rotate clockwise / counterclockwise |
| ? | Show shortcuts |
| Q | Quit |

## Build and install

On Arch, install a C++17 compiler, CMake, pkgconf, qt6-base, qt6-declarative, qt6-svg, libraw, and libavif 1.3 or later. Qt image format plugins add support for formats such as TIFF and WebP. The native chooser uses xdg-desktop-portal and the desktop's file-picker backend.

```sh
bin/test
cmake --install build --prefix ~/.local
```

Open the Omarchy launcher with **Super+Space** and search for **Photo Lab**.

## Development

See the [project architecture](docs/architecture.md) for the source layout and where to add formats, effects, and UI features.

Follow the [development workflow](docs/development-workflow.md) to take a feature from definition through review and merge. Read [project memory](docs/project-memory.md) before starting a plan.

The [feature roadmap](docs/roadmap.md) groups planned additions into individually reviewable GitHub issues.

## Command line

```sh
photolab open photo.jpg
photolab check photo.dng --json
photolab export photo.jpg edited.png --rotate 90 --crop 10,20,400,300 --json
photolab --help
```

The sample images in the screenshot are NASA's [Blue Marble 2002](https://commons.wikimedia.org/wiki/File:NASA_Earth_America_2002.jpg) and [Apollo 17 Blue Marble](https://commons.wikimedia.org/wiki/File:The_Blue_Marble.jpg). The file picker is adapted from [Omacut](https://github.com/omacom/omacut) under the MIT license.
