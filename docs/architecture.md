# Photo Lab architecture

Photo Lab builds a single executable. Its CMake libraries separate the editor, the image pipeline, and the Omarchy integration so those areas can evolve independently.

| Directory | Responsibility |
| --- | --- |
| `src/app/` | Desktop startup, command-line parsing, and the bundled agent skill |
| `src/editor/` | Imported photos, selection, per-photo edit history, preview state, the SQLite catalog with backup and recovery, the open catalog session with its lock, save queue, and transfers (`catalogsession`), culling, albums, stacks and smart collections (`collections`), the library filter model, the photo list and selection (`photolibrary`), original-file checks (`originalcheck`), demand-driven thumbnail loading and caching (`thumbnailcache`), asynchronous import, copy import and folder scans with duplicate detection and the import pickers (`importcontroller`), copy import file handling (`importcopy`), loading and checking the selected original with its file watcher, retry, accepting a changed file and relinking (`offlineoriginals`), the offline preview cache (`offlinepreview`), and the selected photo's preview, histogram, undo history, adjustments, crop and rotation, detail and compare renders, and asynchronous export (`editsession`); `backend` exposes these parts to QML |
| `src/imaging/` | Adjustment settings, image decoding and saving, tone and geometry, and effects |
| `src/platform/` | Native file picker, live Hyprland and Omarchy theme updates, and language selection |
| `src/ui/` | Qt Quick layout (`Main.qml` composes the window and holds window-level state; `EditorToolbar.qml`, `PhotoView.qml` with `SourceBanner.qml`, `AdjustmentPanel.qml`, `Filmstrip.qml`, `CatalogErrors.qml`, and `OperationStatus.qml` make up the editor; `WindowShortcuts.qml` holds the shortcuts; the `*Dialog.qml` files build on `AppDialog.qml`, and controls use `ActionButton.qml`; `LibraryGrid.qml` for the library, `PhotoReview.qml` for compare and survey, `CropOverlay.qml`), keyboard shortcuts, the preview image provider, and translation catalogs |
| `tests/` | Offscreen Qt tests, one executable per area (`build/photolab_catalog_tests backsUpAndRestoresTheCatalog` runs one test), shared helpers, and image fixtures |
| `share/` | Desktop launcher entry and app icon |

The editor defines the file picker interface. The desktop entry point supplies the portal implementation, so the editor can be used without a desktop portal.

## How an edit reaches the screen and export

1. A slider in `src/ui/AdjustmentPanel.qml` calls the editor. The editor records the adjustment in that photo’s history.
2. The editor renders a reduced-size preview using the shared imaging code. The Qt Quick image provider exposes it to the window.
3. Export opens the source at full resolution, applies the same rendering stages, and saves the result atomically. The command line uses the same decoder, renderer, and writer.

The photo list model publishes incremental rows as import progresses. The first valid photo becomes editable while the rest of the import continues. The filmstrip requests thumbnails as photos enter view, and the backend keeps thumbnails in a 64 MiB cache alongside the selected photo’s editable preview. Decoding a thumbnail can still require reading the full source image.

Rendering applies tone and rotation first, crops in rotated image coordinates, and then applies effects to the cropped frame. The editor caches the uncropped base preview for the crop tool and reuses it while effects sliders move.

## Where to make the next change

- **Add a format.** Extend `src/imaging/photo_io.cpp`. Add an image fixture when the format needs regression coverage, and update the native chooser filter if needed.
- **Add an adjustment.** Add its name to the `Adjustments::Control` enum and one row, in the same position, to `adjustmentTable` in `src/imaging/adjustments.h`: catalog key, CLI flag, slider label, range, CLI scale and unit, and group (develop or effects). Implement its pixel math in `develop.cpp` (develop) or `effects.cpp` (effects), and add the label's translations to `src/ui/i18n/`. The slider, its tab, the CLI option and help, range checks, and catalog key all come from the row. A compile-time check keeps the table in enum order. Never change an existing catalog key, and update the range sentence in the CLI help and `tests/fixtures/help.txt` together.
- **Add a panel or interaction.** Put its QML in `src/ui/` and register new QML files in `src/resources.qrc`. Keep edit state in the editor and put translatable strings in `src/ui/i18n/`.
- **Add catalog data or edit history.** Start in the editor. The SQLite catalog (schema v6) stores photo references, order, folder, current edits, selection, ratings, flags and color labels, albums and the Quick Collection, stacks, and smart collection rules, all keyed by stable photo IDs. Undo history lives in the editor session. A schema change needs maintainer approval, a migration from every earlier version, and backup and restore coverage. Keep storage outside the image renderer and route user actions through the editor.
- **Work with offline originals.** `offlinepreview` keeps 512 px previews and source fingerprints in `<catalog>.previews`, capped at 128 MiB. A photo whose file no longer matches its fingerprint is treated as offline, and relinking only accepts a file with the same fingerprint. Every load checks the original through `originalMatches` in `fingerprintcache`. It skips the SHA-256 while the file's size, modification time in nanoseconds, device, and inode equal the stamp recorded at its last successful check, and hashes in full otherwise. Stamps come from the descriptor that was hashed, are kept in memory, and persist in a `.verified` file beside each record that names the fingerprint it belongs to. Import, relink, and accepting a changed original record the new stamp.

Run `bin/test` after changing a module. It builds the app and runs the tests, including the real window offscreen, translations, and image export.
