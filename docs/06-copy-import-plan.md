# Issue #6 · Cancellable copy import

[GitHub issue](https://github.com/Jertoc/photolab/issues/6) · [Reference import PR #55](https://github.com/Jertoc/photolab/pull/55)

Status · Maintainer approved. Implemented locally on `feature/6-copy-import`.

## Outcome

In the existing file-selection confirmation, users can keep **Reference in place** or choose **Copy to folder** and select an existing destination folder. Copy mode catalogs the verified copies under their original basenames. If a destination name is occupied, the app uses a numbered suffix. Cancelling keeps completed imports and removes the partial copy in progress. The original files remain untouched.

Folder and card browsing, custom naming and subfolder templates, relinking, and offline previews remain follow-up slices.

## Implementation

1. Extend the existing desktop portal file picker and confirmation dialog with a destination-folder choice for copy mode. Validate the local destination in the backend and keep reference mode the default. Drag and drop and command-line file opening continue to reference photos in place.
2. Reuse the background import worker, progressive catalog publication, and exact-duplicate detection. Check source files before writing copies and skip exact duplicates already represented by the catalog or accepted in the batch. If the source is already in the chosen destination folder, import it by reference.
3. Stage each copy in the destination directory. Copy in chunks, verify the source version and staged content, then publish the final filename using a same-directory operation that atomically refuses an existing target. Retry collisions with a numbered suffix. Files become eligible for catalog publication only after the final copy is in place.
4. Expose Cancel during copy work. The worker stops before starting another file, and checks cancellation between chunks. A file published before cancellation remains part of the completed result. Report completed, skipped, failed, and cancelled work. If a catalog save fails after file publication, preserve the completed copy and use the existing catalog-save retry path. Keep the catalog schema and backup format unchanged.

## Verification

- Import the same photos twice and verify duplicate handling, preserved original and copy hashes, and references to the destination copies after reopening the catalog.
- Exercise a name collision, an occupied numbered suffix, a source already in the destination, a missing/unwritable destination, and a source changed or disconnected during copying.
- Cancel during a staged copy and after at least one file finishes. Verify the staged copy is removed, finished entries reopen, and previously existing files remain intact.
- Run `bin/test`, verify the picker and cancellation flow with an isolated desktop catalog, and record CI on the exact PR head.
