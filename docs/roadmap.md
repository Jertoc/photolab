# Photo Lab feature roadmap

The roadmap uses Lightroom desktop and Lightroom Classic as references and tracks mobile and web capabilities separately. Photo Lab will use its own interface and compatible or independently implemented tools. Cloud services and model-backed features require a provider, licensing, privacy, and hardware decision during planning.

Issues #4 through #25 are complete: the library and catalog, metadata, export and the batch queue, the develop, color, lens, detail, and effects tools, history and versions, masks with automatic selections, retouching, and lens blur. So are these later additions: file and folder management (#232), metadata filters and custom sort (#234), IPTC fields and metadata presets (#235), camera calibration (#237), import templates and watch folders (#240), automatic Upright (#241), multiple catalogs and scheduled backups (#243), and the redesigned interface (#253, #254, and #255).

Issues #26 through #42 are open, with smaller follow-ups tracked as [open issues](https://github.com/Jertoc/photolab/issues). The table's scopes are the original plans; an issue's follow-ups hold what it left out. [The handoff](HANDOFF.md) has the current state. Break larger issues into smaller pull requests when their components can be tested independently.

Before starting the next major feature, run the local and GitHub Actions test suite, record a manual check where it matters, and have a fresh AI session review the exact commit. Merges follow the [delivery workflow](development-workflow.md), then the issue status and any durable project decisions are updated.

