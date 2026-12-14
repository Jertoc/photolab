# Photo Lab

![Photo Lab showing two imported photos, a luminance histogram, and six effects sliders](docs/photo-lab.webp)

Photo Lab is a Qt Quick photo editor for Omarchy. Import local images via the native file picker or drag and drop. Select a photo in the filmstrip, adjust exposure, contrast, highlights, shadows, whites, blacks, saturation, vibrance, warmth, temperature, and tint, or crop and rotate it. **Auto tone** sets exposure, highlights, shadows, whites, and blacks for a fuller range while keeping the photo's key, and **Pick neutral** sets the temperature and tint from a point in the photo that should be gray or white. Under the Develop sliders, **Lens** corrects the lens: **Distortion** straightens lines bowed outward (barrel, positive) or inward (pincushion, negative), enlarging the photo just enough to keep the frame filled; **Lens vignetting** brightens (or darkens) the corners, starting further out as **Vignetting midpoint** rises; and **Red/cyan fringe** and **Blue/yellow fringe** line up color fringes along high-contrast edges toward the corners. **Defringe purple** and **Defringe green** remove the purple or green fringes that remain along high-contrast edges, and **Purple fringe hue** and **Green fringe hue** move the colors they take. The **Curve** under the Develop sliders bends the tones for RGB together or for red, green, or blue alone: click to add a point, drag it, and double-click to remove it. The **Color** tab's mixer changes the hue, saturation, or luminance of one color range (red, orange, yellow, green, aqua, blue, purple, or magenta), blending smoothly into its neighbors. **Sample color** picks a color in the photo and adjusts only colors like it (up to four), and **Black and white** turns the photo gray with each color range lighter or darker. **Color grading** tints and lifts the shadows, midtones, and highlights, with Blending and Balance to shape the zones. In crop mode, drag a box over the area to keep, drag its corners or edges to resize it or inside it to move it, and press Enter. **Aspect ratio** locks the box to Original, 1:1, 4:5, 5:7, 2:3, 16:9, or a custom ratio, kept through resizing; X swaps it between portrait and landscape, and O cycles the guides (thirds, grid, diagonals, golden ratio). The locked aspect is saved with the crop, so Crop reopens with it and it turns with the photo. **Straighten** turns the photo up to 45° either way, and **Level** straightens it to a line you draw along a horizon or an upright edge; **Flip horizontal** and **Flip vertical** mirror it. **Vertical** and **Horizontal** correct perspective, such as a building's sides leaning in when shot from below, and **Guided** finds them for you: draw along two lines that should be upright, and two that should be level if you like. The crop always stays inside the straightened or corrected photo, and Cancel leaves these settings as they were. Reopen Crop to expand the selection or clear it. Use the Effects tab to adjust texture, clarity, dehaze, vignette, grain, and glow. Under them, **Detail** sharpens and reduces noise: **Sharpening** sets how much, **Radius** how wide the edges it sharpens (0.5 to 3 pixels of the original), and **Masking** keeps it to strong edges so smooth areas and noise stay as they are; **Noise reduction** smooths grainy brightness while keeping edges, and **Color noise reduction** removes colored speckles. They work on the full-size photo, so view it at 1:1 to judge them; export uses the same settings. **Copy settings** and **Paste settings** (Ctrl+Shift+C and Ctrl+Shift+V) bring one photo's edits to another, choosing which groups to take; in the library, mark photos with Space to paste onto all of them, and **Undo paste** takes the whole paste back. **Presets…** saves the chosen groups of a photo's settings under a name, applies a preset to the open photo or the marked photos, and exports or imports a preset as a `.json` file to share it; presets are kept per user in `~/.config/photolab/edit-presets.json`, so every catalog sees them. The import dialog's **Apply preset** gives each newly imported photo a preset's settings, one undo step from unedited. The **History** tab saves named **snapshots** of a photo's edits to switch between (restoring one is an undo step), and lists the undo history, where choosing a step goes back to it. **Create virtual copy** there (or **Virtual copies** in the library, for the marked photos) adds a second version of a photo that shares its file but has its own edits, history, snapshots, rating, and metadata, named "Copy 1", "Copy 2", and so on; **Remove copy…** deletes a copy's catalog record after asking, never the original or its file. **Before/after** (Y) shows the photo unedited beside your edit, or, with **Compare** in the History tab, a snapshot, a history step, or another version; **Pin as reference** keeps a photo to show beside the others you edit with **Reference** (Shift+Y), for matching a look. Above the sliders, the histogram shows **Luminance**, **RGB** (the three channels over each other), or a **Vectorscope** (each color by hue around the circle and saturation out from the middle, where neutral grays sit), with the share of pixels whose shadows or highlights are clipped. **Clipping** (J) marks them on the photo, clipped highlights in red, shadows in blue, and both in purple; the marks are never exported. Compare your edits with the original and export a full-resolution JPEG, PNG, TIFF, AVIF, or JPEG XL copy.

