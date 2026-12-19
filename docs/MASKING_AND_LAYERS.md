# Masking, layering and compositing — audit and design notes

## How it fits together

| Concern | Where |
| --- | --- |
| Mask data (shape, mode, transform, feather, path keys) | `src/core/project.h` (`ClipMask`), `src/core/maskpath.h` |
| Which masks limit which effect (per effect, inside/outside) | `AppliedEffect::maskRefs` in `src/core/project.h`; helpers in `src/core/effectmasks.h` |
| Path geometry, path keyframes, vertex editing, freehand simplify | `src/core/maskpath.cpp` |
| Rasterizing and combining masks (preview **and** export) | `src/engine/maskgenerator.cpp` |
| Applying masks on the GPU (per effect, decoder effects, clip cut-out) | `GLWidget::renderPipeline` in `src/engine/glwidget.cpp` |
| Editing overlay and mouse/keyboard interaction | `GLWidget::renderMaskDirectOverlay`, `mousePressEvent` … |
| Masks panel, auto-keying, undo | `src/ui/mainwindow.cpp`, `src/ui/mainwindow_docks.cpp` |
| Save/load (backward compatible) | `src/core/project.cpp` |

Undo/redo is the existing `AppState` JSON snapshot stack; every mask edit
pushes one snapshot (one per drag, not per mouse move).

## Mask semantics

* **Order**: masks combine top to bottom in the list (numbered in the UI).
* **First mask**: Add/Difference start from an empty selection; Subtract/Intersect
  start from the full frame (a lone Subtract mask cuts a hole).
* Per mask: feather → invert → opacity, then combine with its mode.
* **Open or degenerate paths** (open, < 3 points) select nothing; inverted they select everything.
* **Feather/expansion units**: pixels at a 1080-px frame height; they scale with output
  size, so a small preview matches a 4K export.
* **Geometry space**: masks are rasterized with the *source* aspect ratio at the
  output height and sampled through texture coordinates, so rotated masks cover
  the same footage in any preview shape or export size.
* **Where an effect applies** is stored on the effect (like After Effects' mask
  references): each effect lists the masks of its clip (or layer) that limit it,
  each **inside** or **outside**. Inside references combine in mask-list order with
  their modes; outside references are removed from that area. No references means
  the whole clip (or, for a layer effect, every clip on the track). One mask can
  keep one effect inside and another outside.
* **Active Effects** shows this on every row with an *applies to* dropdown:
  *Whole clip*, *Inside/Outside* each mask, *Inside/Outside tracked subjects*
  (when the clip has a scan or the subject mask is on), *Everything on <track>*
  (moves the effect to the layer) or, for a layer effect, *Only the clip …*
  (moves it to the selected clip). An effect limited by several masks shows them
  (“Masks: inside “A”, outside “B””); edit those in the Masks panel or pick one
  option to replace them. Every change is one undo step.
* **Masks panel → Applies to** is the same data seen from the mask: *All effects*
  (every effect of the clip uses it; effects added later inherit it), *Chosen
  effects* (select them below; each shows inside/outside), or *Clip (cut out)* /
  *Clip (remove inside)*, which multiply the layer's alpha after all effects and
  do not limit effects. *Inside mask: Effects on/off* sets every use of the mask;
  *Mixed* means effects use it on different sides.
* **Defaults**: a new mask limits every effect of its owner (inside); a duplicated
  mask is used exactly like the original; deleting a mask frees its effects. A new
  effect starts with the masks every existing effect uses (all effect masks when it
  is the first effect). Disabled masks keep their references but limit nothing.
* **Older projects** stored targets on the mask; they load as the equivalent
  effect references (no targets = every effect).
* **Mask colours** (After Effects): every new or duplicated mask gets the next
  colour of a cycle; change it with **Color** or right-click in the mask list.
  The colour is the mask's outline in Preview, its chip in the mask list and in
  each effect's *applies to* dropdown, and its keyframe diamonds on the clip.
  While a mask is edited, the clip's other masks are outlined in their colours.
* **Opaque exports** flatten transparency onto black (previously alpha was simply
  dropped, revealing masked-out pixels).

## Animation

Scalar properties use the existing `AnimationCurve`. The path uses a small
`MaskPathKeyframe` list (an `AnimationCurve` cannot hold a vertex list) that reuses
`InterpolationMode` and the same easing. Once a property has keys, editing at the
playhead keys it automatically. Inserting/removing a vertex is applied to every
path key with the same point count; keys with different point counts are **held**
(never blended) and the preview says so. Cutting a clip re-times the right half's
mask keys so the animation continues.

