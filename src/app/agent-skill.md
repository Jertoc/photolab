---
name: photolab
description: Inspect or develop local photos with the Photo Lab command line.
---

Run `photolab check INPUT --json` to verify a photo decodes and retrieve its dimensions and capture metadata (`metadata`: capture time, UTC offset, camera, lens, exposure; missing values are null). Add `--include-location` only when the user wants the GPS position.
Use `photolab export INPUT OUTPUT --json` with explicit adjustments from `photolab --help`. Add `--include-metadata` to embed the sidecar's title, caption, creator, copyright, keywords, and the capture time, and `--include-location` only when the user wants the GPS position in the exported file.
Export JPEG or PNG to a new path. Export refuses an existing destination; add `--overwrite` only when the user explicitly wants to replace that file. Photo Lab never replaces the input photo.
