# Photo Lab development handoff

Read this when joining the project, resuming work, or switching agents. [AGENTS.md](../AGENTS.md) contains repository instructions. GitHub issues and pull requests hold live work status. Update this page after a significant session, with enough evidence for the next agent to continue.

## Current checkpoint

| Item | Verified state |
| --- | --- |
| Snapshot | `origin/main` was at `d81d9d5` on December 14, 2026, after [PR #214](https://github.com/Jertoc/photolab/pull/214) merged (issue #22 slice 3, range masks), [PR #213](https://github.com/Jertoc/photolab/pull/213) at `4848193` (issue #22 slice 2, the feathered brush), [PR #212](https://github.com/Jertoc/photolab/pull/212) at `2f25c70` (issue #22, export refusal for masks from a newer Photo Lab), and [PR #211](https://github.com/Jertoc/photolab/pull/211) at `a102ff6` (issue #22 slice 1, gradient masks). Before it, [PR #207](https://github.com/Jertoc/photolab/pull/207) merged at `4782d5e` (issue #18 slice 3, lens profiles; head `3e3a7b6`). The maintainer closed issue #18 the same day after checking the profiles on real photos. Issues #4 through #20, #129, #130, #144, #173, #177, and #180 are closed, among others. The local app runs `6b15746` (catalog schema 9), deployed at the maintainer's request after [PR #179](https://github.com/Jertoc/photolab/pull/179); the #144, #18, #19, and #20 work isn't deployed. |
| Merge gate | `bin/finish-pr` requires a head that contains the reviewed `main` and counts only the Test workflow's Build and test job ([PR #66](https://github.com/Jertoc/photolab/pull/66)). Because the gate needs the reviewed `main`, the practice is that after each merge every other open PR merges the new `main`, passes CI again, and gets a quick re-review before its own merge. |
| Current issue | [Issue #22](https://github.com/Jertoc/photolab/issues/22) (local adjustments): slice 1, gradient masks, merged as [PR #211](https://github.com/Jertoc/photolab/pull/211) at `a102ff6`; the follow-up refusing export of photos with masks from a newer Photo Lab merged as [PR #212](https://github.com/Jertoc/photolab/pull/212) at `2f25c70`; slice 2, the feathered brush, merged as [PR #213](https://github.com/Jertoc/photolab/pull/213) at `4848193`; slice 3, color and luminance range masks, merged as [PR #214](https://github.com/Jertoc/photolab/pull/214) at `d81d9d5`; slice 4, add, subtract, and intersect, is committed locally on `feature/22-combine-masks` (from `d81d9d5`, worktree `photolab-combine`), not pushed, no PR; see its section. Before it, [issue #21](https://github.com/Jertoc/photolab/issues/21) (effects refinements and glow styles): glow styles merged as [PR #208](https://github.com/Jertoc/photolab/pull/208) at `4db050f`, and grain and vignette refinements as [PR #209](https://github.com/Jertoc/photolab/pull/209) at `8e4ff8c`; see the issue's section. Before it, [issue #18](https://github.com/Jertoc/photolab/issues/18) (lens profiles and optical corrections) closed on December 14, 2026 with PRs #204, #205, and #207, after the maintainer checked the profiles on real photos, and the app became English only in [PR #206](https://github.com/Jertoc/photolab/pull/206). [Issue #20](https://github.com/Jertoc/photolab/issues/20) (histogram, clipping, and scopes) closed with #200 and #201, and [issue #19](https://github.com/Jertoc/photolab/issues/19) (sharpening and noise reduction) with #197 and #198; see their sections. Before them, the maintainer closed [issue #144](https://github.com/Jertoc/photolab/issues/144) (camera and creative profiles); real camera RAWs, vendor DCPs, and vendor `.cube` files remain untried. [Issue #180](https://github.com/Jertoc/photolab/issues/180), the flaky signal-order test, is fixed by PR #195. Nothing since `6b15746` has been deployed. |
| Local environment | Exiv2 0.28 (`exiv2` on Arch) is a build dependency since #9; a machine without it fails at CMake. Since #10 slice 5, TIFF export needs qt6-imageformats at run time, and configuring the build needs libtiff, which the imaging library links since #131 to write DNG exports (the tests also decode TIFF with it). Since #18 slice 3, the build needs Lensfun (`lensfun`, 0.3.4 here), and lens profiles and their tests use the database it installs in `/usr/share/lensfun`. |
| Local work not on GitHub | `chore/delivery-tools` at `403d402` in the `photolab-delivery` worktree adds `bin/deploy-local`, `bin/pr-status`, `bin/test-ui`, and catalog and test changes. It is unpushed and its owner is unrecorded; the maintainer asked to leave it untouched. `docs/architecture-audit` at `3766400` holds an earlier audit; review it as a separate docs change if bringing it forward. |
| Stale install incident | The installed app was a 403d402 build (schema v4) while the live catalog was already v6, so it failed with "Unsupported catalog version 6". [Issue #99](https://github.com/Jertoc/photolab/issues/99) ports the delivery tools to main, embeds the commit in `photolab --version`, and makes `bin/deploy-local` refuse an older, diverged, or off-main build unless `--allow-older` is passed. |
| Agent permissions | The maintainer's local Claude Code settings allow the delivery loop without prompts: `bin/test`, `bin/build`, `bin/finish-pr`, read and create `gh` commands, and ordinary git branch work. Force pushes, pushes to `main`, and `gh pr merge` are denied, so merges go through `bin/finish-pr` only. These settings are local to the maintainer's machine, not part of the repository. |
| CI runner | Since [PR #203](https://github.com/Jertoc/photolab/pull/203) the Build and test job runs on the maintainer's self-hosted runner `jenham-razer-blade16` (`~/actions-runner`, started with `run.sh`), in the same `archlinux:latest` container, because the hosted Actions minutes ran out. The runner needs Docker; a PR's checks wait until the runner is online. PR #203 was merged with `gh pr merge` at the maintainer's request, without `bin/finish-pr` or a fresh review; CI passed on its head `1d72ab0`. |
| Verification | Each PR below passed `bin/test`, a fresh review recorded on the PR, and GitHub Actions before `bin/finish-pr` merged it. |

## Completed

- Native file import, filmstrip and original preview, global Develop and Effects controls, crop and rotation, and undo/redo (persistent since #16).
- JPEG/PNG export, AVIF and supported RAW import, and CLI check/export with JSON output. The desktop and CLI share the renderer.
- A local SQLite catalog saves photo references, import order, selection, and the current edit recipe. Backups validate before restore. Recovery preserves the previous catalog and companion files and protects live catalogs and existing journals.
- Arch-based pull request CI, issue and pull request templates, and the issue delivery workflow with `bin/finish-pr`. [Roadmap tracker](https://github.com/Jertoc/photolab/issues/43)

- The first valid photo becomes editable while import continues. The filmstrip requests thumbnails for visible photos, and the backend keeps them in a 64 MiB cache.

## Issue #5 verification

After the conflict resolution, `bin/test --repeat until-fail:3` passed all three runs. The merged window test covers the import confirmation and the grid, and uses Qt's index positioning after the deferred filter layout completes.

`bin/test` passed in 5.53 seconds on the separate worktree. The tests covered folder derivation, model reset, and a real QML grid with 1,000 imported PNGs. The UI test checked filtered selection against the selected photo's pixels, an untouched offscreen thumbnail, and restoration of scroll position and focus. The grid also passed `qmllint` and rendered at 750 × 540 and 1160 × 760 in the offscreen app. [GitHub Actions passed for the merged PR head `26de1aa`](https://github.com/Jertoc/photolab/actions/runs/48450771459/job/148826103078).

The detail view starts in Fit. The 1:1 mode reads the original and renders the current recipe off the UI thread. It keeps one detail render in flight, discards superseded results, and releases the full-resolution image in Fit or in the grid. The viewport maps image pixels to physical display pixels and pans within the image bounds. Escape returns from a grid-opened photo to the saved folder, tile, and scroll position. `bin/test --repeat until-fail:2` passed both runs. The offscreen window test uses a 1,600 × 1,200 source and checks native pixel sizing, rotation, original comparison, mouse drag, window resize, and the grid round trip. The same window test passed on Wayland with fractional scaling after switching to the window pixel ratio on Qt 6.11 and newer. A staged installation opened the AVIF fixture on Wayland with an isolated catalog. The full local suite and [GitHub Actions](https://github.com/Jertoc/photolab/actions/runs/48458762949) passed on merged main at `763c34a`.

## Issue #6 reference import verification

The import worker skips byte-identical files across paths using temporary, size-grouped SHA-256 fingerprints. The picker reports the skip count separately from unreadable files. The full suite passed twice with `bin/test --repeat until-fail:2`. The Wayland window test passed with 1,000 distinct photos and a renamed duplicate. It confirmed the status count and the grid round trip. Earlier Wayland runs exposed a dialog dismissal timeout and a focus-sensitive zoom comparison test. The passing test uses the Compare button for the zoom check and retains the existing Space shortcut check earlier in the test. [GitHub Actions passed](https://github.com/Jertoc/photolab/actions/runs/48460232982/job/148858452767) on `2aab4c1`. Fresh review requested a final candidate version check because its bytes could change while other originals were being hashed. The local correction performs that check before skipping a candidate or caching its fingerprint. `bin/test` passed after the correction. The fresh reviewer approved the correction and CI passed at `c9ef3eb` before PR #55 merged.

## Issue #6 cancellable copy import

Merged [PR #56](https://github.com/Jertoc/photolab/pull/56) follows the [copy-import plan](06-copy-import-plan.md). It covers a native destination choice, staged background copies with atomic no-overwrite publication, and cancellation. The catalog receives completed copies through the existing progressive import path. Cancellation removes the stage and preserves completed imports. Publication uses a no-replace rename. [PR #79](https://github.com/Jertoc/photolab/pull/79) later added a hard-link and exclusive-copy fallback, so destinations without `RENAME_NOREPLACE` or hard links, such as NFS and sshfs, also work. `bin/test --repeat until-fail:2` passed both runs. Tests covered destination collisions, repeated copy imports, catalog reopen, byte-for-byte preservation, cancellation during staging and after an earlier copy, and source removal before publication. The Wayland window test passed with the test picker providing the chosen destination. The native portal chooser opened in an isolated probe, and CI passed on the corrected copy-import head `4ae1337`. Automated window coverage uses a test picker. Fresh review found that a missing original’s catalog path could be reused by copy import, which would make the offline entry point at unrelated content and make the new row fail to save. The corrections reserve existing catalog paths and their case and Unicode aliases through filename selection. Regression tests check that the old path stays missing and the suffixed copy survives reopening, with both the same filename and a case alias. The full local suite passed after the correction.

## Issue #6 folder import and relinking

[Folder import](06-folder-import-plan.md) lets users choose a card or folder, select nested candidates, and reference or copy the selected files. Copy mode has an optional filename prefix. [Offline previews and relinking](06-offline-originals-plan.md) covers local caching, verified replacement without schema changes, and preservation of the catalog identity and recipe. The closing [PR #59](https://github.com/Jertoc/photolab/pull/59) includes fixes from independent review for cache ownership, saved-path identity matching, the offline preview binding, and exiting Crop when the source disappears. The full local suite and focused Wayland window test passed, including selective import, live disconnect during Crop, cached display, and verified relink.

## Issue #6 recovery

The follow-up on `fix/offline-original-fingerprint` starts from merged main at `53d76cc`. Preview eviction keeps the source fingerprint in the existing cache record. The regression test exercises eviction, rejection of a replacement with the same dimensions at the saved path, blocked export, and verified relinking. `bin/test -V` passed all 42 local checks. The fix merged in [PR #60](https://github.com/Jertoc/photolab/pull/60). Preview records removed by earlier versions still have no fingerprint to verify.

The catalog fix on `feature/6-import-workflow` repairs both defects identified in the issue #5 plan review. Version 2 catalogs proceed directly to the folder migration, and recipe saves preserve the stored folder. `bin/test -V` passed all 29 checks, including upgrades from versions 1 and 2 and folder retention after saving an edit.

The previous prototype failed QML startup, decoded whole imports on the UI thread, and could save proposed filenames that had no corresponding file. The recovery restores the progressive reference importer from main and uses a QML confirmation dialog for the complete native picker selection. Reference import skips previously cataloged canonical paths, and drag-and-drop and command-line file opening still reach the same importer.

`bin/test` passed after the recovery. The window test canceled one picker selection, then confirmed and imported all 18 files in another. The original-protection and progressive-import tests passed, and the rebuilt app opened the checked-in AVIF offscreen.

## Issue #7 keyboard culling

The first slice on `feature/7-keyboard-culling` starts from `52da644`. The approved catalog v4 migration adds neutral defaults for rating, flag, and color label. They travel with the existing photo ID in saves, backups, and relinks. The filtered library grid applies culling to its focused tile. The flag appears first in a width-bounded metadata line that elides overflow. All 43 checks passed with `bin/test -V`, covering v1–v3 catalog upgrades, focused grid shortcuts, label containment, persistence after reopening, and relinking. The focused Wayland window test also passed after switching the filmstrip test to Qt item positioning. A fresh review against `52da644` found no blockers. The installed build contains this slice. Compare and survey are later slices of issue #7.

## Issue #7 compare and survey

The compare and survey slice starts from merged main at `d8f9f8b`. Mark photos in the library with Space or the toolbar. Compare uses two independent source previews with a shared zoom and normalized center. Survey keeps marked paths in order and removes references without changing the catalog or originals. Review marks last for the current session. Catalog ratings, flags, and color labels remain persistent. All 43 offscreen checks and the focused Wayland window test passed. The window test verifies normalized zoom and pan with different aspect ratios, removing a photo from a three-photo survey, and preserving the catalog and original files.

## Issue #8 manual albums

The first issue #8 slice starts from merged main at `c795f5b`. The approved catalog v5 migration adds ordered albums and memberships keyed by photo ID. The library can create and browse albums, add an existing photo to multiple albums, and remove a membership. Press B on a focused tile to toggle its Quick Collection membership. Album data travels through restart, backup, restore, and relinking. All 46 offscreen checks and the focused Wayland album test passed. The albums slice uses temporary catalogs for verification and leaves the installed app on issue #7.

## Issue #8 library search and sorting

The library controls start from merged main at `64073d1`. Filename search and minimum rating, flag, and color filters compose with the active folder or album. Sorting supports library order, newest import, filename, and highest rating. These controls last for the current session, and culling changes update them immediately. This slice keeps catalog v5. All 47 offscreen checks and the focused Wayland library test passed.

## Issue #8 stacks and smart collections

The last slice starts from merged main at `73edbcc`. The approved v6 migration preserves manual albums and adds persistent stacks and typed smart collection rules. Stacks group marked photos in unfiltered All Photos under Library order. Other views show matching photos individually. Smart collections watch live filename and culling metadata. Stack membership and rules survive restart and catalog restore. All 49 offscreen checks and the two relevant Wayland window flows passed. A fresh review found that marking photos out of library order made a later photo the cover; the fix sorts stack members by library order and the test marks in reverse. The v6 migration and the move of keyword rules to #9 were approved on [issue #8](https://github.com/Jertoc/photolab/issues/8#issuecomment-7587376018). PR #65 merged at `0466c99` and closed #8.

## Issue #9 metadata, keywords, and sidecars

Progress on the approved 7-slice plan: slice 1, the Exiv2 dependency, merged as [PR #103](https://github.com/Jertoc/photolab/pull/103) at `63748e6`. Slice 2, on `feature/9-read-source-metadata`, adds `readSourceMetadata` (capture time with a UTC offset that is never guessed, camera, lens, exposure, and GPS), test photos stamped by Exiv2 at test time, and a `metadata` object in `photolab check`, with the location only behind `--include-location`. Exiv2 isn't installed on the development machine, so slice 2's tests ran only in CI. Slice 2 merged as [PR #106](https://github.com/Jertoc/photolab/pull/106) at `0215877`.

Slice 3, on `feature/9-catalog-v7` from `0215877`, adds catalog schema v7: `photo_metadata`, `keywords`, `photo_keywords`, and `source_metadata` (see [Catalog metadata](architecture.md#catalog-metadata)), with `PhotoMetadata` and `SourceMetadataRecord` on `CatalogPhoto` as optionals that leave stored rows alone when unset. It also fixes the migration's v6 block, which had no `version < 6` guard and would have failed on a v6 catalog ("duplicate column name: kind") once the schema moved past 6. Tests cover migration from v1–v6, a v7 round trip, nullopt saves through every app save path (edit, culling, album, import, backup and restore, relink), cascading deletes, invalid rows, backup and restore, refusal of a v8 catalog, and `deploy-local`'s pre-v7 snapshot. Review follow-ups from slice 2 are included: the truncated-EXIF test now cuts throughout a real EXIF segment, new tests cover an all-zero date, NUL- and space-padded text, a latitude past 90°, and an offset written "+0530" (left unset), and `photolab check` prints a sub-second exposure as 1/N only when it is within 1% of one ("0.6 s" otherwise). Without Exiv2 locally, the catalog, editor, and signal suites ran against a scratch build without the metadata library; the metadata and CLI tests ran only in CI. The first review of PR #107 asked for two changes, made in a follow-up commit. The reader and the catalog now share the ranges in `src/metadata/limits.h`, so a corrupt EXIF value reads as missing instead of failing a batch save. Keywords are now unique by a case-folded NFC `name_key`, because SQLite's NOCASE folds only ASCII.

Slice 4, on `feature/9-info-panel` from `f007618`, adds `MetadataController` (see [Photo metadata in the editor](architecture.md#photo-metadata-in-the-editor)) and an Info tab in the adjustment panel (`MetadataPanel.qml`): a read-only grid of capture time with its UTC offset or "time zone unknown", camera, lens, focal length, aperture, shutter, and ISO; "Location recorded" with a "Show location" action, never the coordinates by default; and editable title, caption, creator, copyright, and capture-time override fields with accessible names, in English, Danish, and Arabic. Import now caches each photo's source metadata, older photos are read lazily on a worker when their original next loads, and accepting a changed original reads and saves it again in the same transfer. The signal recorder gained `metadata-select` and `metadata-edit`; the fixture diff only adds those two lines. Exiv2 0.28.9 became available locally during this slice, so `bin/test` ran locally as well as in CI. **Manual desktop check needed:** open the Info tab on a real camera JPEG and RAW, check the grid, reveal and hide the location, edit each field and restart to see it persist, and try an invalid capture time. The first review of PR #108 found that a source read finishing during a backup or restore was queued with the photo's whole record and could be written into the restored catalog; reads now wait for the transfer to end and are dropped after a restore, and a restore clears queued changes. The existing edit, culling, album, selection, and import paths were checked and can't queue during a transfer (they check `transfer()` or `writable()`, the drag gate holds transfers back, and a failed save blocks restore). Typed but uncommitted Info text is now saved to the photo it was typed for when the selection changes, and a refused save shows its real reason. Slice 4 merged as [PR #108](https://github.com/Jertoc/photolab/pull/108) at `b8ef70b`.

Slice 5, on `feature/9-keywords` from `b8ef70b`, adds keyword editing and the smart-collection keyword rule (see [Photo metadata in the editor](architecture.md#photo-metadata-in-the-editor) and [Catalog metadata](architecture.md#catalog-metadata)). `MetadataController` and `Backend` gained `addKeyword` (comma-separated), `removeKeyword`, `keywordSuggestions`, and `keywords`; `KeywordEditor.qml` in the Info tab shows keyboard-reachable chips and a field with suggestions, in English, Danish, and Arabic. `LibraryFilter::keywords` is an optional AND rule by `name_key`, wired through smart collection create and open and a keyword field in the library filters, and it re-filters live when a photo's keywords change. **The acceptance criterion "A saved smart collection rule can match a keyword and responds when that keyword changes" is met**: `retainsStacksAndReactiveSmartRulesAcrossRestore` saves a keyword rule, shows it stop and start matching as the keyword is removed and re-added, and checks the same after a backup and restore. The slice-4 review follow-up is fixed: text refused during a restore was kept in the Info tab and could later be committed to the same photo id in the restored catalog; the panel now discards uncommitted text on `catalogRestored` (UI test in `windowShowsTheInfoTab`). The signal recorder gained `keyword-edit`; the fixture diff only adds that line. **Manual desktop check needed:** add, complete, and remove keywords with the keyboard and mouse on Wayland, and save and reopen a keyword smart collection. Slice 6, reading sidecars on import, is next.

Slice 6, on `feature/9-sidecar-import` from `80f7ab2`, reads XMP sidecars on import (see [Sidecars on import](architecture.md#sidecars-on-import)). `readSidecar` in `src/metadata` reads at most 8 MiB without following symlinks and parses with `XmpParser::decode`; `SidecarFinder` in the editor finds `<basename>.xmp`, then `<name.ext>.xmp`, by exact name, and seeds the new photo's title, caption, creator, copyright, keywords, a differing capture time, and the sidecar's hash, size, and modification time. Unreadable sidecars and differing pairs are reported through a new `importSidecarNotes` signal and the status line; the Info tab shows "Read from sidecar <name>", "Sidecar unreadable", or "No sidecar", and nothing when a reloaded photo has no recorded stamp. Review fixes: no claim without a stamp, `lstat` before opening a sidecar (a FIFO is refused unopened), and keyword spellings gathered once per import. Nothing is written beside originals: the editor tests compare every file in the photo folder, bytes and nanosecond modification times, before and after import, including a symlink's target. The signal recorder gained `sidecar-import` and `sidecar-select`; the fixture diff only adds those two lines. Decisions recorded in project memory: case variants are ignored, symlinks are not followed, `lr:hierarchicalSubject` is ignored, and `xmp:Rating` is never imported. **For slice 7:** when only darktable's `<name.ext>.xmp` exists, its stamp is recorded, but Photo Lab writes `<basename>.xmp`; the write's conflict check must compare against the file it is about to replace, not assume the recorded stamp belongs to it. After a reload the Info tab can't name the sidecar, since the name isn't stored. **Manual desktop check needed:** import a real Lightroom or Capture One sidecar beside a RAW+JPEG pair and check the Info tab and the status line on Wayland.

Slice 7 is split in two PRs for review. Slice 7a, on `feature/9-sidecar-write` from `556885e`, writes sidecars (see [Writing sidecars](architecture.md#writing-sidecars)). `mergeSidecar` in `src/metadata` merges the catalog's fields into the existing XMP in memory, `writeSidecarFile` in `src/editor/sidecarwrite` checks, stages, and publishes or compare-and-swaps the file, and `MetadataController` gained `writeSidecar`, `overwriteSidecar`, and `loadSidecar`, forwarded by `Backend`. The Info tab has a "Write metadata to sidecar" button, "Written to sidecar <name>" in the status line, a conflict banner with "Load from sidecar" and "Overwrite sidecar" behind a second confirmation, and refusal messages, in English, Danish, and Arabic with accessible names. The slice-6 note is handled: the conflict check hashes the file about to be replaced, so a stamp recorded from darktable's `<name.ext>.xmp` never authorizes replacing a `<basename>.xmp`. Tests cover the acceptance criterion (a keyword and caption round-trip through a sidecar and a fresh import, an unknown field survives, a conflict writes nothing, and the original's bytes and modification time are unchanged), the darktable case, a RAW+JPEG pair, a last-moment change caught by the compare-and-swap, a sidecar appearing during a new write, mode preservation, and refusal of a symlink, FIFO, folder, hard link to the original, oversize file, and malformed XML. The signal recorder gained `sidecar-write`, `sidecar-conflict`, and `sidecar-load`; the fixture diff only adds those three lines. `bin/test` passed locally (9/9). **Manual desktop check needed:** write, conflict, load, and overwrite a sidecar from the Info tab on Wayland with a real Lightroom sidecar beside a RAW+JPEG pair, and open the result in Lightroom or darktable. The first review of PR #111 (head `36243bb`) asked for three changes, made in a follow-up commit. A half-confirmed overwrite no longer carries over to another photo in conflict: it resets on photo change and restore, with a window test. Write errors capture `errno` right after the failing call. A sidecar the user can't write, such as mode 0444, is refused as `readOnlyFile`, a safety default the maintainer can revisit. **Known follow-ups, accepted for now:**
- The instant between the compare-and-swap re-hash and the rename.
- "Load from sidecar" has no confirmation.
- `setLangAlt` keeps other languages when the title had no `x-default`.
- Case-duplicate `dc:subject` items are rewritten. (Fixed in PR #119: the file's spellings are kept.)
- A temp file is left behind after a crash. (Fixed in PR #119: an hour-old stage is swept on the first write into the folder in a session.)
- `syncFolder` errors are ignored.
- A creator name containing "; " is split into two names on write.
- A rewrite drops the file's XML comments, its `xpacket` wrapper, and `x:xmptk`. (The wrapper is kept since PR #120; the rest is accepted by maintainer decision, recorded on #114.)
- Several `rdf:about` subjects are merged into one.
- The merged output can grow past the 8 MiB read limit.
- The `foo.jpg.jpg` file and darktable's `foo.jpg.xmp` name can collide.

The re-review of head `9fc880f` asked for three more changes, made in a further commit. Well-formed XML that isn't shaped like XMP, which Exiv2 decodes as empty XMP without an error, is now refused by `readSidecar` and `mergeSidecar`: import reports it unreadable, and write and overwrite refuse it as malformed and leave it unchanged. Running as root, a sidecar with no write bits is refused. A replacement keeps only the `0777` permission bits.

The third review, of head `0675fc0`, found more XMP that Exiv2 decodes only in part. These shapes passed the check: the RDF namespace under another prefix or as the default namespace, and content beside `rdf:RDF` in `x:xmpmeta` (custom elements, a second `rdf:RDF`, a loose `rdf:Description`, an `x:extra` sibling, a processing instruction). The fix has two parts:
- **Stricter shape check.** It now walks the whole document and requires the literal `rdf` prefix.
- **Loss guard.** A general backstop compares every text and attribute value of the original with Exiv2's unchanged re-encoding, and refuses the file if any is missing.

Shared fixtures in `tests/metadata_fixtures` list every shape, including one only the guard catches (an `rdf:datatype` qualifier). Metadata and editor tests show each is unreadable on import, refused for write and overwrite, and left byte for byte unchanged. The overwrite confirmation now says "any capture time override" instead of "capture time".

The fourth review, of head `51b88c4`, found that the value-only guard missed namespace and structure changes. Exiv2's process-wide registry kept a file's prefix bindings, so reading a file that rebinds `crs` made the next Lightroom write use the wrong URI. One prefix bound to two URIs, a URI without a trailing `/` or `#`, `rdf:nodeID` structs, and `rdf:resource` also passed. The fix:
- **Registry reset.** Every decode, and the encode that follows, runs under a lock from `Exiv2::XmpProperties::unregisterNs()`.
- **Structural guard.** It compares multisets of normalized RDF statements (property path and namespace URIs exactly, `xml:lang`, value; attribute and element forms, `rdf:Description` and `parseType="Resource"` treated alike; `Seq` positions kept). It refuses `rdf:nodeID` and `rdf:resource` outright, and runs again on the merged output, where only managed properties and pruned hierarchy entries may change.
- **Compare-and-swap.** The hash just before the rename reads the bytes without parsing them.

Tests cover a poisoning file followed by a Lightroom write, each new shape refused and left byte for byte unchanged, and realistic Lightroom (masks, Look), darktable (history), digiKam (regions), Capture One or Bridge (several descriptions), Exiv2, and Photo Lab output reading and merging.

**Maintainer decision (December 10, 2026):** a write that removes keywords also prunes the matching `lr:hierarchicalSubject` leaves, matched by `keywordKey`; ancestors stay, nothing is added, an emptied hierarchy is removed, and the overwrite confirmation says so in en, da, and ar. The merged-output guard permits exactly the pruned entries. A hierarchy stored as a `Seq` is refused when pruning would move entries. Tests cover pruning, case-insensitive matching, a write that removes nothing, and a non-pruned change being refused.

More follow-ups from the fourth review:
- A crafted file can make Exiv2's decode cost grow quadratically; the 8 MiB limit bounds it but doesn't make it cheap.
- The write runs on the UI thread; move it off if large sidecars or slow folders make it noticeable. (Fixed in PR #118.)
- `rdf:about` values are dropped by a rewrite (the guard ignores them); `rdf:ID` is now refused. (Accepted by maintainer decision, recorded on #114.)
- A replaced sidecar takes the writer's owner and group, as any rename does. (Fixed in PR #119 where the system allows it.)
- `keywordFold` in `src/metadata` repeats the editor's `keywordKey` rule, since the metadata module doesn't depend on the editor; an editor test checks they agree on tricky inputs.

The fifth review, of head `92d7a65`, found data loss in the managed properties. A `dc:subject` or `dc:creator` item with a qualifier or an `xml:lang` makes Exiv2 hold the array as separate keys with the text `type="Bag"` at its head. Import seeded that text as a keyword, removing it and writing dropped every keyword, and an added keyword was reported written but never reached the file. The fix:
- **Managed forms.** On read and merge, each managed property must have its expected Exiv2 type with nothing nested under it, or the file is refused; the reader never takes an array head's `type=...` text as a value.
- **Checked output.** The second guard no longer skips the managed properties. Each rewritten property must hold exactly the planned statements, the rest must be kept, and the merged file must decode with every read check and read back as the catalog's values.
- **Lock.** `readSourceMetadata` takes the same lock around `readMetadata`, so a registry reset can't free entries during a worker's decode. Source-metadata reads are now serialized; revisit if import slows.
- **Reason.** Unsafe refusals are `cantMergeSafely` ("Not written: the sidecar holds content Photo Lab can't keep safely.", en, da, ar), not `malformed`.
- **Language tags.** `xml:lang` compares without case, and a new title replaces an `X-Default` entry.

Tests cover qualified and `xml:lang` items in `dc:subject` and `dc:creator` (import unreadable with nothing seeded; write, overwrite, and load refused with the file unchanged), merged output reading back as the catalog's values, language-tag case, the new UI message, and `keywordFold` against `keywordKey`. A file rebinding `photoshop` is now refused when a capture time would be written into it.

Follow-ups from the fifth review:
- The guard ignores whitespace-only differences in values and empty containers (an empty `rdf:Bag` that disappears is not counted as a loss).
- Exiv2's output can carry a redundant `xmlns:xml` declaration; it is cosmetic.

The sixth review, of head `2728957`, found attributes on `x:xmpmeta` (a property such as `foo:global`, or `xml:lang`) silently dropped by a write reported as Written, since the guard started at `rdf:RDF`. The guard now refuses, as `cantMergeSafely`, any `x:xmpmeta` attribute but `x:xmptk` and `x:xaptk`, any attribute on `rdf:RDF` or an array element, `rdf:ID` anywhere, and processing instructions other than `xpacket` before or after the root. Each is in the shared fixture, so metadata, editor, and UI tests show it refused and left byte for byte unchanged; an attribute on an array turned out to be refused by Exiv2's decode already, so it stays `malformed`. Lightroom and Bridge `xpacket` wrappers still pass.

Follow-ups from the sixth review:
- The guard can't see struct fields moving between `Bag` or `Alt` items, or a reordering within a non-language `Alt` (theoretical).
- Non-standard managed shapes are now refused on import as well as on write: a simple-text `dc:description` or `dc:rights`, a `dc:title` `Alt` without `xml:lang`, a `Seq` `dc:subject` (refused by the guard, since a merge rewrites it as a `Bag`), and a simple-text `lr:hierarchicalSubject`.
- The write runs on the UI thread and shares the registry lock with source-metadata reads, so it can wait behind an import's reads. (Fixed in PR #118: it runs on a worker.)
- A creator written as "A ; B" is normalized to "A; B" on write.
- darktable's `2023:05:01 12:00:00` date format in `exif:DateTimeOriginal` isn't read on import. (Fixed in PR #116.)

The seventh review, of head `5bb2d6f`, was Ready, and PR #111 merged as `fcfdf07`. Two of its nits were fixed in [PR #112](https://github.com/Jertoc/photolab/pull/112) (`fix/9-sidecar-followups`, merged as `3946649`), so they are no longer follow-ups:
- The legacy `<?adobe-xap-filters esc="CRLF"?>` instruction of older Adobe toolkits and Photo Mechanic is allowed before the root, as `xpacket` is, and still refused after it. A Photo Mechanic sample (with `xpacket`, an "XMP toolkit 2.9.1" `x:xmptk`, an `iX` namespace, and uuid subjects) joins the realistic fixtures and reads and merges.
- The text-field cleaners remove U+FFFE, U+FFFF, and lone surrogates from every field and keyword, and the caption drops control characters other than tab and line breaks, so a sidecar write is never refused with "can't keep safely" for them.

Remaining from that review: `x:xapmeta` roots are refused as malformed (safe; predates 7a). (Fixed in PR #116.)

Slice 7b, on `feature/9-export-metadata` from `3946649`, embeds metadata on export (see [Metadata on export](architecture.md#metadata-on-export)). `embedMetadata` in `src/metadata` adds XMP `dc:title`, `dc:description`, `dc:rights`, `dc:creator`, `dc:subject`, and the capture time, and EXIF `Orientation` 1, the capture date, and GPS only with "Include location", to the encoded bytes in memory, under the metadata lock, and reads them back before returning. `photo_io` gained `encodePhotoBytes` and `writePhotoBytes`, which share `writePhoto`'s replace and no-replace paths; `src/editor/exportfile` composes them (`writeExport`), and calls `writePhoto` when no metadata is asked for. Every export encodes a copy of the image without its `QImage` text, so a source's PNG text chunks, XMP, EXIF raw profile, or comment never reach it, with the metadata on or off, and `embedMetadata` clears the encoded EXIF, IPTC, XMP, and comment before writing its own. The desktop Export opens `ExportDialog.qml` ("Include metadata" checked, "Include location" unchecked, every time) before the native chooser; `Backend.exportCurrent` and `exportPhoto` take the two choices. `photolab export` is unchanged unless `--include-metadata` or `--include-location` is given; it then embeds what an import of INPUT would record from its sidecar. A failed embed writes nothing and reports status 14. The maintainer confirmed on #9: export is embed-only (no sidecar on export), the dialog before the chooser, and opt-in CLI flags that read INPUT's sidecar. An unreadable sidecar on the CLI prints a warning and adds `warning` to the JSON. No IPTC-IIM is written, and camera and lens fields aren't copied. Tests: embedded fields, Orientation 1, and GPS only on request read back from JPEG and PNG (metadata, editor, and CLI suites); metadata off gives the same bytes as before for a source without metadata, and no EXIF, XMP, IPTC, or text chunk; a PNG and a JPEG source carrying text chunks or a comment, EXIF GPS, and XMP GPS, city, location, and orientation export with none of it through the editor and the CLI, with the metadata off, on, and with the location (then only Photo Lab's GPS); a refused embed names the flag given; the CLI's default output has no metadata and the same JSON; an uncached source is read on the worker; the original's and sidecar's bytes and modification times are unchanged; and a window test drives the dialog by keyboard. The signal fixture is unchanged. **Manual desktop check needed:** export from the desktop on Wayland with the dialog (Tab order, screen reader names), and open the exported JPEG and PNG in another app (darktable, digiKam, or `exiftool`) to see the fields, the date, and GPS only when chosen.

Issue #9's three acceptance criteria are met by `main` with slice 7b: EXIF read from a fixture and a keyword and caption round-tripped through a sidecar (slices 2 and 7a), the smart-collection keyword rule (slice 5), and unknown sidecar fields kept with conflicts shown and source pixels untouched (slice 7a). The maintainer decided that export is embed-only, so no sidecar-on-export option is built.

The first review of PR #113 (head `65e754f`) found the export copying a PNG source's XMP (GPS, city, location, orientation) and text chunks, with the metadata on, and, already on `main`, with it off. By maintainer decision an export never carries source metadata, on or off; the fix is above. That changes PNG export bytes for sources that carry metadata. Follow-up from that review: a PNG source's `eXIf` orientation chunk, as Qt reads it, is not yet handled.

PR #113 merged as `efccccf`, closing issue #9. Its remaining follow-ups are tracked in [issue #114](https://github.com/Jertoc/photolab/issues/114).

## Issue #114 follow-ups

- [PR #115](https://github.com/Jertoc/photolab/pull/115), merged as `bf01d20`: every export carries Qt's own sRGB profile, never the source's (maintainer decision, option (a) in #114), so the text of a source profile matching sRGB no longer reaches exports. A direct test embeds into a JPEG and PNG carrying EXIF, IPTC, XMP, and comments; it found that Exiv2 drops one JPEG comment segment per write, so `embedMetadata` now clears them in a bounded loop (a leftover still fails the read-back). The export dialog test checks Return does nothing while busy (`opened`, not `visible`, which lasts through the close transition). Reviews: changes requested on `713a077`, Ready on `a51a973`.
- [PR #116](https://github.com/Jertoc/photolab/pull/116), merged as `e83b5cd`: darktable's EXIF-style `exif:DateTimeOriginal` is read; a first date in that form borrows an offset only from a date naming the same second, an ISO date without an offset never borrows, and the merge read-back checks the time and offset the reader takes. `x:xapmeta` roots are accepted. Four reviews; the two that requested changes caught a stale ISO date overriding darktable's corrected one and a borrowed offset surviving a write without one.
- [PR #118](https://github.com/Jertoc/photolab/pull/118), merged as `37fefaf`: sidecar writes run on a worker. One runs at a time; loads return `busy` and the transfer gate holds back restores and backups until the result is recorded. Follow-ups: no test of the `missing` result or the QML disabling, a refusal for a photo the user left isn't shown, no writing indicator, and `isFile()` still stats on the UI thread.
- [PR #119](https://github.com/Jertoc/photolab/pull/119), merged as `bfadbce`: a write keeps the file's own spellings of each catalog keyword (maintainer decision: a capitalisation-only change in Photo Lab doesn't reach the file), keeps owner and group where allowed, and sweeps hour-old stage files once per folder per session. ACLs and xattrs aren't kept.
- [PR #120](https://github.com/Jertoc/photolab/pull/120) keeps an existing `xpacket` wrapper on rewrite; `x:xmptk`, `rdf:about`, and XML comments are accepted by maintainer decision.
- [PR #121](https://github.com/Jertoc/photolab/pull/121) applies a PNG's `eXIf` orientation to photos imported from now on (a recipe flag; older catalog entries keep decoding as before, by maintainer decision), and accepts `adobe-xap-filters` only with `esc="CR"`, `"LF"`, or `"CRLF"`.
- Left in #114: the Wayland manual checks. Review nits left: a doubled "and" in `tests/metadata_fixtures.h`, the comment loop's first write when there is no comment, and no test of a merge whose override equals a borrowed offset.

## December 10, 2026 review fixes

A code review of `73edbcc` and PR #65 produced the findings below. Each fix has an issue, a regression test, and a fresh review recorded on its PR.

| Finding | Fix |
| --- | --- |
| `export` silently overwrote an existing destination; `--json` before the command opened the GUI | [PR #69](https://github.com/Jertoc/photolab/pull/69) (#68): export refuses an existing file or symlink without `--overwrite`, publishes with a no-replace rename, and flags may precede the command. |
| Album, stack, and culling changes were accepted after a catalog load failure | [PR #75](https://github.com/Jertoc/photolab/pull/75) (#74): the backend refuses catalog changes and saves while a load error is shown. |
| Qt's 256 MB decode limit rejected photos of roughly 100 MP and larger; folder import and the picker used different RAW lists | [PR #73](https://github.com/Jertoc/photolab/pull/73) (#72): a 4 GiB limit and one shared `rawPhotoExtensions()` list. |
| Sort and filter controls kept focus; Space and E auto-repeated; the help dialog omitted Esc and Enter | [PR #71](https://github.com/Jertoc/photolab/pull/71) (#70). |
| Unbuilt duplicate-finder prototype and unused `Backend` folder functions; JPEG export kept transparent pixels' colors; `x3f` listed though LibRaw is built without X3F | [PR #77](https://github.com/Jertoc/photolab/pull/77) (#76): removed, alpha flattened onto white for JPEG, `x3f` dropped. |
| Copy import failed on every file on NFS and sshfs, which lack `RENAME_NOREPLACE`; copies were owner-only | [PR #79](https://github.com/Jertoc/photolab/pull/79) (#78): shared `publishWithoutReplacing` (rename, then hard link, then exclusive copy); copies get the usual new-file mode. |
| An original rewritten in place by another app stayed offline for good | [PR #81](https://github.com/Jertoc/photolab/pull/81) (#80): by maintainer decision, a same-size file with new bytes is shown as changed and accepted only after "Use the changed file", keeping the photo ID and edits. |
| A stack below two members made the catalog fail to load | [PR #83](https://github.com/Jertoc/photolab/pull/83) (#82): loading drops undersized stacks and trims overlaps; saving stays strict. |

Two reported findings did not reproduce and are kept only as regression tests: shortcuts acting behind modal dialogs (modal dialogs already block window shortcuts) and Escape conflicting with open library menus (the popup handles Escape first). A suspected Romanian plural error was wrong: current CLDR rules match the translation.

## Issue #85 architecture work

The maintainer asked for an architecture that's easy to extend and approved splitting `Backend` and the fingerprint stamp rule. Each PR passed `bin/test`, a fresh review recorded on the PR, and CI.

| PR | Change |
| --- | --- |
| [#86](https://github.com/Jertoc/photolab/pull/86) | Tests split into five executables by area, with shared helpers. |
| [#87](https://github.com/Jertoc/photolab/pull/87) | One adjustment table drives the enum checks, ranges, CLI flags and help, catalog keys, and slider labels. |
| [#88](https://github.com/Jertoc/photolab/pull/88) | `Main.qml` went from 1,120 to 343 lines, split into 15 components; screenshots are pixel-identical. |
| [#89](https://github.com/Jertoc/photolab/pull/89) | Originals are re-hashed only when their file stamp changes, with a 2 s settle window. |
| [#90](https://github.com/Jertoc/photolab/pull/90)–[#94](https://github.com/Jertoc/photolab/pull/94), [#96](https://github.com/Jertoc/photolab/pull/96), [#97](https://github.com/Jertoc/photolab/pull/97) | `Backend` went from 1,548 to 331 lines, split into seven parts (see the architecture guide), behind a signal-order recorder test. |
| [#95](https://github.com/Jertoc/photolab/pull/95) | Two tests give in-place rewrites a distinct timestamp. |

CI failures on PR #94 traced to a test that destroyed a `Backend` while its last save was still queued, which a 300 ms `fsync` delay reproduced locally (`LD_PRELOAD` shim). The app's quit path waits for saves. Tests that reopen a catalog must first wait for `!catalogSaving()`.

Follow-ups from review (the shared preview bound, the shared catalog enqueue, `PhotoLibrary::replaceFromCatalog`, and a test of the offline preview's source-generation check landed in `refactor/editor-followups`):
- Desktop export replaces an existing file after the native dialog's overwrite confirmation, as before.
- On a 50 MB PNG already in memory, the fingerprint cache took a selection from about 144 ms to 118 ms. Decoding now dominates, and cold-disk and RAW timings are unmeasured.

## Issue #13 white balance and endpoints

- [PR #145](https://github.com/Jertoc/photolab/pull/145) merged at `4b01276`. Review 1 of `c8073a9` asked for changes: the endpoint curve inverted highlights past white, Pick neutral wasn't neutral in wide-gamut exports, and picking under the Original view sampled the wrong place. All of these were fixed in `47de32f`. Review 2 found that head Ready. CI passed, and `bin/test` passes 9/9.
- With the new controls at 0, the 80-output CLI harness (8- and 16-bit inputs, with and without alpha, 5 formats, sRGB and Adobe RGB) is byte-identical to the base.
- [PR #147](https://github.com/Jertoc/photolab/pull/147), point curves, merged at `653273b` after three reviews. Review 1 (`dec7196`): a straight curve counted as an edit, plus input, selection, keyboard, and exactness gaps. Review 2 (`431308b`): clearing straight curves at a gesture's end caused three regressions, so the design changed to a straight curve *equal* to the identity, with points on the line edited in place. Review 3 (`e5896de`) found it Ready. Its Lows are fixed in the follow-up on `fix/13-curve-state`. With no curves, the 80-output harness stays byte-identical.
- [PR #149](https://github.com/Jertoc/photolab/pull/149), Auto tone, merged at `49c780c` after six reviews; review 6 found `4ab4b58` Ready on base `1be9430`. The reviews reshaped the algorithm: exposure moves the median only halfway and is bounded by the photo's own white point, so the key is kept; one ordered pass replaced rounds that oscillated; black pixels are left out; a photo more than 5% blown isn't darkened; a pixel sample replaced a smoothed copy; and a clipping budget covers Exposure, Blacks, Whites, and Shadows, counting both clipped pixels and visible color changes around a channel at white. The CLI's explicit tone flags are held fixed. `bin/test` passes 9/9, CI passed, and the 80-output harness is byte-identical.
- Auto tone follow-ups (Low, no issue yet): pin the saturation-loss condition and the 15% saturation floor in tests; pale tints 18 to 25% saturated still block the lift; the desktop judges the smoothed 1280-pixel preview, so its full-size exports can clip a few percent more than the CLI's (judging the source would need a background decode); a code comment at `autotone.cpp` still says "shifted in hue".
- Still to check by hand: Auto tone on real photos on the desktop. Also dragging curve points on Wayland. Also check Pick neutral on a real photo on Wayland. Also check whether the Pick neutral button needs scrolling to reach in a short window.

## Issue #14 color mixer, sampled colors, and grading

- Maintainer decisions, December 12, 2026 ([plan](https://github.com/Jertoc/photolab/issues/14#issuecomment-7651500397)): three slices, mixer and Vibrance, then sampled colors and a black-and-white mix, then grading; a sampled color adds its own narrow range (up to 4), with its own width and Hue, Saturation, and Luminance; grading uses sliders per zone with Blending and Balance, not wheels.
- [PR #151](https://github.com/Jertoc/photolab/pull/151), slice 1, merged at `c493719`.
  - **Review 1** (`03a8662`) found a seam in Vibrance's skin protection at 0°/360° and a possible out-of-bounds read when a hue rounds to 360. Both were fixed; a new test covers the seam.
  - **Review 2** found `ba62d22` Ready on base `15f7744`.
  - `bin/test` passes 9/9 and CI passed. The author's 80-file export harness is byte-identical to the base, and review 2 also compared base and head exports byte for byte.
  - The mixer adds about 0.7 s to a 24 MP export.
- **Slice 1 follow-ups** (Low, non-blocking from review 2):
  - add a unit test for byte identity (only the harness covers it);
  - the −100 half of the Vibrance seam test checks nothing;
  - the QML hard-codes the 8 ranges;
  - the Hue gamut fit is skipped when luma is at or past 0 or 1;
  - the architecture wording on how skin protection fades could be clearer.
- [PR #153](https://github.com/Jertoc/photolab/pull/153), slice 2, sampled colors and black and white, merged at `dda692a`.
  - **Review 1** found `80bc23a` Ready on base `07bf1c0`.
  - **Acceptance:** on a 24-patch chart, a sampled Orange moves by over 40 levels while every other patch, Orange Yellow included, stays within 2.
  - `bin/test` passes 9/9, CI passed, and the author's 80-file harness is byte-identical.
  - Its non-blocking findings on the chosen chip, the Escape help wording and the hint's limit were fixed in PR #154. Still open:
    - `--monochrome 0.6` rounds to 1;
    - the Full refusal can't be reached from the UI;
    - wide-gamut chip swatches are slightly off;
    - the names `pickingNeutral`, `cancelPickNeutral` and `neutralPicker` now serve both pickers;
    - sampling a rotated and cropped photo is untested (the reviewer checked it by hand).
- [PR #154](https://github.com/Jertoc/photolab/pull/154), slice 3, color grading, merged at `46d5bb3`.
  - **Review 1** found `e89d9d9` Ready on base `dda692a`.
  - **Acceptance:** a grade with an exposure change agrees between preview and export within 3 levels per channel and 1 on average. Reopened, it gives an identical preview and an identical export.
  - **Departures from the plan:**
    - the zone formula, since the planned one made Blending shrink the shadows;
    - no tint fit near black and white, which made preview and export differ by up to 27 levels.
  - `bin/test` passes 9/9, CI passed, and the 80-file harness is byte-identical.
  - **Non-blocking follow-ups:**
    - `chooseLastSample` is untested, and the chosen chip isn't reset on a photo change;
    - at Balance +100 a shadow tint barely reaches black (about 22% weight);
    - preview and export agreement at the clipping extremes isn't measured;
    - the hue swatch shows at Saturation 0.
- **Closed** on December 12, 2026, with the maintainer's agreement, after all three slices merged.
- **Still to check by hand:**
  - the Color tab on real photos on the desktop;
  - the slider feel on a large photo;
  - sampling real colors and the chips at compact width;
  - Color grading on real photos.

## Issue #15 presets, copy and paste, and batch editing

- Maintainer decisions, December 12, 2026 ([plan](https://github.com/Jertoc/photolab/issues/15#issuecomment-7653507477)):
  - edit presets live in a per-user file in `~/.config/photolab`, like export presets, with export and import of a single preset as a `.json` file, so no catalog schema change;
  - a batch paste is one step in each photo's own history, and Undo paste reverts the whole batch, skipping photos edited since and saying how many;
  - in the library a paste or preset applies to the marked photos; in the editor, to the open photo.
- Slices: (1) copy and paste with field selection and Undo paste; (2) named presets with the same fields and apply logic, export and import, and a round trip between catalogs; (3) a preset on import.
- [PR #156](https://github.com/Jertoc/photolab/pull/156), slice 1, merged at `8329f04`.
  - **Review 1** found `4852724` Ready on base `2b134da`, with non-blocking findings; six were fixed in `1af9491`.
  - **Review 2** found `1af9491` Ready on base `2b134da`.
  - **Acceptance:** two photos of different sizes and crops get only Tone and Color grading from a third and keep their crops; Undo paste reverts the one not edited since and reports the other as skipped; pasted edits are saved at once.
  - `bin/test` passes 9/9 and CI passed. Mutations (no undo guard, crop always copied, no crop turning, no save queued) were each caught.
  - **Departure from the plan:** Copy and Paste are at the bottom of the adjustment panel, not in the toolbar, which already overflows at the 680 px minimum width on `main` (a separate follow-up).
  - **Non-blocking follow-ups:** a refused paste or undo leaves the previous status message; `pasteToCurrent` doesn't wait for the original to load (harmless: a paste needs no pixels).
- [PR #158](https://github.com/Jertoc/photolab/pull/158), slice 2, named edit presets with export and import, merged at `23a593b`.
  - **Review 1** found `12e0b31` Not ready: Delete in the presets dialog read the list row after the list was rebuilt, so the status kept its old text. Fixed in `38cd0e2` with a UI step that deletes and imports back, plus clearer refusals (unreadable file, catalog work, too large) and the dialog signal renamed from Dialog's own `applied`.
  - **Review 2** found `38cd0e2` Ready on base `a38a963`.
  - **Acceptance:** a preset saved and exported with one config folder, imported in a fresh one, and applied in another catalog to a photo of another size gives the chosen fields (the crop by fraction) and keeps the rest; exporting it again writes identical bytes.
  - `bin/test` passes 9/9 and CI passed; six mutations were each caught.
  - **Non-blocking follow-ups:** a refused Apply on an unreadable file says "…left unchanged"; no UI test for Apply's refusal messages; applying to the open photo with none selected says "no longer exists"; no end-to-end test of a crop-without-rotation preset onto a turned photo (correct by reading).
- [PR #159](https://github.com/Jertoc/photolab/pull/159), slice 3, a preset on import, merged at `a8ccf61`.
  - **Review 1** found `b643cdc` Ready on base `23a593b`; its case-mismatch finding (the menu could show None while a preset saved again in another case would apply) and the unreadable-file message were fixed in `9494f93`.
  - **Review 2** found `9494f93` Ready on base `23a593b`.
  - Each new photo gets the preset as its first step after unedited, saved; photos already in the library and skipped duplicates are untouched; a preset deleted meanwhile refuses the import with a message.
  - `bin/test` passes 9/9 and CI passed; four mutations were each caught.
  - **Non-blocking follow-ups:** a remembered preset deleted between imports, or an unreadable presets file at open, resets to None without a message (the row hides when there are no presets).
- **Still to check by hand:** the paste and presets dialogs and the import menu; export and import through the real portal picker; pasting and presets on many real photos.
- **Closed** by the maintainer on December 12, 2026, after all three slices merged.

## Issue #16 edit history, named versions, and reference views

- **Decisions** (maintainer, December 12, 2026; [plan](https://github.com/Jertoc/photolab/issues/16#issuecomment-7655636943)): catalog schema v8 approved on the same terms as v7; snapshots first, then virtual copies, then reference views; the last 100 undo steps per photo survive a restart, snapshots kept regardless.
- [PR #161](https://github.com/Jertoc/photolab/pull/161), slice 1, merged at `0777089`.
  - **Review 1** found `48e788d` Not ready on base `354db5d`: a committed `bin/__pycache__` bytecode file, and a rename left open after leaving the History tab kept the window's shortcuts off. Fixed in `c5da716`, with history left out of culling, metadata, source-cache, and snapshot saves, and the panel reading only while shown.
  - **Review 2** found `c5da716` Ready on base `354db5d`.
  - **Acceptance (criterion 1):** two snapshots saved, the app restarted, history and its step back, undo and redo across the restart, switching between versions, the 100-step bound, and the original untouched with no file added.
  - `bin/test` passes 9/9 and CI passed; six mutations were each caught.
  - **Non-blocking follow-ups:** a culling or metadata save during a slider drag writes the recipe without the history until the drag ends (a crash in between drops the history on load); straight curve points cleared in place by Reset can return after a culling save (cosmetic); two mis-indented lines in `metadatacontroller.cpp`; one unreadable snapshot row fails the whole catalog load (as planned); no test that culling or metadata saves leave history rows alone.
- [PR #163](https://github.com/Jertoc/photolab/pull/163), slice 2a, merged at `7ed88c5`: the library, thumbnails, compare, stacks, paste, and presets key photos by id (`Photo::key()`) instead of path. Review 1 found `b9dfa7d` Ready.
- **Decisions for slice 2** (maintainer, December 12, 2026): schema v9 approved, with no local deploy until slice 2 merged, so the installed catalog goes v7 to v9 in one step ([comment](https://github.com/Jertoc/photolab/issues/16#issuecomment-7656839864)); Remove virtual copy with a confirmation naming the copy and no undo, and creation from the editor's History tab and the library's marked photos ([comment](https://github.com/Jertoc/photolab/issues/16#issuecomment-7657559333)). Adding a new copy at the end of the library, not right after its original as planned, was an implementation choice noted on PR #164.
- [PR #164](https://github.com/Jertoc/photolab/pull/164), slice 2b, merged at `e474e5c` (base `7ed88c5`).
  - **Review 1** found `db9358f` Not ready: a copy made after its source's offline preview was evicted got no fingerprint and would trust a changed file. Fixed in `6de2632` (`copyOfflinePreview` copies the records byte for byte); removal is now tied to the copy the dialog names.
  - **Review 2** found `6de2632` Not ready: a new copy's culling didn't reach the library model, so it looked unrated and a rating filter hid it. Fixed in `cddb926`, with removal refused during a sidecar write, an open export picker's row dropped on removal, and a backup and restore test.
  - **Review 3** found `cddb926` Ready.
  - **Acceptance (criterion 2):** two versions of one file, edited +1 EV and −1 EV, exported after a restart, differ in the expected direction; the original file is byte-identical and alone in its folder after a copy is removed.
  - Mutations caught: accepting only the open photo, relinking originals only, no album cleanup, a copy of a copy, a copy keeping history or snapshots, the evicted fingerprint, and the model culling.
- [PR #165](https://github.com/Jertoc/photolab/pull/165), merged at `313d5ff`: the version buttons follow a sidecar write (review 3's first non-blocking item). Review 1 found `e2b5b36` Ready.
- **Non-blocking follow-ups from slice 2:** a removed copy's offline cache files and unused keyword rows are left behind; relinking stamps only the open photo, so its copies hash the file once more; a failed source-metadata save for a copy during accept isn't re-queued; version names are stored in the UI language; the library's marked count can include a removed copy's key; accepting a changed file can stop partway through a file's photos (it fails safe: the rest still read as changed); each copy has its own preview record in the 128 MiB cache, and making copies decodes previews on the UI thread; a view or trigger added to `photos` by another tool would make the v9 migration roll back.
- **Test gaps:** no test of a failed v9 migration rolling back; relinking is tested only with the original open, and accepting a changed file only with the copy open; the migration test seeds no metadata or keyword rows; no desktop check of the History tab, the Versions section, or the removal dialog.
- **Deploy** (the maintainer's approvals were given in the agent session, not on GitHub). The maintainer approved deploying after slice 2: `bin/deploy-local` from `0e5e9c6` saved `pre-v9-wn8513h4.sqlite3` and migrated the live catalog from v7 to v9 (a read-only check showed v9 with both photos). After slice 3 the maintainer asked to merge and deploy; `41392e9` is installed (schema unchanged).
- **Decisions for slice 3** (maintainer, December 12, 2026; [plan](https://github.com/Jertoc/photolab/issues/16#issuecomment-7658825796)): side by side only; Before from the original, a snapshot, a history step, or another version; the reference kept for the session, so no catalog change; Y and Shift+Y.
- [PR #167](https://github.com/Jertoc/photolab/pull/167), slice 3, merged at `41392e9` (base `0e5e9c6`), closing the issue.
  - **Review 1** found `c757e5f` Not ready: a history step chosen as Before was looked up by number, so at the 100-step bound it drifted and followed a slider drag; and a catalog restore cleared the pane without notifying, leaving the buttons stale. Fixed in `eb2bcf2` (a snapshot's or step's edits are taken when chosen; `reset()` notifies when anything was shown or pinned), with Before waiting for the decoded preview and Shift+Y matching its button.
  - **Review 2** found `eb2bcf2` Not ready: the three new buttons widened the photo's row, so below about 1010 px the photo ran under the adjustment panel. Fixed in `e4754ab` (their own wrapping row, checked at 900, 960, and 1200 px), with the shared render moved to `storedpreview`.
  - **Review 3** found `e4754ab` Ready, with probes for drag cost (no re-render), reference parity, late results with 6000×4000 originals, and screenshots in three languages at three sizes including stacked.
  - Mutations caught: no reset on a photo switch, stale results kept, a removed reference kept, no reset on a new catalog, not following edits, the open photo as its own reference, a step looked up live, a reset without notifying, and the old layout.
- **Non-blocking follow-ups from slice 3:** each Reference toggle decodes the reference again (slow for a large RAW; a small cache would fix it); captions sit at the pane's corner rather than the photo's; the History tab's Compare buttons crowd step rows at 900 px and nothing marks what is being compared; the toggle buttons expose no checked state; "Show the reference photo beside" reads awkwardly; the pane hides while a photo loads. Plan deviations, documented: 1:1 hides the pane and it returns, a removed version falls back to unedited, and pinning is from the editor only (the library has no context menu).
- **Test gaps from slice 3:** no automated test of a late result after a photo switch, export or picking with the pane on, or Y in a text field; no RAW reference; no desktop or screen reader check.
- **Still to check by hand:** the History tab, the Versions section, the removal dialog, and the before/after and reference views on the desktop.

## Issue #17 crop refinements and perspective

- **Decisions** (maintainer, December 12, 2026; [plan](https://github.com/Jertoc/photolab/issues/17#issuecomment-7660399103)):
  - the crop always stays inside the image;
  - a Geometry paste and preset group, unticked by default;
  - guided perspective solves slider values from drawn lines;
  - aspect presets and slice order as proposed: the crop tool, then straighten and flip, then perspective.
  - No catalog schema change in slices 1 and 2.
- [PR #169](https://github.com/Jertoc/photolab/pull/169), slice 1 (the crop tool), merged at `6109a3b` (base `b04c91c`).
  - **Review 1** found `aa761db` Not ready: `fitAspect` was unstable, the handles were dead on a whole-photo box, and a lock didn't turn with a rotation paste. Fixed in `5d28065`.
  - **Review 2** found `5d28065` Ready. Its overflow and Original-on-paste items were fixed in `c0da8dd`.
  - **Review 3** found `c0da8dd` Ready.
  - **Follow-ups:**
    - at 900×700 the crop rows leave the photo short;
    - Arabic combo padding;
    - no keyboard move or resize of the box;
    - handles not exposed to screen readers;
    - Original falls back to free, without notice, on a coprime panorama over 100000 px;
    - Original with a crop pastes as fixed numbers, and with no crop can't be told from an equal fixed ratio;
    - review 2's overlay gesture items.
- [PR #170](https://github.com/Jertoc/photolab/pull/170), slice 2 (straighten, Level, and flips), merged at `b2b4161` (base `6109a3b`).
  - **Review 1** found `3dae974` Not ready: `constrainCrop` could return a crop past a 1 px photo's edge, which made the whole catalog fail to load. Fixed in `82dac8c`, with:
    - a stable constraint (inside, or no crop);
    - ratio cycling and Clear crop reshaping the drawn box;
    - history groups measured after a step's quarter turns;
    - the group named Geometry;
    - the DNG XMP recording the flips.
  - **Review 2** found `82dac8c` Ready, after about 876,000 constraint probes.
  - **CI:** CI failed once on the 1:1 drag test (`windowLoadsAndAnswersTheKeyboard`), the flake also seen on #169. The unpaced drag never reached the Flickable, and the test passed on half a pixel of centering. It is now paced and must scroll more than 40 px.
  - **Mutations caught:**
    - flip keeping the angle;
    - Level's sign;
    - Cancel keeping the preview;
    - gestures ignoring the edge;
    - constraining from the shown box;
    - no upright;
    - no flip swap on rotate;
    - flip after the turn;
    - the old constraint;
    - the old `keepInside`;
    - the old history labels.
- **Non-blocking follow-ups from slice 2:**
  - a removed automatic crop in a step that also changes the angle is labelled only Geometry;
  - strips of about 5 px or less, or past 100:1 at large angles, store no crop (corners show);
  - a crop whose center is just past the edge jumps to the photo's center;
  - opening Crop on a stored crop that doesn't match its lock can show the box past the edge until Apply;
  - reopening Crop keeps the stored, shrunk box as the base;
  - a fast drag can stop short of the edge;
  - Level has no keyboard equivalent (the slider covers it).
- **Intended:** in Arabic the Straighten slider is mirrored, as Qt's right-to-left convention.
- **Still to check by hand:** the crop tool, Straighten, Level, and the flips on the desktop with a real cursor; a flipped DNG from a real RAW.
- **Deploy:** `b2b4161` (slices 1 and 2) and then `98f357c` (all of #17) were deployed at the maintainer's request, catalog schema 9.
- [PR #172](https://github.com/Jertoc/photolab/pull/172), slice 3 (vertical and horizontal perspective, Guided), merged at `7674329` (base `a2ea2ca`), closing #17.
  - **Model:** a tilt about the canvas center after straighten, its own inverse when negated; a quarter turn turns it and a flip negates it across the flip's axis. Recipe keys `perspectiveVertical` and `perspectiveHorizontal` (±100), with no schema change. A RAW-preserving DNG refuses any straighten or perspective. The CLI gains `--perspective-vertical` and `--perspective-horizontal`.
  - **Guided** solves the sliders from up to two upright and two level lines; the marked architecture fixture (`tests/architecturefixture.h`) checks landmarks in the preview against the export.
  - **Review 1** found `12a980a` Not ready: Sample color warped the shown photo a second time (`mixerInput` didn't clear the perspective). Fixed in `7869c83`, with `Adjustments::clearGeometry` as the one place geometry is cleared, a tilt solved only from lines lying apart, and a real-camera test (upright within 0.1° up to 20° pitch).
  - **Review 2** found `7869c83` Ready.
- [PR #174](https://github.com/Jertoc/photolab/pull/174), the Guided follow-up, merged at `98f357c` (base `7674329`).
  - Guided says when lines are too close to tell a tilt; the UI test checks where lines land after a flip; stale comments fixed.
  - Accepting close lines that converge (a narrow tower) was tried twice and dropped. **Review 1** (`5b74cb2`) found hand wobble along one edge gave the strongest tilt. **Review 2** (`70cdbcf`) found close pairs near an edge still did, flipping on a sub-pixel change. **Review 3** found `d08093c`, with the rule dropped, Ready.
- **Non-blocking follow-ups from slice 3:**
  - `backend.cpp`'s `tiltRefused` comment still says "too nearly parallel";
  - the too-close message doesn't say which pair, and its Arabic uses the dual form;
  - a slider move doesn't clear the message;
  - the flip assertion checks only the first line;
  - a steep wide-angle tower can be out of the tilt's range;
  - the narrow layout is [issue #173](https://github.com/Jertoc/photolab/issues/173).
- **Still to check by hand:** perspective and Guided on the desktop with a real cursor.
- **Corrections to the above** (from the [PR #175](https://github.com/Jertoc/photolab/pull/175) review):
  - Review 1 of #174 found that hand wobble gave tilts up to the ±100 limit and straighten up to 15.7°.
  - Every reviewed head of #172 and #174 passed `bin/test` 9/9, and CI passed on each merged head.
  - The architecture doc's mention of the rule tried in #174 is history: the merged rule is #172's lines-apart rule.
  - The Arabic too-close message's dual form is wrong only when four lines are drawn.
  - The flip assertion also has redundant pairs.

## Issue #173 crop tools beside the photo

- [Plan](https://github.com/Jertoc/photolab/issues/173#issuecomment-7663611986): while cropping, the crop tools take the Adjustments panel's place (both it and the filmstrip were disabled then).
- [PR #176](https://github.com/Jertoc/photolab/pull/176) merged at `b6bf900` (base `0a94e38`), closing #173.
  - **Photo height:** a 3:2 photo in crop mode is 361 px tall at 900 × 700 (it was about 150), 535 px at 1160 × 760, and 254 px at 680 × 540.
  - **Column:** the tools sit in a column on the trailing side, 225 or 272 px wide, with the hint at the top, Cancel and Apply at the foot, and the tools scrolling between. Tab and Shift+Tab bring a tool into sight, with a slider's caption.
  - **Toolbar:** while cropping it shows only Shortcuts, and its title gives way when the actions need the room.
- **Reviews:**
  - **Review 1** (`13069e0`): CI failed in Danish, and the column was clipped below about 870 px. Fixed by the toolbar changes.
  - **Review 2** (`3eeb3b4`): Tab didn't reveal Custom's fields, because the focus is in the field's text.
  - **Review 3** (`bb3eecc`): side by side, Custom's fields hid their numbers. Each now has a row.
  - **Review 4** (`45aa929`): the Danish Guide label ran under the scrollbar. Buttons now wrap, and Guide has a row, since a right-to-left Flow didn't move it.
  - **Review 5** found `cf31f97` Ready: a probe across 13 sizes, three languages and two fonts found no problems. `bin/test` passed 9/9 and CI passed on `cf31f97` before the merge.
- **CI font:** CI renders with DejaVu Sans, which is wider than the local font. A scratch `FONTCONFIG_FILE` pointing at DejaVu reproduced CI locally without installing anything.
- **Follow-ups:**
  - [issue #177](https://github.com/Jertoc/photolab/issues/177): the toolbar overflowed outside crop mode below about 720 px wide (815 px in Danish with DejaVu), fixed by PR #179;
  - Arabic flip buttons lose their trailing border pixel at the column's clip edge;
  - Guide changes height as it cycles in Danish;
  - the test's text check is width-only;
  - the Arabic ComboBox text is flush with its border, and Danish SpinBoxes group digits the English way (both older than this PR).
- **Still to check by hand:** the crop column on the desktop, with a real mouse, wheel and HiDPI.

## Issue #177 toolbar More menu

- [PR #179](https://github.com/Jertoc/photolab/pull/179) merged at `6b15746` (base `00abc26`), closing #177.
  - **More menu:** outside crop mode, when the whole row of actions doesn't fit, Import folder, the catalog's backup and restore, and Shortcuts move into a More menu (Danish "Mere", Arabic "المزيد"). Library, Import, Export shown, and Export stay on the bar. The title gives way first.
  - **Width:** the row's full width sums each action's implicit width rounded up to a whole pixel, plus the spacer's spacing, so the switch doesn't depend on the current state.
  - **Test:** `toolbarFitsSmallWindows` checks en, da, and ar at five sizes in both views, opens More, and sweeps every width from 680 to 1000 px (en and da, detail view, 700 px high) against the side margins. It takes about 10 s.
- **Reviews:**
  - **Review 1** found `8dc2948` Ready, with two fixes made before the merge in `f32852f`: summing fractional widths let the row run up to 4 px into the side margin just above each switch point (fixed, with the pixel sweep), and the architecture note was spliced into the #173 crop bullet (now a bullet of its own).
  - **Review 2** found `f32852f` Ready: a probe of every width from 680 to 1400 px, at 700 and 540 px high, in three languages, both views, the catalog on and off, and both fonts, found no overflow. `bin/test` passed 9/9 and CI passed on `f32852f`.
- **CI flake:** the first CI run failed in `BackendSignalTests::keepsSignalOrderAcrossASession`, unrelated to the PR; filed as [issue #180](https://github.com/Jertoc/photolab/issues/180). The rerun passed. Fixed in [PR #195](https://github.com/Jertoc/photolab/pull/195) (head `99bd318`, base `3481e43`, merged at `73f1289`): a save finishing mid-step started the next queued save early. `catalog_session_testing::setSaveHook` now lets the test hold saves until each step's other signals are recorded. The PR reports 50 of 50 runs passing under load and a mutant without the gate failing 12 of 12; the review's own runs gave 60 of 60 under load, 30 of 30 on one CPU, and 6 of 6 failures for that mutant. Non-blocking review notes: the test raises the thread pool's maximum without restoring it; the header comment doesn't say that anything emitted while saves drain is recorded after `saved:`; and neither the comment nor the PR says the gate also keeps a single save's finishing signals out of the middle of a step.
- **Follow-ups:** the More menu isn't mirrored in Arabic, like the older Catalog menu; with a photo loaded, Space doesn't press a focused toolbar button, because Space is compare (older than this PR).
- **Still to check by hand:** the More menu on the desktop, with a real mouse and HiDPI.

## Issue #144 camera and creative profiles

Plan: [issuecomment-7673696910](https://github.com/Jertoc/photolab/issues/144#issuecomment-7673696910); slice 3 decisions: [issuecomment-7674508588](https://github.com/Jertoc/photolab/issues/144#issuecomment-7674508588). The recipe keys `cameraProfile` and `look` are optional, with no schema change (decision 1). Profiles and looks live in content-addressed stores under `$XDG_DATA_HOME/photolab/profiles` and `.../looks`; nothing is bundled. A missing profile or look keeps its key, shows a notice, and refuses export. Both groups are kept out of presets, since an older build rejects a presets file naming an unknown group.

| PR | Reviewed head | Merged | Slice |
| --- | --- | --- | --- |
| [#182](https://github.com/Jertoc/photolab/pull/182) | `e1cfa19` | `be6dd1a` | 1: read DCP and ICC profiles |
| [#183](https://github.com/Jertoc/photolab/pull/183) | `5f916dd` | `77ca29c` | 2: develop a RAW through a profile (DNG SDK math, dual-illuminant) |
| [#184](https://github.com/Jertoc/photolab/pull/184) | `72ab401` | `bc61257` | 3a: the per-photo choice and the profile store |
| [#185](https://github.com/Jertoc/photolab/pull/185) | `e6c3a53` | `4f30508` | 3b: develop and export the open RAW through its profile |
| [#186](https://github.com/Jertoc/photolab/pull/186) | `5ac9795` | `97f4df9` | 3c: the picker, adding profiles, pasting by camera |
| [#187](https://github.com/Jertoc/photolab/pull/187) | `ba6b918` | `853a490` | picker follow-ups: other cameras' DCPs, camera read off the GUI thread |
| [#188](https://github.com/Jertoc/photolab/pull/188) | `9a34bbe` | `7b537a4` | 4a: the `.cube` reader and `applyLook` |
| [#189](https://github.com/Jertoc/photolab/pull/189) | `835c319` | `55a85d9` | 4b: per-photo looks, applied before the adjustments |
| [#190](https://github.com/Jertoc/photolab/pull/190) | `9b3b2cb` | `36c3b24` | the slices 1 to 4 handoff checkpoint |
| [#191](https://github.com/Jertoc/photolab/pull/191) | `5607348` | `47a3858` | 5a: README, `--look`, exports resolve a look once, views redraw after an add |
| [#192](https://github.com/Jertoc/photolab/pull/192) | `9adc7f6` | `96051a6` | 5b: a look read off the GUI thread, cameras from readPhoto's own open, caches that evict oldest |
| [#193](https://github.com/Jertoc/photolab/pull/193) | `1d875e7` | `e2e5646` | 5c: removing profiles and looks from the store, after asking |
| [#194](https://github.com/Jertoc/photolab/pull/194) | `57fd4cd` | `3481e43` | the slice 5 handoff checkpoint |

Each passed `bin/test`, a fresh review recorded on the PR with both SHAs, and CI on the exact head before `bin/finish-pr`. Reviews that found blockers were fixed and re-reviewed: #182 (fluorescent temperatures, NaN indexing in the hue/sat table and tone curve, test gaps; then the Bradford clamp on whites not scaled to Y = 1), #185 (relink reload and side-pane Before), #188 (unbounded memory reading a crafted `.cube`), #189 (the white balance picker ignoring the look), #192 (a look read deferred while another thread cached it was never started), and #193 (choosing a profile decoded the RAW twice).

The maintainer closed the issue on December 13, 2026, after every slice merged, without the real-file checks below. The maintainer decided the two stores stay out of catalog backups, like presets; the README says to back up the folder ([plan for slice 5](https://github.com/Jertoc/photolab/issues/144#issuecomment-7678320843)). A cold 129-point look (58 MB) took 278 ms to read on the GUI thread before #192; the base preview now develops without it and a worker reads it.

**Still open after slice 5** (non-blocking findings from the reviews and PR notes; none blocks the acceptance criteria):
- Speed: a single or half-size decode for profiled RAWs; the white balance, auto tone, and mixer picks still read a cold look on the GUI thread; the white balance picker runs the look over the whole preview for a 5×5 patch; adding a look rebuilds the picker twice; 8 cached looks of the largest size could hold about 460 MB (8 × 58 MB, derived rather than measured); more than 8 looks read at once (side pane, Compare, exports) can evict a table `readLook` just read, costing one more read (#192 review).
- Cameras: a RAW still being written is read again on each change; the profile `added` handler reads the camera on the GUI thread, and its status message uses the camera as peeked; pasting the camera profile group onto RAWs whose thumbnails were never shown still runs LibRaw on the GUI thread.
- Stale views: the side pane re-reads a Before whose profile the edit no longer uses (`SideView::resolve` gets a null `previewThrough`, so `renderStoredPreview` reads the RAW again; #185 review).
- Races not tested deterministically: the deferred look read at the EditSession level (reverting the fix to `lookReady` survives the tests); the camera observer's stat taken before the open (taking it after survives); adding a profile back from the open photo's own picker keeps a "missing" read still under way (only the not-chosen add-back discards it; the window is tiny); a list read begun before a removal is discarded, untested; the profile-preview generation guard on removal.
- Colour: with a wide-gamut export (`--profile display-p3` or `adobe-rgb`, or the same in the GUI), the look applies to values in the export space, while the preview applies it in sRGB.
- Small items: a "(missing)" flicker when a startup reload lands after an add; the paste message for a built-in color copied from a non-RAW; a silent `.name` write failure; a profile name cut at 200 can split a surrogate pair; an empty `writableLocation` gives a store path at the root; `m_cameraProfileFor` can go stale for a non-local URL (harmless); the remove buttons and dialog button don't mirror in RTL, as HistoryPanel's don't (from #193's first review, which wasn't posted to the PR); the test's `keeper` observer static could be `std::atomic` (#193 review).
- Compatibility constraint: `cameraProfile` and `look` must have exactly their fields (`size() == 2` and `3`), so a future field would make this build reject the whole catalog; a new field needs a reader that tolerates extras first.
- Test gaps: those listed in the review comments on #182 to #193 (for example status 25 and the batch ProfileFailed reason, the thread-start and non-matrix ICC fallbacks, the not-chosen profile add-back retry, the look open-photo refresh after an add, Delete on a "(missing)" entry, the preset hint with `--look` into a DNG).
- Unverified: real camera RAWs (LibRaw against Adobe camera names); four-color cameras, where `output_color` 0 may give a null image (left from #183's review); real vendor `.cube` files; an older build opening a catalog with a look (assessed from the code: it ignores the key and drops it on its next save); a manual GUI run of both pickers, removal, the Delete key, and a screen reader.

## Issue #19 sharpening and noise reduction

Plan and maintainer decisions (December 13, 2026): [issuecomment-7684451029](https://github.com/Jertoc/photolab/issues/19#issuecomment-7684451029) and the comment after it. Five Detail-group recipe keys, neutral by default, with no schema change. Older builds drop them on save. The group stays out of edit presets. Details are in [architecture.md](architecture.md#sharpening-and-noise-reduction).

| PR | Reviewed head | Merged | What |
| --- | --- | --- | --- |
| [#197](https://github.com/Jertoc/photolab/pull/197) | `fd2c543` | `abc1df8` | 1: `detail.cpp` (color NR, bilateral NR, masked unsharp mask), preview scale, recipe keys, CLI flags, fixture measurements |
| [#198](https://github.com/Jertoc/photolab/pull/198) | `26535c8` | `b89a6a7` | 2: the Detail controls under the effects on the Effects tab, radius in px, 1:1 note, README |

- **Reviews.**
  - #197's first review found the CLI help's ranges wrong for the new flags.
  - #198's first review found, from offscreen screenshots, that a sixth tab made every tab label overlap. The tests can't see this.
  - Both were fixed and re-reviewed Ready.
  - While writing #197's tests, a race appeared: bands called `scanLine()` on a shared image. It is fixed by detaching first, and the shared-image loop caught a mutant that reverted the fix in 2 of 3 runs.
- **Plan change.** Detail is a section under the effects, not its own tab, because of the overlap. The maintainer was told on the issue.
- **Measurements** (synthetic): sharpening at 100 raised the steepest edge step from 30.0 to 45.6. With masking 70 it reached 41.3 and left flat-field noise at 3.74. Color NR cut chroma deviation from 19.1 to 3.1 without changing luminance noise. 1:1 equals an 8-bit export exactly. Unmasked, sharpening also raised flat-field noise from 3.74 to 10.16 and overshoot from 4.9 to 16.9. At 24 MP every control at maximum added 0.65 s (20 cores) and about 190 MB of peak memory to a CLI export; the reviewer measured peaks of about 1.0 GB (8-bit) and 1.4 GB (16-bit) at 48 MP.
- **Still open** (non-blocking, from the reviews):
  - transparent pixels' hidden RGB tints an opaque edge;
  - masking and the color-NR edge term use slopes in preview pixels;
  - a `bad_alloc` from the float planes would throw at extreme sizes;
  - the radius's accessible value is the raw −5..20;
  - "Detail" shares its translation with the toolbar (Danish "Detalje");
  - the README doesn't mention that Detail stays out of presets;
  - no preview-scale test with rotation, crop or RAW, no catalog or XMP round trip for the new keys, and no alpha-edge or 16-bit export test;
  - at 800 px the action buttons sit further down the Effects tab's scroll.
- **Already there before #19:** at 800×620 in Danish and Arabic the five tab labels touch or clip.
- **Unverified:** a manual Wayland run, and the sliders on a real noisy photo at 1:1.

## Issue #22 local adjustments

Plan for slice 1, gradient masks, approved by the maintainer on December 14, 2026 (issue #22). Details are in [architecture.md](architecture.md#masks).

- **Slice 1, gradient masks**, merged as [PR #211](https://github.com/Jertoc/photolab/pull/211) at `a102ff6` (branch `feature/22-gradient-masks` from `ab91af7`, worktree `photolab-masks`; first pushed at `2e02cd6`). Linear and radial masks with seven local controls, stored as the recipe's `masks` key (version 1), rendered after the tone and before orientation, edited in a Masks tab with handles on the photo and an O overlay. No schema change.
- **Choices the plan left open:** masks combine additively in list order; malformed version-1 data makes the recipe invalid (only a newer version or unknown component is dropped and reported); radius in half diagonals, feather as the faded fraction; a mask's handles and outline show only while the Masks tab does; the six tabs are two rows of three; status 27 for the DNG refusal.
- **First review (head `2e02cd6`, not ready), fixed before the merge:** masks from a newer Photo Lab were lost on any save (now kept verbatim in `Adjustments::unknownMasks`, read-only, never pasted); a look not yet read poisoned the layer cache (now keyed on the look table applied); layers were cached for exports and thumbnails too (now only the preview); O toggled the overlay off the Masks tab; the tab grid lost TabBar's arrow keys and page tab list role. Tests added for each, plus the partial-area export path, the cache key's completeness, and a tighter overlay alignment check. Camera profiles (baked into the decoded source) and lens profiles (from the recipe's numbers) were audited and have no such cache gap.
- **Maintainer decisions after the merge (December 14, 2026):** a photo holding masks from a newer Photo Lab refuses export with a message (status 28; batch jobs fail with reason `MasksUnknown`; the DNG path too), merged as [PR #212](https://github.com/Jertoc/photolab/pull/212) at `2f25c70`; and no CLI access to masks for now, so the plan's CLI part is dropped.
- **Slice 2, feathered brush** ([plan](https://github.com/Jertoc/photolab/issues/22#issuecomment-7709908308)), on `feature/22-brush-masks` from `2f25c70` (worktree `photolab-brush`), merged as [PR #213](https://github.com/Jertoc/photolab/pull/213) at `4848193` after the review fixes below and the coordinator's follow-up `8c138bc` (brush limits measured on the stored grid; zigzag without a negative shift). A `brush` component (strokes of points, radius, feather, flow, paint or erase) at mask version 1; rendered through the gradients' layer and blend path; Add brush, Paint and Erase, Size, Feather, and Flow in the Masks tab, painting on the photo with the brush's outline following the pointer. No schema change. See [architecture](architecture.md#masks).
  - **Choices the plan left open:** a stroke's coverage is that of the path's nearest point (distance to the polyline, so no spacing artifacts and no build-up within a stroke); flow combines as `w + (1 − w)·flow·c` and erase as `w·(1 − flow·c)`; size is the radius in half diagonals, the slider 1..100 meaning size/400; points kept to 1e-5; the brush's settings live in the panel, not the recipe; Reset mask keeps the strokes (it resets the local adjustments, as for gradients); `[` and `]` scoped to a chosen brush mask on the Masks tab (they don't collide with the curve editor's, which is on the Develop tab); status 29 when the cap ends a stroke.
  - **Compatibility check:** a build of `2f25c70` opening a brush recipe written by this slice reads it as unknown masks, keeps it byte-equal as JSON through a rating save, and refuses PNG, JPEG, TIFF, DNG, and batch export.
  - **Verification:** `bin/test -j4` passed all nine suites. Mutations caught by the new tests: a reach without the radius, erase painting, a wrong prefix-cache match, strokes not mapped back through the transforms, no point spacing, no cap in the decoder or editor. Render times (this laptop): preview 1280 × 853 with 2,000 points 20.5 ms (radius 0.02) and 29.8 ms (0.1), with the 20,000-point cap 46.0 and 157.0 ms the first time; 9.6 to 13.9 ms per update while a 500-point stroke is painted; a 6000 × 4000 export 285 to 618 ms at 2,000 points, 530 and 2,823 ms at the cap.
  - **First review (head `9b6d279`, base `2f25c70`, ready with conditions), fixed in four local commits after it; `bin/test -j4` passed all nine suites:**
    - **Points format (maintainer decision, December 14, 2026):** each stroke's points are now one base64 string of a varint count and zigzag varint differences on the 1e-5 grid, replacing the JSON pairs (no catalog held them yet), with strict decoding. A recipe at the 20,000-point cap is 84 to 86 KB instead of 347 to 357 KB, about 4 times smaller. A `2f25c70` build still keeps such a recipe unchanged through a rating save and refuses its export (the earlier probe rerun with the new recipe).
    - **Map cache thrash:** hits move to the back, and a stroke's map replaces its own earlier map while it grows, so the earlier strokes' map is no longer evicted every 11 updates (148 ms spikes at the cap, radius 0.1). Over a 200-update stroke at 20,000 points, the worst update is now 13.6 ms (radius 0.02) and 16.1 ms (0.1), mean 10.3 and 11.7 ms.
    - **Hand-made recipe cost:** 20,000 points jumping between corners at size 0.001 took 2.6 s and 2.2 GB. A photo's strokes are now held to 200,000 pieces and 300 for pieces × size², which painting can't reach before the points cap except with the largest brush after about 600 half diagonals of path. That recipe is refused, and the renderer paints nothing for it (8 ms). At the limits: a preview takes 25 to 212 ms, and a 6000 × 4000 export 0.35 to 3.2 s.
    - **Test gaps:** tests for the same strokes at two render sizes, and for a drag ungrabbed mid-stroke (one step, the rest refused).
    - **Mutations caught:** cache lookup without the size; no move to the back; no replacement, or replacement of any map with the same earlier strokes; no `onCanceled`; non-canonical base64, trailing bytes, or overlong varints accepted; no work limits in `Mask::valid`, the reader, the writer, the editor, or the renderer; a coverage limit ten times higher. The decoder's range check, 5-byte varint limit, count limits, and empty check are backed by `Stroke::valid` and the byte count, so removing one alone fails no test.
    - **Known cost, left as designed:** the first preview develop after opening a photo with brush strokes paints its maps on the GUI thread, as the preview always develops; 157 ms at the 20,000-point cap with radius 0.1 (46 ms at 0.02), and up to 212 ms at the coverage limit.
  - **Manual desktop check needed:** painting with a mouse and a tablet on a real photo (smoothness while dragging, the outline cursor), on a turned, straightened, and cropped photo, the panel's height with the brush settings at the narrowest window, and a long session near the cap (recipe and catalog size).
- **Slice 3, color and luminance range masks** ([plan](https://github.com/Jertoc/photolab/issues/22)), on `feature/22-range-masks` from `4848193` (worktree `photolab-range`), merged as [PR #214](https://github.com/Jertoc/photolab/pull/214) at `d81d9d5`. `luminance` (low, high, a smoothness per end) and `color` (up to 5 Lab samples, amount) components at mask version 1, weighed from the photo developed without masks at render size; Add luminance and Add color in the Masks tab, a click on the photo picking a color and Shift-click adding one. No schema change. See [architecture](architecture.md#masks).
  - **Choices the plan left open:** luminance is CIE L* of the developed pixels taken as sRGB (D65), so the range is 0..100 and matches the color masks' L*; smoothness is a smoothstep fade over that many L* units outside each end, 0 a hard edge; the color distance is Lab with L* at half weight, so a sample selects its hue over some lightness; full weight within half the reach and none past it, the reach 2 + amount/2 (amount 0..100, default 50); samples averaged over 5 × 5 preview pixels in linear light and stored to a hundredth; a plain click replaces the samples and Shift-click adds; new masks start at Low 50, High 100, smoothness 25 each, or no samples and Amount 50. Range weights aren't cached (computed from the base each render), so the layer cache needed no new key: a layer doesn't depend on its weight. The tests' unknown-component example is now `depth` instead of `color`.
  - **Compatibility check:** the `2f25c70` build from the brush check, opening a recipe with a luminance and a color mask written by this slice, keeps it as written through a rating save and refuses export; `4848193`'s decoder knows only linear, radial, and brush, so it treats them the same way.
  - **Verification:** `bin/test -j4` passed all nine suites. Mutations caught by the new tests: weighing the output instead of the base, a range reach smaller than the photo, a hard or linear luminance fade, 16-bit pixels misread, a different color inner radius or reach, L* counted fully, low above high or a sample off Lab's bounds accepted by the reader, sampling without mapping back through the transforms, the overlay without the base, Shift ignored, a plain click adding. The decoder's own sample-count check is backed by `Mask::valid`, so removing it alone fails no test.
  - **Render times (this laptop):** a 1280 × 853 preview with 1, 2, and 3 range masks 19.2, 28.5, and 40.0 ms the first time, 11.9 to 21.6 ms with a slider moved (layers cached); a 6000 × 4000 export 419, 683, and 928 ms (no masks 156 ms).
  - **Manual desktop check needed:** sampling on real photos (sky, skin, foliage) and whether amount 0..100 spans a useful range; the luminance fade on a real photo; the Masks tab's two new rows of buttons and the range sliders at the narrowest window and in the compact layout; the overlay with a range mask on a turned and cropped photo.
- **Slice 4, add, subtract, and intersect** ([plan](https://github.com/Jertoc/photolab/issues/22), the newest comment, maintainer-approved December 14, 2026), on `feature/22-combine-masks` from `d81d9d5` (worktree `photolab-combine`), committed locally, not pushed, no PR. A mask holds 1 to 8 parts, each a component of any kind with a mode and its own invert, combined in order with soft math (add `a + b − ab`, subtract `a(1 − b)`, intersect `ab`), the mask's invert after; mask version 2 (`"parts"`) is written only when some mask has more than one part or an inverted part, otherwise version 1 byte for byte. Add, Subtract, and Intersect in the Masks tab, each offering every kind, and a parts list with each part's Invert and Remove. No schema change. See [architecture](architecture.md#masks).
  - **Choices the plan left open:** `Mask` derives from a new `MaskComponent`, its own fields the first part, so single-part code and tests are unchanged; the first part's invert is `partInvert`, separate from the mask's `invert`. In version 2 every mask of the photo is written with parts, even single ones. A version 2 recipe with nothing combined is read (the writer never makes one; re-saving writes version 1). Removing the first part makes the next the first, its mode becoming add. The parts list and the per-part Invert show only with more than one part, so a single-part mask can't be made version 2 by a redundant invert. Add, Subtract, and Intersect open one menu of kinds; the new part becomes the chosen one. A reach is the whole photo when the mask is inverted after combining; subtract never widens it. Brush maps stay keyed by size and strokes (each brush part has its own). Gestures are per mask, part, and field.
  - **Compatibility check:** builds of `2f25c70` and `d81d9d5` (scratch copies), opening a version 2 recipe written by this slice (a brush intersected with a color range and an inverted radial subtracted, beside a single-part luminance mask), read it as masks from a newer Photo Lab, keep it as written through a rating save, and refuse PNG, JPEG, TIFF, DNG, and batch export. The version 1 golden in `storesCombinedMasks` is `d81d9d5`'s own output for one mask of each kind (the whole recipe compared byte for byte).
  - **Review follow-up from #214:** a checkerboard test shows color samples are averaged in linear light, at 8 and 16 bits; averaging the encoded levels gives L* 51.4 against 74.8 and fails it.
  - **Verification:** `bin/test -j4` passed all nine suites. Mutations caught by the new tests: add without `−ab`, subtract as `ab`, the arguments of a combine swapped, part inverts ignored, the mask's invert after combining dropped, combining skipped where the weight is low, an intersected reach united, an added reach dropped, a single inverted part's reach, an inverted combined reach not the whole photo, brush points counted on the first part only, 9 parts allowed, a mask's work limits not across its parts in the renderer, encoded sample averaging, always writing version 2, a part's invert not making version 2 or not written, the first part subtracted or intersected, an extra key in a part, an unknown part type read, the writer not keeping the limits across parts, gestures not per part (two parts' drags one step), the overlay's base only for a first range part, removing the first part keeping its successor's mode, the last part removable (a crash), painting and picking not routed to the part in the editor and QML, the chosen part not following removal (a real bug the test found, fixed), a new part not chosen. Not caught alone: the decoder's own part-count check (backed by `Mask::valid`), a version 1 mask reading `"parts"` (refused anyway as not an object), and the per-part Invert's `Binding` (the rows are made again on each change, so a plain binding also works).
  - **Render times (this laptop):** one mask of 3 parts on a 1280 × 853 preview: radial, linear added, 2,000-point brush subtracted 22.1 ms the first time and 8.7 ms with a handle moved; radial, luminance intersected, brush subtracted 20.9 and 8.3 ms. A 6000 × 4000 export 437 and 347 ms (the intersect narrows the reach); no masks 159 ms.
  - **Manual desktop check needed:** building a brush limited to a color range on a real photo; the Add, Subtract, and Intersect menu with the keyboard and a screen reader; the parts list at the narrowest window and in the compact layout; handles of a non-first part on a turned and cropped photo; the overlay of a combined mask.
  - **PR [#215](https://github.com/Jertoc/photolab/pull/215):** pushed by the coordinator with `8b63e98` (the UI test's click helper waits for layout to be polished, after the test flaked 2 in 24 under load). CI green; a fresh review found it ready, with these findings, fixed in local commits after `8b63e98`:
    - **A lone inverted part:** removing parts down to one inverted part left a hidden part invert (no parts list to clear it, the mask's Invert unchecked though inverted) and kept the photo on version 2. `Mask::foldSinglePart` makes it the mask's invert, in the editor, writer, and reader; the weight is the same (`1 − (1 − w)` for `w`, up to a rounding of the last bit).
    - **The chosen part jumping:** removing a part before the chosen one left the choice on its index. The panel now follows the part (see architecture's UI bullet); removing the chosen part chooses the one before, as for masks.
    - **Test gaps:** removing the first part without its successor's invert, and the writer putting only the first part's brush points on the grid. The second was an equivalent mutant for the limits: `Stroke::pieces` measures on the grid since `8c138bc`, so taking the grid snapping out of the writer altogether passes every test; what the snapping still changes is a point within half a step past the bounds (kept on the bound), now tested for a later part.
    - **Nit:** architecture now says a new part mode needs a version bump (an unknown mode is invalid, an unknown type kept).
    - **Mutations caught by the new tests:** no invert carried from a removed first part; no fold in the editor, writer, or reader; a fold that clears the part's invert without flipping the mask's; the writer snapping only the first part; the chosen part not following, Remove of the chosen part not choosing the one before or setting no choice, and the part matched with its mode.
- **Next:** push the review fixes to PR #215, CI, a fresh review of the new head, and merge.
- **Verification:** `bin/test -j4` passed all nine suites. Render times (synthetic photo, this laptop): a 1280 × 853 preview takes 7.0 ms with no masks, 17.0 with one, 37.2 with three; moving a mask with its layers cached 8.1 and 10.0 ms; a 6000 × 4000 export 154, 288, and 439 ms.
- **Manual desktop check needed:** dragging the handles on a real photo (also turned, straightened, and cropped), the overlay's look, the tab rows and panel at the narrowest window, and the masks on a real RAW.

## Issue #21 effects refinements and glow styles

Plan for slices 1 and 2, approved by the maintainer on December 14, 2026: [issuecomment-7702626090](https://github.com/Jertoc/photolab/issues/21#issuecomment-7702626090). Details are in [architecture.md](architecture.md#glow-styles) and [architecture.md](architecture.md#grain-and-vignette-refinements).

- **Slice 1, glow styles**, merged as [PR #208](https://github.com/Jertoc/photolab/pull/208) at `4db050f` (reviewed head `6e9ccfa`, base `4782d5e`). Three Effects rows after Glow: `glowStyle` (Glow, Bloom, Halation, Diffusion; a menu on the Effects tab, `--glow-style` by name), `glowSpread` (radius × 2^(spread/50)), and `glowWarmth` (cool to warm tint). Glow is the amount for every style; the three do nothing without it, and at 0 the output is byte-identical to the old Glow (tested against a copy of the old code at 8 and 16 bits). No catalog schema change; the rows go in the Effects paste group and edit presets with Glow. Verification: `bin/test -j4` passed all nine suites; effects pass on a 24 MP synthetic photo, Glow 60, 20 cores: Glow 245 ms at 8 bits and 415 at 16 (242 and 410 before), Bloom about 275 and 445, Halation 285 and 455, Diffusion 310 and 455. Manual desktop check still needed: each style on real photos (night lights for Bloom and Halation, a backlit portrait for Diffusion) in Fit and 1:1, a preview against its export, the menu's look and keyboard use, and the panel's height at a small window size.
- **Slice 2, grain and vignette refinements**, on `feature/21-grain-vignette` from `4db050f` (worktree `photolab-grain`), committed locally, not pushed, no PR yet. Five Effects rows after Glow's, each −100 to 100 and neutral at 0: `grainSize` (cells × 2^(size/50)), `grainRoughness` (a quarter-size layer mixed in, or cells interpolated between their centers), `vignetteMidpoint`, `vignetteRoundness` (frame's ellipse toward a circle or the frame's rectangle, corners kept), and `vignetteFeather`; see [architecture](architecture.md#grain-and-vignette-refinements). The table keeps them after Glow's rows (Effects stays one run, no control's number moves); `effectPanelOrder` shows each under its parent on the Effects tab. At 0 the output is byte-identical to `4db050f` (a copy of the old code in the test, checked against `4db050f`'s output before `effects.cpp` changed, at 8 and 16 bits). Stored only when not 0, in presets and the Effects paste group; no schema change. Choices the plan left open: the ranges are all two-sided; feather is ×2 at +100 and ×¼ at −100; midpoint moves the rise by half a squared half-width; roughness weights the layers by cos and sin of roughness × π/3. Verification: `bin/test -j4` passed all nine suites. Effects pass on a 24 MP synthetic photo (Vignette −40, Grain 40, best of 4): 222 ms at 8 bits and 257 at 16 with the new controls at 0 (301 and 324 on `4db050f`), 263 and 292 with them set positive, 302 and 335 negative. Manual desktop check needed: grain size and roughness at 1:1 and in an export of a real photo (the fitted preview samples the grain, so roughness shows mostly at 1:1), the vignette's shapes on a cropped photo, and the Effects panel's height with five more sliders (the glow style menu is now below a 1160 × 760 window's fold until scrolled). **Next:** push, open the PR, CI, a fresh review, and merge.
- **Compatibility:** recipes and presets store issue #21's keys (Glow's style, spread, and warmth; the grain and vignette refinements) only when they aren't 0. The deployed `6b15746` reads only the keys it knows and ignores the rest, so it opens every recipe and drops, on its next save of a photo, any key added since it: issue #21's, and those of Detail (#19), Lens corrections and lens profiles (#18), and camera profiles and Looks (#144); that loss predates #208. Edit presets never hold the Detail, Lens, camera profile, or Look keys (those groups are kept out of presets), so for presets only issue #21's keys matter: `6b15746` refuses an edit presets file, or an imported preset, holding a preset that sets any of them, since a recipe key outside its groups fails the whole file; presets that leave them at 0 read as before. This wasn't a separate maintainer decision; it follows from the plan putting the rows in presets.

## Issue #18 lens profiles and optical corrections

Plan and maintainer decisions (December 13, 2026): [issuecomment-7687358103](https://github.com/Jertoc/photolab/issues/18#issuecomment-7687358103). Details are in [architecture.md](architecture.md#lens-corrections).

- **Slice 1, manual corrections**, merged as [PR #204](https://github.com/Jertoc/photolab/pull/204) at `8974a3b` (reviewed head `e603f36`, base `192b654`): Distortion, Lens vignetting and its midpoint, and red/cyan and blue/yellow fringe sliders in `src/imaging/lens.cpp`, before the tone and the geometry. The maintainer kept both departures from the plan: the Lens heading below the Develop sliders, and Lens out of edit presets. Review follow-up not done: no test catches the look being applied twice in Sample color or Auto tone.
- **Slice 2, defringe**, merged as [PR #205](https://github.com/Jertoc/photolab/pull/205) at `dbf58d0` (reviewed head `1137030`, base `8974a3b`; [plan](https://github.com/Jertoc/photolab/issues/18#issuecomment-7687919767)): purple and green defringe amounts and hue centers in `src/imaging/defringe.cpp`, first in `applyEffects`. Review follow-ups not done: the editor test's source fits the preview, so a downscaled preview's scale is untested; the base-skip is only checked through `rebuildsBase`; the scale test doesn't compare scales; the green-edge hue 55 sits on the range's edge; `rebuildsBase` relies on defringe being the last Lens rows.
- **Slice 3, lens profiles**, [PR #207](https://github.com/Jertoc/photolab/pull/207), on `feature/18-lens-profiles` from `a01b3f8`, reviewed at `fbad786` and `1f99ef2` ([plan](https://github.com/Jertoc/photolab/issues/18#issuecomment-7689008775); maintainer decisions: link Lensfun and use the system database; opt-in per photo). `src/imaging/lensprofile.{h,cpp}` matches the EXIF lens and wraps a per-size `lfModifier`; `lens::Geometry` composes the profile's distortion and TCA with the manual mapping in one resampling and finds the filling scale by bisection; an optional `lensProfile` recipe object; `Backend::lensProfile`, `applyLensProfile`, and `removeLensProfile` with a status line and button under the Lens heading; `--lens-profile auto|none`. See [architecture](architecture.md#lens-corrections). Choices the plan left open: the recipe also stores the camera's crop factor (the modifier needs it; a lens entry's crop factor names the calibration); exact means Lensfun's strict search found one lens name or the best one's name is the photo's lens name, loose otherwise, and Lensfun's looser search isn't used; the CLI's `auto` applies a loose match too, reporting `"match": "loose"`. `bin/test` passed (9/9). Lens pass on a synthetic 6000×4000 image, 20 cores, best of 4: manual distortion 149 ms (main: 154), manual distortion, vignetting, and fringe 190 ms (main: 175), the EF 24-105mm profile at 24 mm f/4 alone 250 ms (211 without its vignetting), and the profile with all the manual corrections 355 ms (three Lensfun calls a pixel with manual fringes). **Review fixes after `fbad786`:** paste evaluates the profile for each target's own lens and focal length and skips (and reports) other lenses; Lensfun use is serialized behind one lock (it isn't thread-safe beyond `Apply*`); a profile that corrects nothing at the photo's setting isn't offered (UI "nothing" state, CLI note); exact matching by name; the DNG refusal and the agent skill mention the profile; tests for the camera crop factor, vignetting at the source point, per-channel fringes through the profile (each checked against a mutant), paste, and the UI's noFocal and no-lens states. **Second round, after re-review at `1f99ef2` (maintainer decisions, December 14, 2026):** the edit stores the profile's interpolated numbers and renders from them alone (an entry the database drops renders as before, with a note; the missing-profile export warnings are gone); catalog schema v10 adds `source_metadata.focal_35mm` (from `Exif.Photo.FocalLengthIn35mmFilm`; existing rows NULL, since cached rows aren't re-read), which gives an unknown camera's crop factor and picks the lens calibration; re-review nits: an applied profile that corrects nothing shows as "inert", the paste-skip message covers profiles that can't be applied, out-of-range EXIF and a missing Lensfun database have their own lines. **Deploy:** v10 migrates the installed catalog on first open; deploy only after merge. **Follow-ups:** the match isn't shown in the Info tab or `photolab check`. **Manual desktop check needed:** on a real camera JPEG or RAW with a lens in the database, Apply and Remove profile, then the sliders on top, at Fit and 1:1, and an export; and a photo whose lens has none.
- **Manual desktop check needed:** the Lens sliders and defringe on a real photo with barrel or pincushion distortion and visible color fringes; the 1:1 view while dragging; and a pincushion correction's frame.
- **Done:** PR #207 merged at `4782d5e` on December 14, 2026 (head `3e3a7b6`, base `a01b3f8`), and the maintainer closed issue #18 the same day after checking the lens profiles on real photos.
- **English only (maintainer request, December 13, 2026):** the Danish and Arabic translations, the English catalog, the translator, and the right-to-left layout are removed in [PR #206](https://github.com/Jertoc/photolab/pull/206); see project memory. Follow-ups and open checks elsewhere in this handoff that concern only Arabic, Danish, or right-to-left layout are obsolete (where an item also names an English problem, that part still stands).

## Issue #20 histogram, clipping, and scopes

Plan (December 13, 2026, local time): [issuecomment-7685740638](https://github.com/Jertoc/photolab/issues/20#issuecomment-7685740638). There is no catalog, recipe, or export change, so nothing needed a maintainer decision. Details are in [architecture.md](architecture.md#histogram-clipping-and-scopes).

| PR | Reviewed head | Merged | What |
| --- | --- | --- | --- |
| [#200](https://github.com/Jertoc/photolab/pull/200) | `729216d` | `c1774b3` | 1: `scopes.cpp` (RGB histograms, BT.601 Cb/Cr vectorscope, clipping counts, clipping overlay), `Backend::scopes`, provider `clipping/` |
| [#201](https://github.com/Jertoc/photolab/pull/201) | `8f886f2` | `1644ac6` | 2: the mode box (Luminance, RGB, Vectorscope), Clipping toggle with J, the readout, en/da/ar, README |

- **Reviews.**
  - #200's first review was Ready but found that the vectorscope clamped unscaled differences to a square, which piled saturated colors into corners at the wrong angle, and that the export test could not fail. Both were fixed before merge: Cb/Cr with a per-primary angle test, and the overlay requested through the provider with black, not blue, exported shadows.
  - #201's first review found that the mode reset when the language changed, and that a text replacement had changed the camera profile and Look rows from eliding to wrapping. Both were fixed and re-reviewed Ready.
- **Manual checks.** My offscreen screenshots in English, Danish, and Arabic at 1280×800 and 800×620 found "Vectorscope" and the Arabic readout clipped in the first layout. The box now takes its own row and the readout is two wrapping lines.
- **Measurements:** `readScopes` takes about 5 to 11 ms at 1280×1280 on the GUI thread in every refresh, and the overlay about 3 ms, only while shown. The panel copies the scopes map 80 ms after the last revision.
- **Still open** (non-blocking):
  - The overlay is also hidden while picking a point; the comment at the top of `PhotoView.qml` and the architecture Panel bullet don't say so yet.
  - No test covers hiding while picking.
  - The Arabic "<0.1٪" assumes Latin digits.
  - The Arabic word for Clipping (القص اللوني) shares a root with Crop and needs a native speaker's check.
  - The README screenshot doesn't show the new row.
  - The Canvas still repaints on each refresh, from the luminance histogram.
  - In Arabic the combo boxes' text touches their right border (predates #20).
  - The overlay `Image` must stay synchronous (the provider isn't asynchronous, and `clippingImage` fills a GUI-thread cache).
- **Unverified:** a manual Wayland run, a screen reader's output for the graph, and the readings on real photos.

## Unfinished work and known issues

- **Next task:** issue #22 slice 4, add, subtract, and intersect, on `feature/22-combine-masks`: push, PR, CI, a fresh review, and merge (see its section). Slice 3 merged as [PR #214](https://github.com/Jertoc/photolab/pull/214) at `d81d9d5`, slice 2 as [PR #213](https://github.com/Jertoc/photolab/pull/213) at `4848193`. Slice 1 merged as [PR #211](https://github.com/Jertoc/photolab/pull/211) at `a102ff6` and its export follow-up as [PR #212](https://github.com/Jertoc/photolab/pull/212) at `2f25c70`. Issue #21 slice 2 merged as [PR #209](https://github.com/Jertoc/photolab/pull/209) at `8e4ff8c`. Issue #18 is closed (PR #207 merged at `4782d5e`). No open issue has implementation work waiting: #131's DNG export is merged and the issue waits only on the maintainer's check of a real-camera DNG in darktable or Lightroom, #132 (export provenance) is parked by maintainer decision because no C2PA library is packaged for Arch. A new feature would come from a roadmap issue (#22 to #43). Issue #144 is closed; trying real camera RAWs and vendor files is still worth doing (see above). The local app at `~/.local/bin/photolab` runs `6b15746` (catalog schema v9); `main` is ahead with the #144, #18, #19, and #20 work, none of it deployed. Issue #114 waits on the maintainer's manual checks. Optional follow-ups from the #128 review: draw the watermark on a layer the size of the text box rather than the whole image (about 192 MB less at 48 MP), and include `<cmath>` in `backend.cpp` explicitly. Manual Wayland checks pending for the maintainer: the export dialog (presets, file name, Export shown, sharpening, watermark), the sharpening and watermark on real photos, and an exported TIFF in another app.
- **Flaky tests**, fixed in [PR #210](https://github.com/Jertoc/photolab/pull/210), merged at `ab91af7`.
  - `UiTests::windowLoadsAndAnswersTheKeyboard` (both "Compared values are not the same" failures, the 15x20 crop): the test reopens crop after Escape. When a frame was rendered between Escape and C, `cropLaidOut` passed on stale geometry (the crop tools still where the first crop laid them out, the photo still sized for editing), and the drag landed on a smaller overlay, cropping 15x20 or 13x16 instead of 10x16. A 100 ms wait between Escape and C made it fail 5 of 5 times. `cropLaidOut` now also requires that nothing waits to be polished (`QQuickTest::qIsPolishScheduled`, so the tests link Qt6::QuickTest), and the drag's points are taken each time crop opens. Each run pinned to one CPU beside three busy loops: 12 of 140 runs failed before, 0 of 160 after.
  - `photolab_editor_tests`: the function that failed in the `-j4` run is still unknown. On 2 or more CPUs, 150 full runs under load passed, so that failure isn't reproduced. Pinned to one CPU, `metadataReadFinishingDuringATransfer` failed every time, because its held read took the only thread pool worker the transfer needed. The test now raises the pool's maximum by one while it runs; 0 of 20 one-CPU runs fail. After both fixes, 12 rounds of `ctest -j8` beside 20 unpinned busy loops passed: 108 of 108 suite runs. If the suite fails again, rerun it with `-o file,txt` to capture the function.
- **Remaining review findings.** None has an issue yet; each needs one, or a fix PR, before it is fixed.
  - Merge gate: GitHub cannot pin a merge's base, so a `main` that moves between the final check and the merge is only detected afterwards. Branch protection's "require branches to be up to date" setting would close that window. Changing it is a maintainer decision.
  - Catalog: the `folder` column is empty for migrated photos.
  - Every preview, thumbnail, compare, and detail load hashes the whole original.
  - Copy import: a crash during the copy fallback can leave a partial file under the published name, and cancellation isn't checked during that copy.
  - Smart collections: opening one replaces the session filters (a product decision).
  - UI: Tab doesn't reach the filter row from the grid.
  - Tests: two Hyprland "nothing happens" checks use fixed waits, and the grid shortcuts P, U, and 0 are untested in the window.
  - GitHub issue bodies for older issues still say "The maintainer approves and merges", which predates the agent merge workflow in AGENTS.md.
- **Catalog limitations:** Undo history keeps the last 100 steps per photo (schema v8, issue #16). A virtual copy is a catalog record sharing its original's file (schema v9). Schema v10 (issue #18, PR #207) adds `source_metadata.focal_35mm`; existing cached rows keep it unknown. Backups contain catalog data and edit recipes. Offline previews rebuild from online originals and may be evicted. A second GUI process cannot take the same catalog lock. Photo Lab does not yet forward file-open requests to the first window.
- **Performance and fidelity risks:** Thumbnail work can decode entire source files, and some preview rendering runs on the UI thread. The current renderer works in 8-bit sRGB. Profile performance before redesigning the preview scheduler, and get approval before changing recipe compatibility or color behavior. [Full feature backlog](roadmap.md)

## Preview benchmark

In one headless run per version using the same 80 synthetic JPEGs at 12–24 MP, time to the first editable photo during import went from 3,803 ms to 79 ms. Peak import memory went from 479 MiB to 254 MiB. On reopen, time to the first editable photo went from 75 ms to 99 ms and peak memory went from 172 MiB to 247 MiB. The original version loaded all 80 thumbnails, while the updated probe requested eight. These figures describe that workload and measure backend readiness.

## Architecture and environment

| Area | Where to look |
| --- | --- |
| App and CLI | [`src/app/`](../src/app/main.cpp) wires together the Qt desktop and headless CLI. |
| Editor and storage | [`src/editor/`](../src/editor/backend.cpp) owns photo state, asynchronous tasks, undo, catalog and recovery. |
| Imaging | [`src/imaging/`](../src/imaging/develop.cpp) contains decoding, the shared tone/rotation → crop → effects pipeline, and file writing. |
| UI and Linux | [`src/ui/`](../src/ui/Main.qml) is Qt Quick/QML with Material controls, in English only. [`src/platform/`](../src/platform/portalfilepicker.cpp) handles the Linux file picker and Omarchy theme and Hyprland integration. |
| Build dependencies | C++17 compiler, CMake (declared minimum 3.21), pkgconf, Qt 6 including Qt Quick and Qt SQL/QSQLITE, LibRaw, libtiff (since #131), libavif 1.3 or newer, libjxl 0.10 or newer (since #130), Exiv2 0.28 or newer, and Lensfun with its database (since #18). The native chooser uses XDG Desktop Portal. The [Arch CI workflow](../.github/workflows/test.yml) lists the packages used in CI. |

```sh
bin/build
bin/test
bin/test -V
omarchy agent look app -- ./build/photolab
```

`bin/test` builds and runs CTest offscreen. Qt and the test suite use local sockets. Run tests against temporary catalogs and sample images. Installing a reviewed build into the launcher is a separate action using `cmake --install build --prefix ~/.local`. [Architecture details](architecture.md)

## Update this handoff

Keep the snapshot practical. After significant work, update the issue and PR, branch and SHA, completed work, unresolved decisions, and the next concrete action. List unstaged or staged files and who owns them if work is in progress. Record test commands and what passed or remains unverified. Keep durable decisions in [project memory](project-memory.md) and use the handoff for the current session state. Keep photos, catalog contents, credentials, and unrelated debug logs out of this file.
