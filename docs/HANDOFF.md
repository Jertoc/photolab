# Photo Lab development handoff

Read this when joining the project, resuming work, or switching agents. [AGENTS.md](../AGENTS.md) contains repository instructions. GitHub issues and pull requests hold live work status. Update this page after a significant session, with enough evidence for the next agent to continue.

## Current checkpoint

| Item | Verified state |
| --- | --- |
| Snapshot | December 9, 2026. GitHub `main` is `4916cc0`, the merge of catalog recovery. |
| Current documentation work | Local branch `docs/multi-agent-handoff`, based on `4916cc0`. The starting working tree was clean. Six docs/instruction files now await maintainer approval for a single local checkpoint commit. |
| Catalog work | [Issue #4](https://github.com/Jertoc/photolab/issues/4) is closed. Persistence [PR #45](https://github.com/Jertoc/photolab/pull/45) and backup/recovery [PR #46](https://github.com/Jertoc/photolab/pull/46) are merged. |
| Separate local work | `docs/architecture-audit` ends at `3766400`. It contains an earlier audit and an approved direction for catalog recovery. Review it as a separate docs change and reconcile overlapping README or instruction updates if bringing it forward. |
| Verification | Backup/recovery passed [GitHub Actions at `0ff81f7`](https://github.com/Jertoc/photolab/actions/runs/48399391063). `bin/test` passed locally on merged main for this handoff. The CLI empty-output bug was reproduced with the checked-in AVIF fixture. |

## Completed

- Native file import, filmstrip and original preview, global Develop and Effects controls, crop and rotation, and session undo/redo.
- JPEG/PNG export, AVIF and supported RAW import, and CLI check/export with JSON output. The desktop and CLI share the renderer.
- A local SQLite catalog saves photo references, import order, selection, and the current edit recipe. Backups validate before restore. Recovery preserves the previous catalog and companion files and protects live catalogs and existing journals.
- Arch-based pull request CI, issue and pull request templates, and the seven-stage development workflow. [Roadmap tracker](https://github.com/Jertoc/photolab/issues/43)

## Unfinished work and known issues

- **Next recommended feature:** Plan [issue #5, Library grid, folder browsing, and scalable previews](https://github.com/Jertoc/photolab/issues/5). Start by measuring current decode and thumbnail behavior on a representative fixture set. Propose a small grid/detail slice, a bounded cache strategy, and measurable acceptance criteria. Check for an active implementer or PR and get approval before building.
- **Confirmed CLI bug:** `photolab export INPUT "" --json` returns success and reports the input path without creating an export. File or confirm a separate bug issue and add a small regression test before changing the parser.
- **Catalog limitations:** Undo history is session-local, and backups contain catalog data and edit recipes. General relinking and offline originals are tracked in [issue #6](https://github.com/Jertoc/photolab/issues/6). A second GUI process cannot take the same catalog lock. Photo Lab does not yet forward file-open requests to the first window.
- **Performance and fidelity risks:** Thumbnail work can decode entire source files, and some preview rendering runs on the UI thread. The current renderer works in 8-bit sRGB. Profile performance before redesigning the preview scheduler, and get approval before changing recipe compatibility or color behavior. [Full feature backlog](roadmap.md)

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
