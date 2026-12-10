# Photo Lab project memory

Read this before planning a change. Keep durable decisions here and use GitHub Issues and pull requests for task status, implementation plans, and individual review findings.

## Current decisions

- Photo Lab is a Qt Quick desktop app for Omarchy. It follows the active Omarchy theme and language and uses the native file chooser.
- The SQLite catalog persists photo references, import order, selected photo, and each photo’s current edit recipe. Undo history is session-local. Export creates a full-resolution JPEG or PNG copy and protects imported originals.
- The desktop app and CLI share the image renderer. Tone and rotation run first, crop uses rotated coordinates, and effects apply to the cropped frame.
- The [architecture guide](architecture.md) defines where editor state, imaging logic, platform integration, and Qt Quick UI belong.
- `bin/test` builds the app and runs the offscreen suite. GitHub Actions runs it for PRs and pushes to `main` using packages from Arch. [CI setup](https://github.com/Jertoc/photolab/pull/1)
- Photo Lab retains one selected original preview and uses a 64 MiB cache for thumbnails requested by visible filmstrip items. New library views should use the incremental photo model and release thumbnail requests when items leave view. Thumbnail generation can still require a full source decode. [Preview PR #48](https://github.com/Jertoc/photolab/pull/48)
- Detail view opens in Fit. The 1:1 view renders full-resolution source pixels off the UI thread, keeps one full-resolution render in flight, and releases its image on returning to Fit or the grid. Crop continues to use the fitted preview. [Detail zoom PR #54](https://github.com/Jertoc/photolab/pull/54)
- Reference import compares exact content with temporary worker-owned fingerprints. Missing originals provide no duplicate match, and duplicate detection keeps the existing catalog entry and edit recipe. [Reference import PR #55](https://github.com/Jertoc/photolab/pull/55)

- Library ratings, pick/reject flags, and color labels persist by catalog photo ID. Compare and survey use session-local review marks. Survey removal only removes a review reference.

- Manual albums and the Quick Collection store ordered references to stable catalog photo IDs. A photo can belong to multiple albums, and removing a membership leaves the photo and its other memberships in the catalog.

- Stack membership is independent of manual albums and uses ordered photo IDs. Expanded stack state is session-local. Smart collections persist validated filter rules and reevaluate against the current library metadata. A new smart collection needs at least one condition; the sort order alone is not one. Existing catalogs with an empty rule still load. [PR #65](https://github.com/Jertoc/photolab/pull/65)

- Stacks keep library order whatever order photos were marked in, and the earliest photo is the cover. Keyword rules for smart collections belong to issue #9 by maintainer decision. [PR #65](https://github.com/Jertoc/photolab/pull/65)

- Loading a catalog or validating a backup drops stacks left with fewer than two members, keeping a photo only in its first stack by album order, instead of rejecting the catalog. Saves stay strict, and photos, albums, and smart collections are untouched.

- Backup validates before restore. Restoring over a readable catalog first saves a SQLite backup copy of it in `catalog-recovery/before-restore-*/` next to the active database, and is refused while journal files exist. It holds an exclusive SQLite lock on the active catalog from that copy until the swap, so it is refused while another SQLite client has a transaction open. A restore that fails after preserving the catalog names the preserved folder in its error and sets the recovery path; the copy is never deleted. Recovering an unreadable catalog keeps the unreadable file and its SQLite companion files together in the recovery folder. [PR #46](https://github.com/Jertoc/photolab/pull/46)

- Offline originals: cached 512 px previews and SHA-256 source fingerprints live in `<catalog>.previews` (128 MiB cap). Eviction keeps the fingerprint. A source whose bytes no longer match is offline, and relinking requires a matching fingerprint. When a file at the saved path decodes at the same size but its bytes changed, for example after a metadata edit in another app, Photo Lab offers "Use the changed file". Only on that confirmation does it record the new fingerprint, keeping the photo ID and edits. Files of a different size are never offered. The maintainer chose this rule on December 10, 2026. [PR #59](https://github.com/Jertoc/photolab/pull/59), [PR #60](https://github.com/Jertoc/photolab/pull/60)

- Fingerprint checks skip re-hashing an original while its size, modification time in nanoseconds, device, and inode all equal the values recorded at its last successful verification. Any difference triggers a full SHA-256 check, and only a match records the new values. A stamp is recorded only once the file's modification time is at least two seconds in the past, so a write in the same timestamp tick on coarse filesystems such as FAT, exFAT, or SMB is still caught. A tool that rewrites a file but restores its exact size and timestamp goes undetected until something changes the stamp; no periodic full check runs. The stamp persists in a `.verified` file beside the preview record, so records without one still load and need one full hash. The maintainer approved this rule on December 10, 2026, in issue #85.
- `Backend` is a facade over the editor parts in `docs/architecture.md`, approved by the maintainer on December 10, 2026, in issue #85. New editor features go in the owning part, and the signal-order fixture is a behavior contract.

- Catalog schema v7 (approved by the maintainer on issue #9, December 10, 2026) stores editable metadata, keywords, and a cache of each file's source metadata in their own tables, keyed by photo ID with cascading deletes. A `CatalogPhoto` whose `metadata` or `source` is `nullopt` leaves the stored rows untouched, so a save path that doesn't carry metadata can never wipe it; only an explicit value replaces them. Keywords are flat and unique by their case-folded Unicode NFC form (`name_key`; "ß" and "ss" stay distinct), and unused ones are removed in the same save. A capture time's UTC offset is stored only when the file states it, and is never guessed from a time zone. The metadata reader and the catalog share the plausible ranges in `src/metadata/limits.h`: the reader drops a value outside them, so nothing it returns can make a save fail. Builds before v7 can't open an upgraded catalog; `bin/deploy-local` snapshots an older catalog as `pre-v7-*.sqlite3` beside it before installing a v7 build. [Issue #9](https://github.com/Jertoc/photolab/issues/9)

- The Info tab never shows a photo's GPS coordinates by default: it says "Location recorded", and the coordinates appear only when the user chooses "Show location", for that photo. `Backend.sourceMetadata` carries no coordinates; only `sourceLocation()` does. Export likewise excludes GPS unless asked (issue #9 maintainer decision). [Issue #9](https://github.com/Jertoc/photolab/issues/9)
- Metadata edits (title, caption, creator, copyright, capture-time override) are saved when a field is committed and are not part of the adjustment undo history. The source metadata cache is filled at import, or lazily when an older photo's original next loads; a failed read is stored and retried only when the original's fingerprint changes (accepting a changed file). [Issue #9](https://github.com/Jertoc/photolab/issues/9)

- `bin/finish-pr` merges only a head that contains the reviewed `main`, so the tree CI tested is the tree that merges. When `main` moves, update the branch, rerun CI, and review again. [PR #66](https://github.com/Jertoc/photolab/pull/66)

## After a merge

Add or update a decision when the change affects future work. Record the decision, any consequence a future contributor needs to know, and a link to the merged PR. Keep feature progress and completion in the linked issue.
