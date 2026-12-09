# Photo Lab development handoff

Read this when joining the project, resuming work, or switching agents. [AGENTS.md](../AGENTS.md) contains repository instructions. GitHub issues and pull requests hold live work status. Update this page after a significant session, with enough evidence for the next agent to continue.

## Current checkpoint

| Item | Verified state |
| --- | --- |
| Snapshot | December 9, 2026. GitHub `main` was verified at `4185a0f` during the issue #6 review. [Preview PR #48](https://github.com/Jertoc/photolab/pull/48) is merged. |
| Current checkpoint work | `feature/6-import-workflow` at `8fa4833`. Completed catalog schema changes for folder tracking (issue #5 foundation). Unstaged local modifications: `src/editor/catalog.cpp`, `src/editor/catalog.h`, `src/editor/backend.cpp`. Build and tests pass. |
| Catalog work | [Issue #4](https://github.com/Jertoc/photolab/issues/4) is closed. Persistence [PR #45](https://github.com/Jertoc/photolab/pull/45) and backup/recovery [PR #46](https://github.com/Jertoc/photolab/pull/46) are merged. **Issue #5 foundation:** Added `folder` column to photos table (schema v3), with backward-compatible migration for existing catalogs. See details below. |
| Separate local work | `docs/architecture-audit` ends at `3766400`. It contains an earlier audit and an approved direction for catalog recovery. Review it as a separate docs change and reconcile overlapping README or instruction updates if bringing it forward. |
| Verification | Backup/recovery passed [GitHub Actions at `0ff81f7`](https://github.com/Jertoc/photolab/actions/runs/48399391063). `bin/test` passed locally on the feature branch, including a QML filmstrip scroll test and tests for progressive import, cache eviction, and canceled thumbnail requests. A fresh review found no blockers at `e31e342`, and [Arch CI passed for that head](https://github.com/Jertoc/photolab/actions/runs/48406236289). The CLI empty-output bug was reproduced with the checked-in AVIF fixture. **New:** Schema changes (folder column, migration) build successfully; all 27 tests pass. |

## Completed

- Native file import, filmstrip and original preview, global Develop and Effects controls, crop and rotation, and session undo/redo.
- JPEG/PNG export, AVIF and supported RAW import, and CLI check/export with JSON output. The desktop and CLI share the renderer.
- A local SQLite catalog saves photo references, import order, selection, and the current edit recipe. Backups validate before restore. Recovery preserves the previous catalog and companion files and protects live catalogs and existing journals.
- Arch-based pull request CI, issue and pull request templates, and the seven-stage development workflow. [Roadmap tracker](https://github.com/Jertoc/photolab/issues/43)

- The first valid photo becomes editable while import continues. The filmstrip requests thumbnails for visible photos, and the backend keeps them in a 64 MiB cache.

### Issue #5 library grid foundation (catalog folder tracking)

Added `folder` column to the photos table in SQLite catalog:
- **Schema migration:** Added `folder TEXT NOT NULL DEFAULT ''` column with index. Migration runs automatically when opening existing catalogs; older catalogs get default empty folder value. Schema version bumped to 3.
- **Storage path extraction:** When importing files, backend extracts canonical folder path using `QFileInfo(path).dir().absolutePath()` and stores it in the catalog.
- **Load/Save updates:** 
  - `loadCatalog()` SELECT now includes `folder` column
  - `saveCatalog()` INSERT/UPDATE includes folder with empty string for edits
  - `m_pendingChanges` struct now includes folder field (empty for edits, set on import)
- **Backward compatibility:** Existing catalogs without the column get added via migration. Old records load with empty folder until re-imported.

Files changed: `src/editor/catalog.cpp`, `src/editor/catalog.h`, `src/editor/backend.cpp`.

**Build status:** Compiles successfully. All 27 unit tests pass on clean build from scratch.

## Issue #6 recovery

The previous prototype failed QML startup, decoded whole imports on the UI thread, and could save proposed filenames that had no corresponding file. The recovery restores the progressive reference importer from main and uses a QML confirmation dialog for the complete native picker selection. Reference import skips previously cataloged canonical paths, and drag-and-drop and command-line file opening still reach the same importer. The duplicate-finder prototype remains outside the app build.

`bin/test` passed after the recovery. The window test canceled one picker selection, then confirmed and imported all 18 files in another. The original-protection and progressive-import tests passed, and the rebuilt app opened the checked-in AVIF offscreen. The pre-repair working-tree patch and removed dialog prototype are in `/tmp/photolab-import-before-repair.lfLN9X` for this session.

## Unfinished work and known issues

- **Next task:** Commit catalog schema changes (folder tracking) to complete the foundation for library grid view in issue #5. After committing, proceed with library grid UI implementation: create grid component with folder filtering, wire navigation between detail view and library view.
- **Library work:** Complete grid and folder browsing slice of [issue #5](https://github.com/Jertoc/photolab/issues/5) after schema migration is committed. Fit and 1:1 zoom are a later slice.
- **Confirmed CLI bug:** `photolab export INPUT "" --json` returns success and reports the input path without creating an export. File or confirm a separate bug issue and add a small regression test before changing the parser.
- **Catalog limitations:** Undo history is session-local, and backups contain catalog data and edit recipes. General relinking and offline originals are tracked in [issue #6](https://github.com/Jertoc/photolab/issues/6). A second GUI process cannot take the same catalog lock. Photo Lab does not yet forward file-open requests to the first window.
- **Performance and fidelity risks:** Thumbnail work can decode entire source files, and some preview rendering runs on the UI thread. The current renderer works in 8-bit sRGB. Profile performance before redesigning the preview scheduler, and get approval before changing recipe compatibility or color behavior. [Full feature backlog](roadmap.md)

## Preview benchmark

In one headless run per version using the same 80 synthetic JPEGs at 12–24 MP, time to the first editable photo during import went from 3,803 ms to 79 ms. Peak import memory went from 479 MiB to 254 MiB. On reopen, time to the first editable photo went from 75 ms to 99 ms and peak memory went from 172 MiB to 247 MiB. The original version loaded all 80 thumbnails, while the updated probe requested eight. These figures describe that workload and measure backend readiness.

## Architecture and environment

| Area | Where to look |
| --- | --- |
| App and CLI | [`src/app/`](../src/app/main.cpp) wires together the Qt desktop and headless CLI. |
| Editor and storage | [`src/editor/`](../src/editor/backend.cpp) owns photo state, asynchronous tasks, undo, catalog and recovery. |
| Imaging | [`src/imaging/`](../src/imaging/develop.cpp) contains decoding, the shared tone/rotation → crop → effects pipeline, and file writing. |
| UI and Linux | [`src/ui/`](../src/ui/Main.qml) is Qt Quick/QML with Material controls and JSON translations. [`src/platform/`](../src/platform/portalfilepicker.cpp) handles the Linux file picker and Omarchy theme, language, and Hyprland integration. |
| Build dependencies | C++17 compiler, CMake (declared minimum 3.21), pkgconf, Qt 6 including Qt Quick and Qt SQL/QSQLITE, LibRaw, and libavif 1.3 or newer. The native chooser uses XDG Desktop Portal. The [Arch CI workflow](../.github/workflows/test.yml) lists the packages used in CI. |

```sh
bin/build
bin/test
bin/test -V
omarchy agent look app -- ./build/photolab
```

`bin/test` builds and runs CTest offscreen. Qt and the test suite use local sockets. Run tests against temporary catalogs and sample images. Installing a reviewed build into the launcher is a separate action using `cmake --install build --prefix ~/.local`. [Architecture details](architecture.md)

## Update this handoff

Keep the snapshot practical. After significant work, update the issue and PR, branch and SHA, completed work, unresolved decisions, and the next concrete action. List unstaged or staged files and who owns them if work is in progress. Record test commands and what passed or remains unverified. Keep durable decisions in [project memory](project-memory.md) and use the handoff for the current session state. Keep photos, catalog contents, credentials, and unrelated debug logs out of this file.
