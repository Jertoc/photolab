# Issue #5 · Library grid and folder browsing plan

**Status** · Revised after review. Awaiting maintainer approval to build.

[GitHub issue](https://github.com/Jertoc/photolab/issues/5) · [Issue guide](05.md) · [Development workflow](../development-workflow.md)

## Scope and branch

Build the grid and folder browsing as the second slice of issue #5. The first slice, on-demand previews and progressive import, merged in [PR #48](https://github.com/Jertoc/photolab/pull/48). The third slice adds fit, 1:1 zoom and pan to the single-photo detail view.

After approval, fetch and verify `origin/main`, then create `feature/5-library-grid` from that base. Use a separate worktree if issue #6 still occupies the current checkout. Exclude `8052557`, the local issue #6 branch commit that adds a folder column. The grid derives folders from saved paths, so it works with existing catalogs and offline sources without changing the catalog schema. Keep issue #5 open until the remaining slice is complete.

## 1. Add the folder filter

- In [PhotoListModel](../../src/editor/photolistmodel.cpp), expose a folder role derived from the full `photoPath` using `QFileInfo(path).absolutePath()`. The display role is the filename. Derive the parent from the stored path without resolving or accessing the file so that offline and missing sources still appear in the correct folder.
- Add a small library-facing model that filters the existing photo rows by exact parent directory. Offer an explicit **All folders** choice and one entry per distinct path, sorted for display. Use the full path as the filter key so two folders named `Photos` under different parents stay separate. Keep the location available to assistive technology when its visible label is elided.
- Update folder choices on source row insertions and model resets. Keep the selected folder when it still exists. Fall back to **All folders** when a replacement catalog has no matching folder. Keep the source model and catalog as the owners of photo order and edit state.

## 2. Build a virtualized grid

- Add `src/ui/LibraryGrid.qml` and register it in [src/resources.qrc](../../src/resources.qrc). Use one vertical Qt Quick `GridView` for the active filter, with a column count driven by available width. Use the existing Omarchy theme and translation infrastructure. Add translated labels in the existing catalogs.
- Give tiles their filename and visible selection state. Arrow keys move focus, Enter opens the focused photo, and Escape or a visible Back action returns from detail to the grid. Make the folder selector reachable by keyboard. Respect right-to-left layout.
- Use the existing [thumbnail request/release API](../../src/editor/backend.cpp:220) and its 64 MiB cache. Request by `photoPath` only while a tile intersects the visible grid and the grid is active. Release when a tile is hidden, recycled, changes path, or is destroyed. Match thumbnail notifications against the tile’s current path.
- The [image provider](../../src/ui/photoprovider.h) expects a source-model row in thumbnail URLs. Expose the current source row through the filtered model or resolve it from the photo path. Refresh the URL when the path or source-row mapping changes. Never use the grid delegate index as the provider’s source row. Preserve the current preview size and decode pipeline for this slice.

## 3. Wire navigation and restore state

- Keep one writable view-mode property in [Main.qml](../../src/ui/Main.qml). Add a Library action and show either the grid or the existing detail editor. Release hidden grid or filmstrip thumbnail requests on switching. Preserve existing crop, catalog transfer, and keyboard guards.
- Track the grid focus by stored photo path for the active catalog session. When opening a tile, resolve its source row at activation and use the existing backend selection path. Keep the folder key and vertical scroll position when entering detail. On return to the grid, restore the folder, then the viewport and focus once the model and layout are ready. Clamp the scroll position if the view size or content has changed. A restore or catalog replacement must drop stale state for missing paths and folders.
- Keep grid focus and selected editor photo distinct. Moving across tiles with the keyboard should load visible thumbnails without scheduling a full editor preview for each focus change. Opening the tile commits that photo as the editor selection.

## Tests required for this slice

| Check | Pass condition |
| --- | --- |
| Folder derivation and live updates | A temporary catalog with duplicate folder names, spaces, Unicode, and an offline original shows the correct groups. Incremental import updates the choices. Loading or restoring a compatible catalog works without a schema upgrade for the grid. |
| Filtered selection | Put the first item in the filtered grid at a different row in the source model. Open it by keyboard and verify the detail view displays that exact photo. Verify the thumbnail also belongs to that photo. |
| Round-trip navigation | Scroll past the first screen, open a photo, then return. The same folder, focused photo and viewport position are restored within a small layout tolerance. Verify catalog replacement handles a missing selection safely. |
| Visible demand | Use a synthetic library of at least 1,000 entries across multiple folders. Record catalog size, visible rows, and observed queued or decoded requests while rapidly scrolling and switching filters. Requests should follow visible tiles, stale results must not appear on recycled tiles, and hidden views should release their requests. Record responsiveness on the test machine. |
| Desktop verification | Run `bin/test` and exercise the real QML window with temporary image fixtures. Inspect compact and normal layouts, keyboard focus, long folder names and right-to-left rendering. Record GitHub Actions results for the exact PR head before review. |

Get a fresh review of the tested commit before merging. Record the result in the handoff. Subsequent work on detail zoom should define 1:1 in source-image pixels and test fit, pan, resize, and return to the original grid viewport.