[GitHub tracking issue](https://github.com/Jertoc/photolab/issues/43) · [Per-issue implementation guides](issues/README.md)

## Feature backlog

### 1. Library, culling, and delivery

| Issue | Feature | Scope |
| --- | --- | --- |
| [#4](https://github.com/Jertoc/photolab/issues/4) | Persistent photo catalog and edit recovery | Create a versioned, local catalog for imported paths and non-destructive adjustments. Include backup and restore in the catalog plan. |
| [#5](https://github.com/Jertoc/photolab/issues/5) | Library grid, folder browsing, and scalable previews | Add a thumbnail grid, folder navigation, one-photo detail view, fit and 1:1 zoom, and a bounded preview cache. Include keyboard and assistive navigation. |
| [#6](https://github.com/Jertoc/photolab/issues/6) | Import workflow and offline originals | Add a selective folder/card import with reference or copy mode, duplicate checks, organization and rename rules, and relinking. Plan watch folders and editable offline previews as later slices. |
| [#7](https://github.com/Jertoc/photolab/issues/7) | Manual culling, compare, and survey views | Add ratings, pick and reject flags, color labels, side-by-side comparison, multi-photo survey, and keyboard shortcuts. Consider a secondary display after the core flow. |
| [#8](https://github.com/Jertoc/photolab/issues/8) | Albums, stacks, search, and smart collections | Create manual albums, a quick collection, stacks, sorting, filters, and saved filter rules that automatically update membership. |
| [#9](https://github.com/Jertoc/photolab/issues/9) | Photo metadata, keywords, and sidecars | Read camera and exposure metadata, edit captions, copyright, capture time, keywords, and IPTC fields, and import or export supported XMP sidecar fields. |
| [#10](https://github.com/Jertoc/photolab/issues/10) | Advanced export settings and presets | Extend existing JPEG and PNG export with quality, resize, filename templates, color profiles, metadata and GPS controls, output sharpening, and watermarks. Add TIFF, AVIF, JXL, PSD and DNG where format support is feasible. Treat provenance credentials as a separately tested follow-up. |
| [#11](https://github.com/Jertoc/photolab/issues/11) | Batch export queue | Queue multiple selected photos or an album with per-item progress, retry, cancellation, and safe collision handling. |

### 2. Develop tools and color

| Issue | Feature | Scope |
| --- | --- | --- |
| [#12](https://github.com/Jertoc/photolab/issues/12) | High-bit-depth RAW and color-managed processing | Move precision-critical processing beyond the current 8-bit sRGB conversion. Add camera and creative profiles, supported camera calibration, and wider color handling. Validate extra import formats such as HEIF, TIFF, PSD and PSB separately. |
| [#13](https://github.com/Jertoc/photolab/issues/13) | Tone curve, white balance, and tonal endpoints | Extend the Develop controls with whites, blacks, temperature and tint, white-balance sampling, RGB and parametric curves, and a reproducible automatic tone option. |
| [#14](https://github.com/Jertoc/photolab/issues/14) | Color mixer, sampled colors, and color grading | Add HSL per color range, vibrance, sampled-color range refinement, monochrome mix, and separate grading for shadows, midtones, and highlights. |
| [#15](https://github.com/Jertoc/photolab/issues/15) | Presets, copy and paste, and batch editing | Save and manage reusable edit presets, choose fields to copy, synchronize edits across selections, and set import defaults. Add adaptive presets after automatic masks are available. |
| [#16](https://github.com/Jertoc/photolab/issues/16) | Edit history, named versions, and reference views | Expose persistent history, named snapshots, virtual copies that share originals, and before/after and reference-photo comparisons. |
| [#17](https://github.com/Jertoc/photolab/issues/17) | Crop refinements and perspective correction | Extend crop and rotation with aspect-ratio locks, handles, overlays, straighten, flip, and guided vertical/horizontal perspective corrections. |
| [#18](https://github.com/Jertoc/photolab/issues/18) | Lens profiles and optical corrections | Add profile-based distortion and vignetting correction, chromatic aberration reduction, defringe, and manual overrides for unknown lenses. |
| [#19](https://github.com/Jertoc/photolab/issues/19) | Sharpening and traditional noise reduction | Add detail sharpening with radius and edge masking, plus separate luminance and chroma noise controls. |
| [#20](https://github.com/Jertoc/photolab/issues/20) | Histogram, clipping warnings, and color scopes | Extend the current luminance histogram with RGB views, shadow and highlight clipping overlays, and a vectorscope. |
| [#21](https://github.com/Jertoc/photolab/issues/21) | Effects refinements and glow styles | Extend the existing Texture, Clarity, Dehaze, Vignette, Grain, and Glow panel with bloom, halation and diffusion variants, glow spread and tint, and controls for grain and vignette shape. |

### 3. Local edits, AI, and photo merge

| Issue | Feature | Scope |
| --- | --- | --- |
| [#22](https://github.com/Jertoc/photolab/issues/22) | Manual masking and local adjustments | Add feathered brush, linear and radial gradients, color and luminance range masks, add/subtract/intersect, inversion, overlay, and local tone/color controls. |
| [#23](https://github.com/Jertoc/photolab/issues/23) | Automatic subject, sky, and object masks | Add opt-in automatic selections for subject, sky, background, objects, people, and landscape where a supported model exists. Keep manual refinement and saved masks portable. |
| [#24](https://github.com/Jertoc/photolab/issues/24) | Healing, cloning, and spot correction | Add non-destructive spot healing and clone source selection, dust cleanup, plus manual red-eye and pet-eye correction. |
| [#25](https://github.com/Jertoc/photolab/issues/25) | Depth-based lens blur | Add adjustable depth-based subject isolation, blur amount, and focus-range refinement. Explore bokeh variants in a later slice. |
| [#26](https://github.com/Jertoc/photolab/issues/26) | Machine-learning denoise, sharpening, and upscale | Evaluate a licensed, supported processing backend for RAW denoise, AI sharpening, and enlargement. Plan each as its own independently reviewed slice. |
| [#27](https://github.com/Jertoc/photolab/issues/27) | AI retouching and generative tools | Investigate opt-in object removal and canvas expansion first. Track reflection and background-person removal, blemish tools, blink repair, prompt-driven edits, and photo-to-video generation as separate follow-ups. |
| [#28](https://github.com/Jertoc/photolab/issues/28) | HDR bracket merge and HDR editing | Merge exposure brackets with alignment and deghost controls. Add HDR preview, SDR proofing, and HDR export as independently tested slices. |
| [#29](https://github.com/Jertoc/photolab/issues/29) | Panorama and HDR panorama stitching | Stitch overlapping photos with projection, preview, boundary crop, and alignment controls. Add bracketed HDR panoramas after standard stitching works. |

### 4. Capture, media, and presentation

| Issue | Feature | Scope |
| --- | --- | --- |
| [#30](https://github.com/Jertoc/photolab/issues/30) | Map and geotagging tools | Show images by location, edit or remove GPS data in the catalog, and support a GPX track workflow where practical. |
| [#31](https://github.com/Jertoc/photolab/issues/31) | Tethered capture and live view | Capture from supported cameras to a chosen folder and catalog. Add Live View, overlays, capture presets, and additional camera models in later slices. |
| [#32](https://github.com/Jertoc/photolab/issues/32) | Assisted culling, duplicate detection, and people search | Rank likely duplicates and photos by focus or eye-open signals, and evaluate optional local person grouping and natural-language image search separately. |
| [#33](https://github.com/Jertoc/photolab/issues/33) | Video browsing, trimming, and color adjustment | Catalog and play supported clips, trim them, apply basic tone and color, and export edited copies. Evaluate HDR video separately. |
| [#34](https://github.com/Jertoc/photolab/issues/34) | External editors, plug-ins, and publishing | Send an editable copy to a configured external editor, import returned derivatives, and evaluate extensions or publish destinations through a documented interface. |
| [#35](https://github.com/Jertoc/photolab/issues/35) | Soft proofing and photo printing | Preview an output or printer profile, display gamut warnings, and lay out single prints and contact sheets. |
| [#36](https://github.com/Jertoc/photolab/issues/36) | Slideshow presentation | Create an ordered slideshow from an album with captions, timings and optional transitions, and evaluate video export as a second slice. |
| [#37](https://github.com/Jertoc/photolab/issues/37) | Photo books and multi-page layouts | Build editable photo-book pages with templates, text, page numbers, print bleed and PDF output. |
| [#38](https://github.com/Jertoc/photolab/issues/38) | Web galleries and portfolio export | Generate a self-contained gallery from an album with thumbnails, captions, and configurable metadata. Evaluate hosted publishing separately. |

### 5. Connected workflows and learning

| Issue | Feature | Scope |
| --- | --- | --- |
| [#39](https://github.com/Jertoc/photolab/issues/39) | Optional cloud backup and cross-device sync | Research an opt-in provider for originals, previews, metadata, edits, and presets with offline support, conflict handling, and on-demand downloads. |
| [#40](https://github.com/Jertoc/photolab/issues/40) | Shared albums and collaboration | Add private links, viewer and contributor access, optional full-size downloads, comments, and revocation for a chosen hosting model. |
| [#41](https://github.com/Jertoc/photolab/issues/41) | Web and mobile companion workflows | Plan web and mobile viewing, culling and editing, plus device capture, presets, and offline changes in separately scoped slices. |
| [#42](https://github.com/Jertoc/photolab/issues/42) | Workspace customization and guided learning | Add configurable panel visibility, keyboard shortcuts, contextual help, guided edits and preset previews. Evaluate community preset sharing as a later opt-in integration. |

## References

- [Adobe’s Lightroom and Lightroom Classic feature comparison](https://helpx.adobe.com/lightroom-classic/desktop/kb/lightroom-feature-comparison.html)
- [Adobe Lightroom desktop updates](https://helpx.adobe.com/lightroom/desktop/introduction/whats-new.html)
- [Adobe Lightroom Classic updates](https://helpx.adobe.com/lightroom-classic/desktop/introduction-to-lightroom-classic/whats-new.html)
