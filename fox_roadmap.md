# Fox Roadmap: Substance Painter / Designer-Style Texturing for Blender

## Architectural Summary

To avoid fighting EEVEE's shader compilation, sampler limits (`GPU_max_textures()`), and per-pixel shading cost, the layer stack is **decoupled from the 3D surface shader**:

- **2D UV-Space GPU Layer Compositor:** Evaluates layers, blend modes, masks, procedural generators, spatial filters (blur, slope blur, warp, height-to-normal), and anchor points in 2D UV texture space on the GPU, caching flattened intermediate textures below the active layer.
- **Fixed-Topology PBR Surface Shader:** Feeds a small, fixed set of flattened channel textures (e.g., `Base Color`, `Roughness`, `Metallic`, `Normal`, `Emission`, `Height`, `Opacity`) into a standard `Principled BSDF`. EEVEE's core renderer needs minimal changes—no shader recompilation on layer edits and constant per-pixel shading cost.
- **Custom Generators & Filters via Compositor Node Groups:** Executes standard Compositor Node Groups through a custom `compositor::Context` subclass that injects baked Mesh Maps (`Position`, `World Normal`, `Curvature`, `AO`, `Thickness`, `ID`, `UV Island Mask`), upstream layer/mask inputs, and Anchor Point textures.
- **Native `.blend` Asset System for Sharing:** Smart Materials, Smart Masks, custom Generators/Filters, and Brushes are distributed as `.blend` assets through Blender's Asset Browser / Asset Shelf (keeping shared recipes separate from mesh-specific baked maps and flattened caches).

---

## Roadmap

### Phase 1 — Layer Stack Data Model, UI & Minimal Flattener

**Goal:** Establish the core data model, UI, and end-to-end material hookup while keeping EEVEE/Cycles fast from day one (no throwaway shader-node compiler).

- [ ] **DNA:** Define `MaterialLayerStack`, `MaterialLayer` (Fill, Paint, Group/Folder), `MaterialLayerMask`, and per-channel settings (`Base Color`, `Roughness`, `Metallic`, `Height`, `Normal`, `Emission`, `Opacity`) with blend modes, opacity, visibility, ordering, and `.blend` serialization.
- [ ] **BKE:** Implement core layer lifecycle, ordering, copy/free, `.blend` read/write hooks, depsgraph integration, and undo support.
- [ ] **RNA:** Expose layer stack structs, properties, update callbacks, and notifiers to Python/UI/animation.
- [ ] **UI:** Add layer stack panel and layer properties in Material Properties and the Texture Paint sidebar.
- [ ] **Minimal 2D Flattener:** Composite layers into a fixed set of channel output textures wired into a standard `Principled BSDF`.

**Relevant Codebase Paths:**
- `source/blender/makesdna/DNA_material_types.h`
- `source/blender/blenkernel/intern/material.cc`
- `source/blender/makesrna/intern/rna_material.cc`
- `source/blender/makesrna/intern/rna_material_api.cc`
- `source/blender/editors/space_buttons/buttons_context.cc`
- `scripts/startup/bl_ui/properties_material.py`
- `scripts/startup/bl_ui/space_view3d_toolbar.py`
- `intern/cycles/blender/addon/ui.py`

**Exit Criteria:** Users can create, reorder, toggle, blend, and mask Fill and Image layers in the UI, save/reload `.blend` files, and see live PBR updates in EEVEE and Cycles.

---

### Phase 2 — 2D UV-Space GPU Compositor & Stack Caching

**Goal:** Make deep multi-layer stacks fast and interactive at 2K/4K/UDIM resolutions.

- [ ] **GPU 2D UV-Space Compositor:** Replace/upgrade the Phase 1 flattener with a GPU compositor built on or alongside Blender's compositor engine.
- [ ] **Below-Active-Layer Caching:** Cache flattened GPU textures for everything below the active layer; re-composite only dirty regions/tiles of the active layer and layers above it.
- [ ] **Zero-Copy GPU Texture Bridge:** Let EEVEE bind the live composited `gpu::Texture` directly, with lazy CPU `ImBuf` readback only for saving, Cycles rendering, or export.
- [ ] **GPU Height-to-Normal & RNM Normal Blending:** Texel-space Sobel/gradient conversion from composited height and proper normal blending (e.g., Reoriented Normal Mapping / Whiteout).
- [ ] **GPU Seam Dilation / Margin Pass:** Extend UV island edge colors into UV gutters on the GPU to prevent mipmap seam artifacts.

