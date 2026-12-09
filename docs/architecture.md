# Photo Lab architecture

Photo Lab builds a single executable. Its CMake libraries separate the editor, the image pipeline, and the Omarchy integration so those areas can evolve independently.

| Directory | Responsibility |
| --- | --- |
| `src/app/` | Desktop startup, command-line parsing, and the bundled agent skill |
| `src/editor/` | Imported photos, selection, per-photo edit history, preview state, the SQLite catalog, and asynchronous import and export |
| `src/imaging/` | Adjustment settings, image decoding and saving, tone and geometry, and effects |
| `src/platform/` | Native file picker, live Hyprland and Omarchy theme updates, and language selection |
| `src/ui/` | Qt Quick layout, keyboard shortcuts, the preview image provider, and translation catalogs |
| `tests/` | Offscreen Qt tests and image fixtures |
| `share/` | Desktop launcher entry and app icon |

The editor defines the file picker interface. The desktop entry point supplies the portal implementation, so the editor can be used without a desktop portal.

## How an edit reaches the screen and export

1. A control in `src/ui/Main.qml` calls the editor. The editor records the adjustment in that photo’s history.
2. The editor renders a reduced-size preview using the shared imaging code. The Qt Quick image provider exposes it to the window.
3. Export opens the source at full resolution, applies the same rendering stages, and saves the result atomically. The command line uses the same decoder, renderer, and writer.

The photo list model publishes incremental rows as import progresses. The first valid photo becomes editable while the rest of the import continues. The filmstrip requests thumbnails as photos enter view, and the backend keeps thumbnails in a 64 MiB cache alongside the selected photo’s editable preview. Decoding a thumbnail can still require reading the full source image.

Rendering applies tone and rotation first, crops in rotated image coordinates, and then applies effects to the cropped frame. The editor caches the uncropped base preview for the crop tool and reuses it while effects sliders move.

## Where to make the next change

- **Add a format.** Extend `src/imaging/photo_io.cpp`. Add an image fixture when the format needs regression coverage, and update the native chooser filter if needed.
- **Add an adjustment.** Extend `src/imaging/adjustments.h`, implement it in `develop.cpp` or `effects.cpp`, and expose it in the corresponding QML tab and CLI option list. Keep the control order aligned with the settings enum.
- **Add a panel or interaction.** Put its QML in `src/ui/` and register new QML files in `src/resources.qrc`. Keep edit state in the editor and put translatable strings in `src/ui/i18n/`.
- **Add persistent albums or edit history.** Start in the editor. The SQLite catalog stores photo references, order, current edits, and selection. Undo history lives in the editor session. Keep any future storage schema outside the image renderer and route user actions through the editor.

Run `bin/test` after changing a module. It builds the app and runs the tests, including the real window offscreen, translations, and image export.
