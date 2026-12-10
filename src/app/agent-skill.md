---
name: photolab
description: Inspect or develop local photos with the Photo Lab command line.
---

Run `photolab check INPUT --json` to verify a photo decodes and retrieve its dimensions.
Use `photolab export INPUT OUTPUT --json` with explicit adjustments from `photolab --help`.
Export JPEG or PNG to a new path. Export refuses an existing destination; add `--overwrite` only when the user explicitly wants to replace that file. Photo Lab never replaces the input photo.
