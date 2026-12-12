# Masking, layering and compositing — audit and design notes

## How it fits together

| Concern | Where |
| --- | --- |
| Mask data (shape, mode, transform, feather, path keys, targets) | `src/core/project.h` (`ClipMask`), `src/core/maskpath.h` |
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
* **Applies to**: *All effects*, *Chosen effects* (effect instances), or
  *Clip (cut out)* — multiplies the layer's alpha after all effects.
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

## Layer order

Tracks are drawn top-to-bottom in the timeline; the **last video track in the list
(highest V number) is in front**. The renderer shows the front-most *visible* clip
at the playhead. Hidden tracks are skipped in preview and export; locked tracks
reject moves, drops, cuts, deletes and track deletion.

## Known limitations

* Only one video layer is rendered at a time (no multi-layer compositing). Layer
  opacity and blend modes therefore have **no UI**: exposing them would pretend to
  work. Adding them needs a per-layer compositing pass in `renderPipeline`.
* The timeline shows mask keyframes as diamonds on the clip; moving them is done
  with the Masks panel (◀ ▶, ◆ Keyframe, Remove Key), not by dragging in the timeline.
* Tracking is the existing detection-scan tracker (position/scale keys). There is
  no forward/backward/frame-step tracker; where the object is lost the mask holds
  (stepped keys) and the user is told how many spans to check.
* Mask path keys are not editable in the timeline keyframe lane.
* Single vertex selection only (no marquee multi-select).
