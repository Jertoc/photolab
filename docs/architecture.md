# Photo Lab architecture

Photo Lab builds a single executable. Its CMake libraries separate the editor, the image pipeline, photo metadata, and the Omarchy integration so those areas can evolve independently.

| Directory | Responsibility |
| --- | --- |
| `src/app/` | Desktop startup, command-line parsing, and the bundled agent skill |
| `src/editor/` | Photo state, editing, catalog, import, and offline originals, split into focused parts behind `Backend` (see [Editor parts](#editor-parts)). Storage helpers: the SQLite catalog with backup and recovery (`catalog`), copy-import file handling (`importcopy`), the offline preview cache (`offlinepreview`), fingerprint stamps (`fingerprintcache`), shared original-file checks (`originalcheck`), and the library filter model (`photolistmodel`) |
| `src/imaging/` | Adjustment settings, image decoding and saving, tone and geometry, and effects |
| `src/metadata/` | EXIF, IPTC, and XMP through Exiv2 (`metadata`). Exiv2 is linked privately and its headers stay inside this library; the interface uses Qt types only. `readSourceMetadata` returns a file's read-only `SourceMetadata`: capture time, camera, lens, exposure, and GPS (see [Source metadata](#source-metadata)) |
| `src/platform/` | Native file picker, live Hyprland and Omarchy theme updates, and language selection |
| `src/ui/` | Qt Quick layout (`Main.qml` composes the window and holds window-level state; `EditorToolbar.qml`, `PhotoView.qml` with `SourceBanner.qml`, `AdjustmentPanel.qml` with its Info tab `MetadataPanel.qml` and its `KeywordEditor.qml`, `Filmstrip.qml`, `CatalogErrors.qml`, and `OperationStatus.qml` make up the editor; `WindowShortcuts.qml` holds the shortcuts; the `*Dialog.qml` files build on `AppDialog.qml`, and controls use `ActionButton.qml`; `LibraryGrid.qml` for the library, `PhotoReview.qml` for compare and survey, `CropOverlay.qml`), keyboard shortcuts, the preview image provider, and translation catalogs |
| `tests/` | Offscreen Qt tests, one executable per area (`build/photolab_catalog_tests backsUpAndRestoresTheCatalog` runs one test), shared helpers, and image fixtures |
| `share/` | Desktop launcher entry and app icon |

Library dependencies point one way. `photolab_imaging` and `photolab_metadata` depend only on Qt and their codec libraries (LibRaw and libavif, or Exiv2), not on each other. `photolab_editor` links both, `photolab_platform` links the editor, and the `photolab` executable links the editor and platform. The command line reaches the metadata library through the editor.

The editor defines the file picker interface. The desktop entry point supplies the portal implementation, so the editor can be used without a desktop portal.

## Editor parts

`Backend` is the only object QML sees. It keeps every property, signal, and invokable that QML and the tests use, forwards them to the parts below, and runs the few sequences that span several parts: applying a loaded or restored catalog, selecting a photo, and routing file-picker answers. Each part is a plain `QObject` that `Backend` holds by value. Workers capture values only, and each part owns the `QFutureWatcher`s whose results change its own state.

| Part | Owns |
| --- | --- |
| `PhotoLibrary` (`photolibrary`) | The photo list with each photo's edit history, the selection, the list and library models, and the catalog generation |
| `CatalogSession` (`catalogsession`) | The open catalog: path, lock, load and save errors, busy state, the save queue, and backup and restore transfers |
| `ThumbnailCache` (`thumbnailcache`) | Thumbnails on demand, with a memory budget and one background load at a time |
| `CollectionsController` (`collections`) | Albums, the Quick Collection, stacks, smart collections, and culling |
| `ImportController` (`importcontroller`) | Reference import, copy import, folder scans, duplicate detection, and the import pickers |
| `OfflineOriginals` (`offlineoriginals`) | Loading and checking the selected original, its file watcher, retry, accepting a changed file, and relinking |
| `MetadataController` (`metadatacontroller`) | The selected photo's editable metadata (title, caption, creator, copyright, capture-time override, keywords) and the lazily filled source metadata cache |
| `EditSession` (`editsession`) | The selected photo's preview and histogram, adjustments, undo, crop and rotation, detail and compare renders, and export |

Dependencies point one way. `CatalogSession`, `ThumbnailCache`, and `CollectionsController` use `PhotoLibrary`, and `MetadataController` uses the library and session, the latter two through injected callbacks for anything else. `ImportController` uses the library and session. `OfflineOriginals` uses the library, session, and thumbnails. `EditSession` uses the library, session, and originals. A part never reaches back into `Backend`; it reports through signals or injected callbacks.

`tests/backend_signal_tests.cpp` records the order of every `Backend` signal through a long scripted session and compares it with `tests/fixtures/backend_signals.txt`. QML reacts to that order, so the fixture is a behavior contract: when a change alters a line, fix the code, unless the new order is intended and reviewed. New scenario steps are generated from the code before a change, with `PHOTOLAB_UPDATE_SIGNAL_FIXTURE=1`.

## Source metadata

`readSourceMetadata(path)` opens its own Exiv2 image on each call, so workers may read files in parallel. It never throws: a file Exiv2 can't open returns `readOk = false` with an `error`, and a missing or malformed field (an impossible date, a zero denominator, an unexpected type) is left empty instead of failing the read.

- **Capture time** is the local wall clock from `DateTimeOriginal`, plus `SubSecTimeOriginal` as fractional seconds. Without an EXIF date, the first XMP date (`exif:DateTimeOriginal`, `photoshop:DateCreated`, `xmp:CreateDate`) is used.
- **UTC offset** comes from `OffsetTimeOriginal`, or else from an XMP date with an explicit offset that names the same second. Otherwise it is unset; it is never guessed from the reader's time zone.
- **Camera and exposure** use the standard EXIF tags: make, model, `LensModel` (or the maker note's lens name), focal length, f-number, exposure time, and ISO.
- **GPS** converts degrees, minutes, and seconds with their N/S/E/W references to signed decimal degrees. Latitude and longitude are set only as a valid pair.
- **Limits.** An offset beyond ±14:00, or a focal length, f-number, exposure, ISO, or coordinate outside the ranges in `src/metadata/limits.h`, reads as missing. The catalog validates with the same constants.

Tests generate their photos with `tests/metadata_fixtures`, which writes a small JPEG or PNG and stamps it with Exiv2, so no binary metadata fixtures are committed. `photolab check` prints this metadata, and adds the location only with `--include-location`.

## Photo metadata in the editor

`MetadataController` gives QML the selected photo's metadata through `Backend`'s `metadata` and `sourceMetadata` properties, which notify with `metadataChanged`. That signal reports a change in place: a committed edit, or a source read that arrived. Selecting a photo, loading a catalog, or accepting a changed original emits `changed` instead, so `MetadataPanel.qml` reads both properties in bindings that also depend on `selected`.

- **Edits.** `setMetadataField(field, value, photo)` commits one field of the photo whose key (`metadata.photo`, its catalog id) the text was typed for, when a text field finishes editing or another photo is selected, so typed text never lands on the next photo. It returns an empty string, or why it saved nothing (`missing`, `readOnly`, or `invalid`), which the Info tab shows under the field. Values are trimmed and cut to 256 characters (2,000 for the caption, which keeps line breaks; the other fields become one line), without splitting a character. A capture-time override must be ISO 8601 local time; "2024-06-15 14:30" is accepted as "2024-06-15T14:30:00", and anything the catalog wouldn't store is refused, so an edit can never fail a save. An edit is refused while the catalog can't be written, for example during a backup. Edits aren't in the adjustment undo history.
- **Keywords.** `addKeyword(text, photo)` adds one or more keywords separated by commas (an Arabic comma also separates), and `removeKeyword(text, photo)` removes one; both save at once through the metadata part of `enqueuePhoto`, return the same reasons as `setMetadataField`, and stay out of the undo history. Keywords are validated as the catalog does (trimmed, NFC, at most 256 characters, no control characters; one invalid keyword refuses the whole entry), and a keyword the photo already has by `keywordKey` (the catalog's `name_key`) is skipped. A keyword another photo already uses is added in that spelling, and the list is kept in `name_key` code point order, so the panel shows what a reload would. `keywordSuggestions(prefix)` returns up to 20 keywords of the library's photos whose key starts with the prefix's key, without the selected photo's own. `Backend.keywords` is the selected photo's list. `KeywordEditor.qml` shows them as chips that Tab reaches and Delete or Backspace removes, with a × button for the mouse and suggestion buttons under the field.
- **Discarding typed text.** A restore can bring back a photo with the same key, so on `catalogRestored` the Info tab resets every field to the restored value and clears the keyword field, instead of keeping text that was refused during the restore and could later be committed to the restored catalog.
- **Saving.** `CatalogSession::enqueuePhoto(photo, parts)` writes the photo's edited metadata or cached source only when `MetadataParts` asks for it, and `nullopt` otherwise, so edits, culling, and albums never rewrite metadata rows they didn't change.
- **Source cache.** Import reads each new photo's source metadata on its worker and saves it with the photo. A photo without a cached record (from a catalog older than v7) is read on a worker when its original next loads and matches its fingerprint (`OfflineOriginals::originalLoaded`). One read runs at a time. Nothing is queued while a catalog transfer runs: a read that finishes during one is kept in memory and saved when the transfer ends, unless a restore replaced the library, in which case the photo keeps the restored record or is read again when it next loads. A successful restore also clears the session's queued changes. A result is dropped if the catalog was replaced, the photo's path changed, the record was filled another way, or the file changed during the read. A failed read is saved with `read_ok = 0`, so it isn't retried on every load. It is read again only when the original's fingerprint changes, which happens only when the user accepts a changed file: that transfer reads the file again and saves the record with `saveSourceMetadata` before it ends, so the cache and the fingerprint change together.
- **Privacy.** `sourceMetadata` says only whether a location is recorded (`hasLocation`). The coordinates come from `sourceLocation()`, which the Info tab calls only when the user chooses "Show location", and they're hidden again for the next photo.

## How an edit reaches the screen and export

1. A slider in `src/ui/AdjustmentPanel.qml` calls the editor. The editor records the adjustment in that photo’s history.
2. The editor renders a reduced-size preview using the shared imaging code. The Qt Quick image provider exposes it to the window.
3. Export opens the source at full resolution, applies the same rendering stages, and saves the result atomically. The command line uses the same decoder, renderer, and writer.

The photo list model publishes incremental rows as import progresses. The first valid photo becomes editable while the rest of the import continues. The filmstrip requests thumbnails as photos enter view, and the backend keeps thumbnails in a 64 MiB cache alongside the selected photo’s editable preview. Decoding a thumbnail can still require reading the full source image.

Rendering applies tone and rotation first, crops in rotated image coordinates, and then applies effects to the cropped frame. The editor caches the uncropped base preview for the crop tool and reuses it while effects sliders move.

## Where to make the next change

- **Add a format.** Extend `src/imaging/photo_io.cpp`. Add an image fixture when the format needs regression coverage, and update the native chooser filter if needed.
- **Add an adjustment.** Add its name to the `Adjustments::Control` enum and one row, in the same position, to `adjustmentTable` in `src/imaging/adjustments.h`: catalog key, CLI flag, slider label, range, CLI scale and unit, and group (develop or effects). Implement its pixel math in `develop.cpp` (develop) or `effects.cpp` (effects), and add the label's translations to `src/ui/i18n/`. The slider, its tab, the CLI option and help, range checks, and catalog key all come from the row. A compile-time check keeps the table in enum order. Never change an existing catalog key, and update the range sentence in the CLI help and `tests/fixtures/help.txt` together.
- **Add an editor feature.** Put its state and logic in the part that owns that area, or add a new part when none fits, following the pattern above. Add the QML-facing property or invokable to `Backend` as a forwarder. Cover the part with a unit test that needs no window, and extend the signal recorder when the feature emits `Backend` signals.
- **Add a panel or interaction.** Put its QML in `src/ui/` and register new QML files in `src/resources.qrc`. Keep edit state in the editor and put translatable strings in `src/ui/i18n/`.
- **Add catalog data or edit history.** Start in the editor. The SQLite catalog (schema v7) stores photo references, order, folder, current edits, selection, ratings, flags and color labels, albums and the Quick Collection, stacks, smart collection rules, and photo metadata, all keyed by stable photo IDs. Undo history lives in the editor session. A schema change needs maintainer approval, a migration from every earlier version, and backup and restore coverage. Keep storage outside the image renderer and route user actions through the editor. See [Catalog metadata](#catalog-metadata).

## Catalog metadata

Schema v7 adds four tables. Each row references `photos(id)` with `ON DELETE CASCADE`, so removing a photo removes its metadata.

| Table | Holds |
| --- | --- |
| `photo_metadata` | The user's title, caption, creator, copyright, and capture-time override, plus the hash, size, and modification time of the sidecar as Photo Lab last read or wrote it |
| `keywords` | Flat keywords: `name` is the display spelling (trimmed, Unicode NFC), and the unique `name_key` is its case-folded NFC form, so "Ärger" and "ärger", or a composed and a decomposed "é", are one keyword. Qt folds one character to one, so "ß" and "ss" stay two keywords, as German "Maße" and "Masse" are different words |
| `photo_keywords` | Which photos carry which keywords |
| `source_metadata` | A cache of the file's read-only metadata (capture time and UTC offset, camera, lens, exposure, GPS), so offline photos still show it. Import fills it; older photos fill it when their original next loads (see [Photo metadata in the editor](#photo-metadata-in-the-editor)) |

In code these are `CatalogPhoto::metadata` (`PhotoMetadata`) and `CatalogPhoto::source` (`SourceMetadataRecord`, a plain copy of the metadata library's fields, so the catalog doesn't depend on Exiv2). Both are optional:

- **Saving.** `nullopt` leaves the photo's rows untouched, so the edit, culling, import, and album saves, which carry no metadata, never wipe it. A value replaces the rows: `saveCatalog` trims and NFC-normalizes keywords, drops repeats with the same key, reuses an existing keyword with the same key in its first-saved spelling, replaces the photo's keyword links, and deletes keywords no photo uses any more, all in the save's transaction.
- **Loading.** `loadCatalog` sets the values for photos that have rows and returns keywords ordered by `name_key` (code point order). The v7 migration adds empty tables, so photos from older catalogs start with no metadata; the source cache fills in later, when an original loads.
- **Validation.** Saving and loading both refuse, with "The catalog contains invalid metadata.", a keyword that is blank after trimming, longer than 256 characters, or holds a control character; a `name_key` that doesn't match its name; a UTC offset outside ±14:00; a capture time that isn't ISO 8601 (the source time is local, without an offset; the override may add `Z` or `±hh:mm`); a non-finite or out-of-range number, or a lone GPS coordinate; a malformed sidecar hash; and a dangling reference (`PRAGMA foreign_key_check`). A value of the wrong SQLite type also counts as invalid. One invalid photo fails the whole save or load, so the ranges come from `src/metadata/limits.h`, which `readSourceMetadata` applies too: a value the reader returns always saves, and one outside the limits reads as missing.
- **Backup and restore** carry the tables through the SQLite snapshot, and a restore rebuilds them through `saveCatalog`.
- **Smart collection keyword rule.** `LibraryFilter::keywords` lists keyword names a photo must all carry, compared by `keywordKey` (exposed from `catalog.h` with `keywordName` and `isValidKeyword`). The rule's JSON stores them as a `keywords` array only when there are any, so rules saved before v7 decode unchanged; a `keywords` value that isn't an array of valid keyword strings fails the load as an invalid collection rule. A keyword rule alone counts as a condition. `PhotoListModel` keeps each row's keywords (`KeywordsRole`) and their keys, `PhotoLibrary::setKeywords` updates them, and the library model re-filters when a row's keywords change while a keyword rule is active, so an open smart collection follows keyword edits at once. The library's filter row has a keyword field (comma-separated) that feeds the same rule.
- **Work with offline originals.** `offlinepreview` keeps 512 px previews and source fingerprints in `<catalog>.previews`, capped at 128 MiB. A photo whose file no longer matches its fingerprint is treated as offline, and relinking only accepts a file with the same fingerprint. Every load checks the original through `originalMatches` in `fingerprintcache`. It skips the SHA-256 while the file's size, modification time in nanoseconds, device, and inode equal the stamp recorded at its last successful check, and hashes in full otherwise. Stamps come from the descriptor that was hashed, are kept in memory, and persist in a `.verified` file beside each record that names the fingerprint it belongs to. Import, relink, and accepting a changed original record the new stamp. A stamp is recorded only once the file has been unmodified for two seconds, so coarse filesystem timestamps can’t hide a same-tick rewrite.

Run `bin/test` after changing a module. It builds the app and runs the tests, including the real window offscreen, translations, and image export.
