# Photo Lab implementation guides

This index covers every GitHub issue in the December 9, 2026 snapshot. GitHub holds the live issue status. Before starting, read [AGENTS.md](../../AGENTS.md), [the handoff](../HANDOFF.md), [the architecture guide](../architecture.md), and the one guide for your assigned issue.

Give your coding agent this prompt and replace `NN` with your issue number. Naming the issue authorizes delivery under [AGENTS.md](../../AGENTS.md#issue-delivery).

> Deliver issue #NN through its acceptance criteria. Read AGENTS.md, docs/HANDOFF.md, and docs/issues/NN.md. Check the current Git branch, worktrees, local changes, and issue or pull request status. Plan the slices, run tests and independent review, and continue through fixes, pushes, and merges under the Photo Lab issue delivery workflow. Stop for decisions AGENTS.md reserves for the maintainer.

## Work one slice at a time

1. Confirm the target base, the active implementer, and the exact acceptance checks. If GitHub is unavailable, record which statuses or commits you could not verify. Review existing dirty files before building or switching branches.
2. Follow the [delivery workflow](../development-workflow.md). Continue the assigned branch if it already holds the slice. Otherwise use a feature branch from the verified base. Get maintainer approval, recorded on the issue, for decisions AGENTS.md reserves for the maintainer: catalog schema, compatibility guarantees, major module boundaries, migrations affecting user data, credentials or permissions, and destructive or history-rewriting actions, and also for new dependencies, recipe compatibility, or processing providers. Start the following slice once this one is tested, independently reviewed, and merged.
3. Keep originals and existing outputs safe. Use temporary catalogs and synthetic fixtures. Preserve old catalog recipes, keep image processing shared by CLI and GUI, and put expensive work outside the UI thread.
4. For QML, check the actual Qt property types, register new resources in `src/resources.qrc`, keep user-visible strings in `qsTr()` (the app is English only), and take colors, sizes, and controls from the [design system](../architecture.md#design-system). Run `bin/test` to load the real QML window. Render the rebuilt binary offscreen and look at the affected UI in compact and normal layouts. Exercise keyboard behavior where the change affects it. A C++ build alone cannot catch unsupported QML properties or clipped controls.
5. Record tests, manual checks, gaps, reviewed SHA and follow-up in the handoff. Commits, pushes, review fixes, and merges through `bin/finish-pr` are covered by the issue authorization in AGENTS.md. Link partial work to its issue and leave it open.

Issues #4 through #8 are complete. Check [the handoff](../HANDOFF.md) for the next issue and any local work that is not on GitHub. Provider-backed features start with a decision and offline test fixtures.

## Library, culling, and delivery

- [#4 Persistent photo catalog and edit recovery](04.md)
- [#5 Library grid, folder browsing, and scalable previews](05.md)
- [#6 Import workflow and offline originals](06.md)
- [#7 Manual culling, compare, and survey views](07.md)
- [#8 Albums, stacks, search, and smart collections](08.md)
- [#9 Photo metadata, keywords, and sidecars](09.md)
- [#10 Advanced export settings and presets](10.md)
- [#11 Batch export queue](11.md)

## Develop tools and color

- [#12 High-bit-depth RAW and color-managed processing](12.md)
- [#13 Tone curve, white balance, and tonal endpoints](13.md)
- [#14 Color mixer, sampled colors, and color grading](14.md)
- [#15 Presets, copy and paste, and batch editing](15.md)
- [#16 Edit history, named versions, and reference views](16.md)
- [#17 Crop refinements and perspective correction](17.md)
- [#18 Lens profiles and optical corrections](18.md)
- [#19 Sharpening and traditional noise reduction](19.md)
- [#20 Histogram, clipping warnings, and color scopes](20.md)
- [#21 Effects refinements and glow styles](21.md)

## Local edits, AI, and photo merge

- [#22 Manual masking and local adjustments](22.md)
- [#23 Automatic subject, sky, and object masks](23.md)
- [#24 Healing, cloning, and spot correction](24.md)
- [#25 Depth-based lens blur](25.md)
- [#26 Machine-learning denoise, sharpening, and upscale](26.md)
- [#27 AI retouching and generative tools](27.md)
- [#28 HDR bracket merge and HDR editing](28.md)
- [#29 Panorama and HDR panorama stitching](29.md)

## Capture, media, and presentation

- [#30 Map and geotagging tools](30.md)
- [#31 Tethered capture and live view](31.md)
- [#32 Assisted culling, duplicate detection, and people search](32.md)
- [#33 Video browsing, trimming, and color adjustment](33.md)
- [#34 External editors, plug-ins, and publishing](34.md)
- [#35 Soft proofing and photo printing](35.md)
- [#36 Slideshow presentation](36.md)
- [#37 Photo books and multi-page layouts](37.md)
- [#38 Web galleries and portfolio export](38.md)

## Connected workflows and learning

- [#39 Optional cloud backup and cross-device sync](39.md)
- [#40 Shared albums and collaboration](40.md)
- [#41 Web and mobile companion workflows](41.md)
- [#42 Workspace customization and guided learning](42.md)

## Roadmap tracking

- [#43 Photo Lab roadmap · Lightroom feature backlog](43.md)
