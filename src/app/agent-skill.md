---
name: photolab
description: Inspect or develop local photos with the Photo Lab command line.
---

Run `photolab check INPUT --json` to verify a photo decodes and retrieve its dimensions and capture metadata (`metadata`: capture time, UTC offset, camera, lens, exposure; missing values are null). Add `--include-location` only when the user wants the GPS position.
Use `photolab export INPUT OUTPUT --json` with explicit adjustments from `photolab --help`. Add `--include-metadata` to embed the sidecar's title, caption, creator, copyright, keywords, and the capture time, and `--include-location` only when the user wants the GPS position in the exported file.
Add `--quality 1-100` (JPEG only; default 95) or `--long-edge PIXELS` (scales down to fit, never up) only when the user asks for a quality or size, and `--sharpen off|low|standard|high` only when they ask for sharpening. Add `--watermark TEXT` (with `--watermark-position`, `--watermark-size 1-20`, `--watermark-opacity 10-100`) only when the user asks for a watermark, using the text they give. Use `--preset NAME` when the user names a saved export preset; a preset can include the GPS position, so mention that before using one for a file the user will share. Export JPEG, PNG, or TIFF (8-bit RGB, lossless; `.tif`) to a new path, or give a folder as OUTPUT with `--name-template` and `--format` to have Photo Lab pick a free name (read it from the JSON `path`). Export refuses an existing destination; add `--overwrite` only when the user explicitly wants to replace that file. Photo Lab never replaces the input photo.
