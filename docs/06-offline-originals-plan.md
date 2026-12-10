# Issue #6 · Offline previews and relinking

Save a bounded, disposable fitted preview and source fingerprint outside the catalog database. Show the cached photo with its current recipe when the original is disconnected, and keep edit and full-size export controls unavailable. A relink must match the cached source fingerprint and dimensions. It updates only the existing catalog row's location and folder. Keep the ID, recipe, selection, import order, and original file intact.

Previews are local to the catalog path and can be rebuilt from online originals. They are excluded from catalog backups. An uncached offline original can be reloaded if it returns to its saved path.

The cache keeps up to 128 MiB per catalog beside the database, using an app-created and marked directory. It keeps newer records first and prunes periodically during import. Linux source change notifications refresh the selected photo. Full-resolution comparison and export verify the cached identity again when a fingerprint exists.

Future editable offline previews need a separate plan for which edit controls work at reduced resolution, durable preview retention, and what happens when the full-resolution original returns. Watch folders should be opt-in and reuse the selective import and duplicate checks, with a plan for unplugged media and asynchronous changes.