Photo Lab saves the filmstrip, selected photo, and current edits in a local catalog. The originals stay in their folders. Each photo's undo history (its last 100 steps) and named snapshots are saved in the catalog too, so they survive a restart; versions are recipes in the catalog, never copies of the original. Export a JPEG, PNG, TIFF, AVIF, or JPEG XL copy to use the edited image outside Photo Lab, or a camera RAW photo as a DNG that keeps its sensor data. JPEG, PNG, and AVIF are supported for import, as are other formats provided by Qt image plugins and camera RAW formats supported by LibRaw. RAW images are developed to 8-bit sRGB for editing; an export can choose 16 bits per channel to read, develop, and write the photo at 16 bits.

## Catalog backup and restore

Open **Catalog → Back up catalog** to save the library, saved selection, and edit recipes to a SQLite backup. Back up the original photos separately.

To recover, open **Catalog → Restore catalog**, select a backup, and confirm. Photo Lab validates the backup before replacing the active catalog. Its previous catalog is kept in the `catalog-recovery/` folder next to the active database, under Photo Lab’s local application data directory (normally `~/.local/share/photolab/catalog-recovery/`). If the catalog cannot be opened, the same menu offers restore when Photo Lab can take ownership of the catalog. Recovery keeps an unreadable catalog and any SQLite companion files together in the recovery folder. Close other applications using the database before restoring. If a backup destination has existing SQLite journal files, choose a new filename.

## Camera profiles and looks

A **camera profile** changes how a camera RAW photo's colors are developed. On the Develop tab, **Camera profile** offers the built-in camera color, the profiles you've added for that camera, and ICC profiles; **Add…** adds a DNG camera profile (`.dcp`, as Adobe and others publish for each camera) or an ICC profile from a file. Profiles made for other cameras are listed after those for this one, named with their camera, in case the two programs name a camera differently.

A **look** is a creative color grade from a `.cube` 3D LUT file, for any photo. On the Color tab, **Look** offers None and the looks you've added; **Add…** adds one from a file, and **Amount** sets how much of it applies. A look applies before every other adjustment, so the sliders work on the graded photo.

Paste carries both (each has its own box in Paste settings; a camera profile goes only to photos from the same camera). Presets don't, so a preset file still opens in an older Photo Lab.

Photo Lab copies each profile and look you add into `~/.local/share/photolab/profiles` and `~/.local/share/photolab/looks` (under `$XDG_DATA_HOME`), shared by every catalog, so moving or deleting the file you added it from changes nothing. Like presets, they aren't part of catalog backups; back up that folder with your home folder. To remove one, open its list and choose **×** beside it (or highlight it and press Delete); Photo Lab asks first, and the file you added it from isn't touched. If one is removed or goes missing, its photos show without it under a notice naming it, and won't export until you add the same file again, which brings it back as it was. On the command line, `--camera-profile FILE` and `--look FILE` (with `--look-amount`) develop through a file directly.

## Shortcuts

| Shortcut | Action |
| --- | --- |
| Ctrl+O | Import photos |
| Ctrl+S | Export the selected photo |
| Ctrl+Shift+S | In the library, export the photos it shows into a folder |
| Space | Toggle the original preview |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| E | Switch between the Develop, Color, and Effects tabs |
| C | Open crop mode |
| Enter / Esc | Apply or cancel the crop |
| X / O | While cropping: swap the aspect's orientation / next guide |
| Ctrl+R / Ctrl+Shift+R | Rotate clockwise / counterclockwise |
| ? | Show shortcuts |
| Q | Quit |

## Build and install

On Arch, install a C++17 compiler, CMake, pkgconf, qt6-base, qt6-declarative, qt6-svg, qt6-imageformats (for TIFF export), libtiff (for DNG export), libraw, libavif 1.3 or later, libjxl 0.10 or later (for JPEG XL export), and exiv2 0.28 or later. Qt image format plugins add support for formats such as TIFF and WebP. The native chooser uses xdg-desktop-portal and the desktop's file-picker backend. `bin/test` also needs Python 3 and jq.

```sh
bin/test
cmake --install build --prefix ~/.local
```

Open the Omarchy launcher with **Super+Space** and search for **Photo Lab**.

## Development

For AI-assisted development, start with the shared [AGENTS.md](AGENTS.md) instructions and the [current handoff](docs/HANDOFF.md).

See the [project architecture](docs/architecture.md) for the source layout and where to add formats, effects, and UI features.

Follow the [development workflow](docs/development-workflow.md) to take a feature from definition through review and merge. Read [project memory](docs/project-memory.md) before starting a plan.

