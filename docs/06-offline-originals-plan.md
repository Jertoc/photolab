# Issue #6 · Offline previews and relinking

Save a bounded, disposable fitted preview and source fingerprint outside the catalog database. Show the cached photo with its current recipe when the original is disconnected, and keep edit and full-size export controls unavailable. A relink must match the cached source fingerprint and dimensions. It updates only the existing catalog row's location and folder. Keep the ID, recipe, selection, import order, and original file intact.

Previews are local to the catalog path and can be rebuilt from online originals. They are excluded from catalog backups. An uncached offline original can be reloaded if it returns to its saved path.