Clip mask keys, scan samples and tracked positions are stored in **content time**
(seconds of footage from the clip's in-point), not timeline time. When a clip is
slowed down, sped up, ramped or reversed, its masks therefore stay on the same
footage; the timeline draws each key where that footage now plays
(`ProjectClip::timelineAtContent`). Layer masks belong to a track and stay in
timeline time.

## Layer order

Tracks are drawn top-to-bottom in the timeline; the **last video track in the list
(highest V number) is in front**. The renderer shows the front-most *visible* clip
at the playhead. Hidden tracks are skipped in preview and export; locked tracks
reject moves, drops, cuts, deletes and track deletion.

## Pre-render stacked clips

Use **Sequence → Pre-render Stacked Clips** (**Ctrl+Shift+R**) for overlapping layers between In and Out. With no marked range it checks the whole sequence. Or right-click a video clip and choose **Pre-render Stacked Clips** to use the selected clips' spans instead. Both commands render the whole visible picture over those spans, not just the selected clips. Overlaps must span at least two visible video tracks. An adjustment above footage counts; audio, hidden tracks, disabled clips and single-track gaps do not.

A green line above the clips marks the cached intervals. Play normally to use them. Pause to edit the original layers. Audio, guides and the final export do not come from the cache. For detected subjects, finish the scan and turn off live detection before rendering.

Repeated renders fill in missing frames. Cancel discards just the unfinished batch. **Sequence → Clear Stacked Previews** releases the temporary files. Editing the project, changing playback quality or switching projects clears previews automatically. They are not saved in the project. If space runs low, use a shorter marked range or a lower preview quality.

## Automatic masks and guides

The Detect panel has four pages. **Scan** loads the model, sets the interval or every-frame option and runs analysis. **Subjects** controls the tracks and class filters. **Mask** determines where clip shaders and legacy bitwise effects run. **Guides** determines the lines and labels drawn on top of the image. The main Masks dock remains available for manual path editing and tracking.

After a new whole-clip scan, **Mask effects after scanning** enables a tracked effect mask by default. Use **Mask → Limit effects to tracked subjects** to turn it off or enable it for an older scan. Auto uses the model silhouette where available, otherwise a box. Box and Ellipse ignore the semantic contour; border and tracer styles are for automatic effects, not editable contours. Mask enablement, shape, inversion, padding, feather and border width are stored on the scan. Whole-clip rebakes use the current defaults; marked replacements preserve the existing settings. No subjects means an empty selection, not an unmasked full-frame effect. Which effects the subject mask limits is stored per effect (shown in **Active Effects** as *Inside/Outside tracked subjects*, and in **Detect → Apply to all supported clip effects** / the effect list): turning the subject mask on with no effect using it yet limits every supported clip effect, and effects added later inherit it when all the others use it. An effect's own manual masks take precedence; the subject mask applies to it only while none of them do. Saved subject masks belong to the scanned clip, even beneath translucent footage. Decoder-side effects (datamosh and Optical Smear) and track-wide effects cannot target tracked subjects.

**Bitwise Logic:** Modern GPU OR uses fixed red, green and blue masks. Legacy CPU OR combines the current picture with the previous source picture, so it can be invisible on a still. Temporal logic uses the clean source, not the last processed repaint. Repainting the same timestamp does not advance history. These effects can still produce high contrast on changing footage; reduce the blend to soften it.

Tracked-mask geometry (all values in source pixels, so live detection on a reduced preview frame draws the same size as the export):

* **Padding** grows the box, ellipse or silhouette outwards. Geometry comes from the real (padded) box and is then clipped by the frame: a subject at the frame edge is cut by the edge, never squeezed or outlined along it.
* **Box, Ellipse, Auto**: **feather** ramps inwards from the padded edge, so the effect stays inside the padded shape.
* **Box border**: **Border width** is the solid band, exactly that many pixels, starting at the padded box edge. **Feather** softens both sides of the band (outside the box and towards its centre) without fading the band itself. **Box border + tracer** adds a line of the same width from the frame's bottom-centre to the bottom of the padded box. Border width is disabled for the other shapes.
* **Invert** applies the effect to the exact complement of the chosen shape. With no subject on a frame the selection is empty, so normally nothing is affected and inverted the whole frame is.
* Effects that read the mask themselves (the **Object Mask** plugin) are not composited through it a second time; they receive the Invert state and combine it with their own Invert parameter.

Guides default to **Match mask**. Selecting a separate guide shape does not change the effect mask. Turn off the detection overlay for clean output. A converted editable mask is independent of subsequent guide or automatic mask edits.

On supported Windows x64 builds the model status should say **DirectML GPU ready**. A deployment configured with DirectML now requires verified packages instead of silently compiling with no DirectML when downloads fail. The runtime can still fall back if the GPU or model fails. Scan status reports the backend, measured samples per second, elapsed time and estimated remaining time.

## AI subjects and feature tracking

1. Select a video clip, open **Detect → Scan** and wait for **loaded**. On Windows the download folder is `%LOCALAPPDATA%/Z-Creative/Z/models`; Z also searches application data, `models` beside the executable, added folders and one subfolder level. Use **Models… → Add folder**, **Open ONNX** or **Rescan** for custom ONNX exports. A matching `.names` sibling (one line per ID) is used only when `names` metadata is absent. Numbered classes are not verified names. No download is needed for installed models.
2. Use a segmentation export such as YOLO26x-seg for silhouettes. YOLOv5x6 detects boxes. Under **Advanced detection**, keep **Prefer GPU acceleration** checked for DirectML on supported Windows x64 builds. Watch the actual backend in the scan status. OpenCV OpenCL/CPU is the fallback, and unchecking forces CPU. 640 px is the model input, not the output size. A dense scan cannot recover details below the model's resolution. A model exported with a fixed input size (for example `images [1,3,640,640]`, as YOLO26x-seg and the YOLOv5x6 export are) only runs at that size: **Advanced detection → Resolution** disables other sizes for it (re-export with `dynamic=True` or a larger `imgsz` to use them). For a dynamic model, if a larger size fails Z retries once at the automatic size, keeps using it and says so in the status instead of failing every sample.
3. Use **Test frame** to preview the selection or **Scan clip** to analyse the source from trim-in up to, but excluding, trim-out. The default **Moving subjects** samples every 100 ms. **Quick review** samples once per second; it is less work but unsuitable for accurate masks. Use **Every decoded frame** for fast motion or **Custom interval** to choose the cost yourself. Pause/Resume acts between samples; Cancel discards pending work. A successful rescan replaces the scan, not masks already created. Save after it finishes.
4. Scrub to a visible sample. In **Subjects → Show → Visible at playhead**, select the numbered track and optionally **Rename**. Choose **Create editable mask**. For a segmentation track this writes the available silhouettes across the entire scanned portion, including before the playhead. Unrepaired gaps produce empty shapes. For a box-only source Z tries a single GrabCut trace, then an editable box. Neither is a segmentation sequence. Review before applying.
5. In **Masks** use clip scope. Edit the generated path or add transform keys to correct drift. Feather, expansion, opacity, inversion, add/subtract/intersect and per-effect targeting are nondestructive. Example: put a pixelation effect on the clip, then in **Active Effects** set its dropdown to **Inside “<mask>”** to pixelate only the subject or **Outside “<mask>”** to preserve the subject instead; a second effect can use the same mask on the other side. **Clip (cut out)** keeps the inside; **Clip (remove inside)** keeps the outside. Turn off detection overlays when you want only the treatment. Check the intended export frames; no additional AI plugin is required.
6. For a point, position a small mask center on a distinctive textured feature. On builds with OpenCV use **Track Point →** or **← Track Point** from the playhead. Set an Out or In mark respectively to limit the solve. This follows translation, not deformation. Review the stop message. A usable result creates a new position-keyed copy and disables the original. On drift, reposition the center and track again over just the affected interval. Use a separate mask per point. Pause or cancel under **Detect → Scan**. Reverse tracking decodes backwards and can be slower.
7. Save the project normally. Track data and editable masks live on their source clip; generated keys are clip-local. Use Undo for a generated mask or point run. Back up a project before opening it in an older editor: older versions may discard empty visibility keys.

See the [AI validation report](../reports/PROJECT_Z_AI_DETECTION_TRACKING_AND_MASKING_REPORT.md) for measured performance, known failures, test conditions and scope.

### Choosing a model and keeping a person in the mask

In **Scan → Models…**, choose **Outlines** for automatic silhouettes or **Boxes** for rectangles. Pick **Download and load** to install a [community YOLO26 ONNX export from Hugging Face](https://huggingface.co/zwh20081/yolo26-onnx) (marked AGPL-3.0; check the publisher's terms). Browsing downloads nothing. Z checks the pinned size and SHA-256 before saving, without overwriting existing weights. Inference runs locally. Use **Open ONNX…** for an existing supported model.

| Model | Outlines | Boxes | Suggested use |
| --- | ---: | ---: | --- |
| Nano | 11.2 MB | 9.9 MB | Quick previews |
| Small | 41.9 MB | 38.3 MB | Starting point for most clips |
| Medium | 94.6 MB | 82.0 MB | Try when smaller models miss people |
| Large | 112.3 MB | 99.6 MB | Difficult shots |
| Extra large | 251.7 MB | 223.3 MB | Most demanding; not always more accurate |

- For distant people, enable **Scan → Advanced detection → Small people · extra passes** and rescan. This adds two to four overlapping crops per sample, merges their person detections with the full frame and keeps other objects. It costs extra inference time. The setting is available only when the loaded model names a person class.
- For final output, scan first. Live preview uses its interval; live detection during export waits for each requested frame when no saved scan covers it. An inference failure stops that export instead of silently copying an old mask.
- For people, select **Subjects → Show → Filter by class → People only**. This selects actual model labels (`person`, `people`, `human`, `pedestrian`) when present. It filters existing detections, not the network's workload. The filter on a scanned clip is saved with its scan; **Show all** restores hidden classes. Individual unchecked tracks remain hidden.
- For silhouettes, use **Mask → Auto** with a segmentation model. **Guides** only changes the visible overlay. Box-only models cannot supply silhouettes. If the model misses a person throughout the shot, try a larger model, lower **Advanced detection → Confidence** gradually or draw a manual mask.
- The tracker matches motion, overlap and upper/lower colour distributions jointly. These colour samples are not saved. With **Tracking assist** enabled, a weak match can maintain an existing ID but cannot create one. A recent silhouette can follow a matching box briefly when the model omits its contour. A dense scan can also bridge missing detections *between* sightings with the same ID, up to five missing samples and 350 ms between endpoints. For people with stronger observations on both sides, the limit is 36 missing samples and 450 ms. The editor no longer truncates results after 128 boxes; the model’s own output limits still apply. It never fills an unconfirmed tail. Live detection does not invent missing boxes. The two-pass matching is inspired by [ByteTrack](https://arxiv.org/abs/2110.06864), not a person identification service.
- **Recovered** means a lower-confidence match. **Estimated** and **estimated outline** mean geometry was inferred. Check these frames before exporting; estimated geometry also affects masks. Turn off assist and rescan for model observations only. Controls for displaying positions between samples are separate. Long absences, crossings, sudden motion, scene changes and similar clothing can still break IDs. Rescan a marked range to limit changes; a fresh whole-clip scan assigns new tracks.

### Frame-accurate scans and range edits

- **Detect → Scan → Sampling → Every decoded frame** indexes actual decoded presentation times, including delayed frames, and disables the interval control. Indexing adds a decoding pass; it does not run inference twice. Select another preset to sample at intervals. Point tracking uses source timestamps in either direction regardless of this setting.
- After an initial scan, set timeline In and Out marks within the clip. Choose **In–Out** with the same source and model. Out is exclusive. The editor retains observations outside the interval and tries to match class and overlap at the two seams. New or conflicting identities get new IDs. Check identities, aliases and hidden tracks after a difficult crossing. Baked masks are separate edits: regenerate them to use a changed scan.
- **Subjects → Show → Tracks in range** lists ID, alias or class, first/last observed timeline seconds and mean confidence. Without a valid mark pair it uses the trimmed clip. Double-click a row to seek, then review the current object. These are observation spans, not proof of continuous visibility. Refresh after changing marks, edits or renames.
- **Saving:** the new editor reads both old flat sample arrays and paged scans. A new or replaced scan is written as pages of up to 64 observations, embedded in the project. Older versions cannot read these pages. Keep a backup or Save As before using the new build on a project that must still open in an older release.
- A point solve inserts guard keys to return to the original position outside the solved span. The original mask stays available. Review the boundary manually where the existing curve is strongly eased. This is translation tracking, not a rotation or pose solve.
- Hover over an installed model to check its declared ONNX graph types and dimensions. Symbolic dimensions are shown as declared, not as measured sizes. Explicit unsupported tasks, input types and incompatible image layouts are rejected before weight import. Matching a signature is not proof of a compatible postprocessor. Do not transfer class choices or identities between unrelated weights.

## Known limitations

* The timeline shows mask keyframes as diamonds on the clip; moving them is done
  with the Masks panel (◀ ▶, ◆ Keyframe, Remove Key), not by dragging in the timeline.
* The legacy **Track Mask** action transfers position/scale only and holds through gaps. **Create editable mask** instead bakes available outlines and hides missing samples. This is a single outer contour, not a hair matte. Point tracks stop on weak matches; check cuts and occlusions manually.
* Mask path keys are not editable in the timeline keyframe lane.
* Single vertex selection only (no marquee multi-select).