The [feature roadmap](docs/roadmap.md) groups planned additions into individually reviewable GitHub issues.

## Command line

```sh
photolab open photo.jpg
photolab check photo.dng --json
photolab export photo.jpg edited.png --rotate 90 --crop 10,20,400,300 --json
photolab export photo.jpg level.png --straighten -2.5 --flip horizontal
photolab export building.jpg upright.png --perspective-vertical 35
photolab --help
```

`check` reports the dimensions and the photo's capture time, UTC offset (when the file records it), camera, lens, and exposure. Its location stays out unless you pass `--include-location`.

Export never replaces the input photo and refuses an existing destination unless you pass `--overwrite`. It never copies the input photo's own metadata, and writes none unless you pass `--include-metadata`, which embeds the title, caption, creator, copyright, and keywords from the photo's XMP sidecar and its capture time; `--include-location` also adds the GPS position. OUTPUT may end in `.tif` or `.tiff` for an RGB TIFF, compressed losslessly, or in `.avif` or `.jxl` for AVIF or JPEG XL, which keep transparency. A `.dng` OUTPUT of a camera RAW photo from a Bayer sensor keeps its sensor data for a RAW editor: the rotation and crop are stored as the DNG's orientation and default crop (a photo straightened, tilted, or corrected for distortion or fringes is refused), the other adjustments are recorded in its XMP for reference but not applied, the metadata flags apply as for other formats, and it takes no `--long-edge`, `--sharpen`, `--watermark`, `--profile`, or `--bit-depth 16`; X-Trans and other non-Bayer sensors are refused. `--sharpen off|low|standard|high` sharpens the result at its final size (default off). That is separate from Detail's `--sharpen-amount` (0 to 150), `--sharpen-radius` (0.5 to 3 pixels of the original, default 1), `--sharpen-masking`, `--noise-reduction`, and `--color-noise-reduction` (0 to 100), which work on the full-size photo before the effects. `--lens-distortion`, `--lens-vignetting`, `--fringe-red-cyan`, and `--fringe-blue-yellow` (-100 to 100) and `--lens-vignetting-midpoint` (0 to 100) correct the lens on the whole photo before the tone, rotation, and crop; `--defringe-purple` and `--defringe-green` (0 to 100), with `--defringe-purple-hue` and `--defringe-green-hue` (-100 to 100), remove purple or green fringes along edges. `--watermark TEXT` draws text in white with a soft shadow, after sharpening, placed by `--watermark-position` (bottom-right by default; also bottom-left, top-right, top-left, center), `--watermark-size` percent of the shorter side tall (1 to 20, default 4), and `--watermark-opacity` percent (10 to 100, default 60). `--profile display-p3` or `adobe-rgb` converts the result to that color profile and embeds it (default `srgb`); the photo is read and edited in that profile, so colors outside sRGB in the original or a camera RAW are kept, for a printer or client that asks for one. The editor's preview stays sRGB, so the most saturated colors look clipped on screen but are kept in the file. Export writes 8 bits per channel; `--bit-depth 16` reads, edits, and writes at 16 bits (AVIF holds 10) for a PNG, TIFF, AVIF, or JPEG XL file. `--quality` sets a JPEG, AVIF, or JPEG XL file's quality (1 to 100, default 95; 100 is lossless in JPEG XL), and `--long-edge PIXELS` scales the result down to fit, never up. `--preset NAME` starts from an export preset saved in the desktop app's Export dialog (kept per user in `$XDG_CONFIG_HOME/photolab/export-presets.json`, by default under `~/.config`); the other flags override or add to it. OUTPUT may be a folder: the file is then named by `--name-template` (such as `{date}-{name}`; tokens `{name}`, `{date}`, `{time}`, `{title}`, `{counter}`) as `--format jpg`, `png`, `tif`, `avif`, or `jxl`, numbered instead of replacing a file. The desktop app's Export asks first, with the metadata included, the location left out, quality 95, the full size, no sharpening, no watermark, sRGB, and 8 bits per channel by default. In the library, Export shown applies the same choices to every photo the library shows (its folder, album, or collection, searched and filtered) and writes them as JPEG, PNG, TIFF, AVIF, or JPEG XL into a folder you choose, named by the file name template and never replacing a file. Its queue lists each photo with its result and why one wasn't written, and Retry unfinished exports only the photos that weren't.

The sample images in the screenshot are NASA's [Blue Marble 2002](https://commons.wikimedia.org/wiki/File:NASA_Earth_America_2002.jpg) and [Apollo 17 Blue Marble](https://commons.wikimedia.org/wiki/File:The_Blue_Marble.jpg). The file picker is adapted from [Omacut](https://github.com/omacom/omacut) under the MIT license.
