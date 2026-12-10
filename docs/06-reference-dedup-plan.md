# Issue #6 · Exact duplicate detection for reference import

[GitHub issue](https://github.com/Jertoc/photolab/issues/6) · [Development workflow](development-workflow.md)

Status · Maintainer approved. Implemented locally.

## Outcome

When importing photos by reference, Photo Lab keeps the first catalog entry for a readable original and skips byte-identical copies, including copies with different names or in different folders. A different file of the same size remains importable. The reference importer continues to publish the first accepted photo while the rest of the batch runs.

This slice covers reference imports from the native picker, drag and drop, and command-line file opening through the shared importer. Copy mode, relinking, and persisted offline previews are later slices of issue #6.

## Implementation

1. Keep the canonical-path check in `Backend::importPhotos`. Pass a snapshot of existing original paths to the existing import worker.
2. On the worker, group readable originals by file size. Compute streaming SHA-256 hashes lazily for candidates in matching size groups, and reuse hashes within that import. Compare both existing catalog originals and files accepted earlier in the same batch. Keep the earliest accepted reference. A missing or unreadable catalog original provides no content match. If a file changes while fingerprinting it, do not use that fingerprint as duplicate evidence.
3. Publish accepted photos through the existing batches. Keep source files and existing catalog entries untouched. Use a separate count for exact duplicates in the import result so users can distinguish them from unreadable or unsupported imports. Update the existing translations for any new status text.

All fingerprints live in the current import worker. The catalog format and backup compatibility stay the same.

## Verification

- Import a fixture twice under the same path, then from a different name and folder. Verify one catalog entry, retained selection and edits, and unchanged source hashes.
- Cover same-batch duplicates and duplicates against an existing catalog after reopening it. Use different same-length files to exercise the hash comparison.
- Cover a missing catalog original, invalid files, and mixed batches. Check that a missing original remains in the catalog and that a readable import succeeds.
- Run `bin/test`, including the progressive import and 1,000-photo QML tests. Verify the picker status in a temporary desktop session and record CI on the exact PR head.