**Relevant Codebase Paths:**
- `source/blender/compositor/`
- `source/blender/compositor/COM_context.hh`
- `source/blender/compositor/COM_node_tree_evaluator.hh`
- `source/blender/blenkernel/intern/image_gpu.cc`
- `source/blender/blenkernel/intern/image_tiles.cc`
- `source/blender/gpu/intern/gpu_material.cc`
- `source/blender/gpu/intern/gpu_codegen.cc`
- `source/blender/draw/engines/eevee/eevee_material.cc`
- `source/blender/render/intern/texture_margin.cc`

**Exit Criteria:** Editing sliders, blend modes, or updating a layer region on a 20+ layer 4K stack runs interactively at viewport framerates with zero shader recompilation.

---

### Phase 3 — Multi-Channel 3D Painting

**Goal:** Paint multiple PBR channels (or a layer's mask) simultaneously in a single brush stroke.

- [ ] **Brush Data Model (DNA/BKE/RNA):** Extend brushes with per-channel PBR toggles and values (`Base Color`, `Roughness`, `Metallic`, `Height`, `Normal`, `Emission`).
- [ ] **Multi-Channel Stroke Engine:** Update 3D texture painting (and optionally add GPU dab rasterization) so a single stroke writes to all active channels of the active Paint Layer (or its active Mask), respecting UV seams across islands.
- [ ] **Multi-Buffer Undo:** Update tiled paint undo so a single `Ctrl+Z` reverts all channels touched by a stroke atomically.
- [ ] **Basic Channel Soloing:** Lightweight preview toggle (e.g., via viewport AOV / preview texture) to inspect `Roughness`, `Metallic`, `Normal`, `Height`, or `Mask` without rewiring shader nodes or recompiling shaders.

**Relevant Codebase Paths:**
- `source/blender/makesdna/DNA_brush_types.h`
- `source/blender/blenkernel/intern/brush.cc`
- `source/blender/makesrna/intern/rna_sculpt_paint.cc`
- `source/blender/editors/sculpt_paint/mesh/paint_image_ops_paint.cc`
- `source/blender/editors/sculpt_paint/mesh/paint_image.cc`
- `source/blender/editors/sculpt_paint/mesh/paint_image_3d.cc`
- `source/blender/blenkernel/intern/paint_canvas.cc`
- `source/blender/blenkernel/intern/pbvh_pixels.cc`
- `source/blender/blenkernel/intern/pbvh_uv_islands.cc`
- `source/blender/editors/space_image/image_undo.cc`
- `source/blender/draw/engines/eevee/eevee_film.cc`
- `scripts/startup/bl_ui/properties_paint_common.py`
- `scripts/startup/bl_ui/space_toolsystem_toolbar.py`

**Exit Criteria:** A single brush stroke paints albedo + roughness + metallic + height (with live normal-map shading) onto a layer, paints masks non-destructively, and undoes cleanly.

---

### Phase 4 — Fast Mesh Map Baking

**Goal:** Generate the 3D geometry maps required by 3D-aware generators and seamless projections.

- [ ] **Texture-Set Mesh Map Baker:** Build a one-click baker for `Position`, `World-Space Normal`, `Curvature`, `Ambient Occlusion`, `Thickness`, `ID Map`, and `UV Island Mask`.
- [ ] **High-to-Low & UDIM Support:** Support high-to-low name matching (`_high`/`_low`), automatic cages / ray distance, and UDIM tile batching.
- [ ] **Mesh Map Slots:** Store/link baked Mesh Map textures directly on the Material / Texture Set, separate from user paint layers and shared recipes.

**Relevant Codebase Paths:**
- `source/blender/editors/object/object_bake_api.cc`
- `source/blender/render/intern/bake.cc`
- `source/blender/render/intern/texture_margin.cc`
- `source/blender/makesdna/DNA_material_types.h`

**Exit Criteria:** One-click bake populates all mesh maps for a model (including UDIMs) and makes them immediately inspectable and available to the GPU compositor.

---

### Phase 5 — Custom Generators, Filters & Anchor Points

**Goal:** Enable non-destructive procedural wear/dirt/patterns, spatial filters, and Substance Designer-like user extensibility.

- [ ] **Compositor Node Group Integration:** Implement a custom `compositor::Context` subclass that executes any Compositor Node Group as a Layer or Mask `Generator` / `Filter`.
- [ ] **Auto-Bound Inputs & Exposed UI:** Automatically inject baked Mesh Maps, upstream layer/mask textures, and **Anchor Point** outputs into the node group; render exposed `NodeGroupInput` sockets directly in the Layer/Mask UI.
- [ ] **Painter/Designer GPU Nodes & Modes:** Add seamless wrap-around tiling mode on the compositor domain, UV-island clamping, `Height to Normal`, `Normal Blend (RNM)`, `Slope Blur`, `Tri-Planar Projection`, and `Flood Fill` / `Tile Sampler`.
- [ ] **Anchor Points:** Allow higher layers/generators to sample evaluated intermediate outputs (e.g., painted height/masks) from lower layers.
- [ ] **Starter Generator Assets:** Ship editable built-in node-group assets (`Metal Edge Wear`, `Dirt`, `Curvature`, `Slope / Top-Down Dust`, `Levels`, `Blur`, `Warp`).

**Relevant Codebase Paths:**
- `source/blender/compositor/`
- `source/blender/compositor/COM_context.hh`
- `source/blender/compositor/COM_node_tree_evaluator.hh`
- `source/blender/nodes/composite/nodes/`
- `scripts/startup/bl_ui/node_add_menu_compositor.py`
- `source/blender/asset_system/`

**Exit Criteria:** Users can stack built-in or custom node-group generators/filters on layers and masks, reference painted details via Anchor Points, and see real-time 3D updates.

---

### Phase 6 — UX, Asset Workflow & Import/Export Pipeline

**Goal:** Polish the end-to-end artist workflow, sharing, and production I/O.

- [ ] **PBR Export Pipeline:** Dedicated export dialog with customizable channel-packing presets (glTF/ORM, Unreal, Unity, Metallic-Roughness, Specular-Glossiness), bit-depth/format selection, OpenGL vs. DirectX normal-map Y-flip, UDIM naming tokens, and automatic seam dilation.
- [ ] **Import Flow:** Streamlined import of external PBR texture sets (auto-matching `_albedo`/`_rough`/`_normal` into a Fill Layer or Mesh Map slots) and grunge/alpha libraries.
- [ ] **Smart Material & Asset Sharing (`.blend`):**
  - Recipe-only saving (exclude mesh-specific baked maps and flattened caches from shared Smart Materials).
  - Drag-and-drop Smart Materials from the Asset Browser to insert as a layer folder and auto-bind to the target mesh's baked maps.
  - Smart Mask and custom Generator/Filter asset shelves.
- [ ] **Viewport & Painting Polish:** Fast keyboard channel cycling (with HUD indicator), 3D viewport gizmos for Fill Layer projections (Tri-Planar / Planar / Cylindrical / Spherical), polygon and UV-island quick-fill tools, Texture Set resolution/UDIM management, and a tuned Texture Paint workspace layout.

**Relevant Codebase Paths:**
- `source/blender/asset_system/`
- `source/blender/editors/object/object_bake_api.cc`
- `source/blender/blenkernel/intern/image_save.cc`
- `scripts/startup/bl_ui/properties_material.py`
- `scripts/startup/bl_ui/space_view3d_toolbar.py`
- `scripts/startup/bl_ui/space_toolsystem_toolbar.py`

**Exit Criteria:** An artist can import a mesh, bake mesh maps, drop Smart Materials, paint multi-channel detail and custom masks, share custom generators via `.blend` asset libraries, and export engine-ready channel-packed textures cleanly.
