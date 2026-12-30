/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edinterface
 */

#include <fmt/format.h>

#include "DNA_material_types.h"

#include "BLI_listbase.hh"

#include "BKE_context.hh"
#include "BKE_material_layers.hh"

#include "BLT_translation.hh"

#include "DEG_depsgraph.hh"

#include "UI_interface.hh"
#include "UI_interface_layout.hh"
#include "UI_tree_view.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "ED_undo.hh"

#include "WM_api.hh"
#include "WM_types.hh"

namespace blender::ui {
namespace material_layers {

class MaterialLayerTreeView : public AbstractTreeView {
 public:
  explicit MaterialLayerTreeView(Material &material) : material_(material) {}

  void build_tree() override;

 private:
  void build_children_recursive(TreeViewOrItem &parent, int parent_id, int depth);
  Material &material_;
};

class MaterialLayerDropTarget : public TreeViewItemDropTarget {
  Material &material_;
  int target_layer_id_;

 public:
  MaterialLayerDropTarget(AbstractTreeViewItem &item,
                          Material &material,
                          int target_layer_id,
                          DropBehavior behavior)
      : TreeViewItemDropTarget(item, behavior),
        material_(material),
        target_layer_id_(target_layer_id)
  {
  }

  bool can_drop(const wmDrag &drag, const char **r_disabled_hint) const override
  {
    if (drag.type != WM_DRAG_MATERIAL_LAYER || material_.layer_stack == nullptr) {
      return false;
    }

    const wmDragMaterialLayer *drag_data = static_cast<const wmDragMaterialLayer *>(drag.poin);
    if (drag_data == nullptr || drag_data->material != &material_) {
      *r_disabled_hint = "Cannot drag & drop texture layers between different materials.";
      return false;
    }

    if (drag_data->layer_id == target_layer_id_) {
      return false;
    }

    MaterialLayerStack *stack = material_.layer_stack;
    const MaterialLayer *drag_layer = BKE_material_layer_find_by_id(stack, drag_data->layer_id);
    if (drag_layer == nullptr) {
      return false;
    }

    if (drag_layer->type == MA_LAYER_TYPE_GROUP &&
        BKE_material_layer_is_descendant_of(stack, target_layer_id_, drag_layer->layer_id))
    {
      *r_disabled_hint = "Cannot move a group inside its own child.";
      return false;
    }

    return true;
  }

  std::string drop_tooltip(const DragInfo &drag_info) const override
  {
    MaterialLayerStack *stack = material_.layer_stack;
    if (stack == nullptr) {
      return "";
    }

    const wmDragMaterialLayer *drag_data = static_cast<const wmDragMaterialLayer *>(
        drag_info.drag_data.poin);
    const MaterialLayer *drag_layer = BKE_material_layer_find_by_id(stack, drag_data->layer_id);
    const MaterialLayer *target_layer = BKE_material_layer_find_by_id(stack, target_layer_id_);
    if (drag_layer == nullptr || target_layer == nullptr) {
      return "";
    }

    switch (drag_info.drop_location) {
      case DropLocation::Before:
        return fmt::format(
            fmt::runtime(TIP_("Move '{}' above '{}'")), drag_layer->name, target_layer->name);
      case DropLocation::After:
        return fmt::format(
            fmt::runtime(TIP_("Move '{}' below '{}'")), drag_layer->name, target_layer->name);
      case DropLocation::Into:
        if (target_layer->type == MA_LAYER_TYPE_GROUP) {
          return fmt::format(
              fmt::runtime(TIP_("Move '{}' into group '{}'")), drag_layer->name, target_layer->name);
        }
        return fmt::format(
            fmt::runtime(TIP_("Group '{}' below '{}'")), drag_layer->name, target_layer->name);
      default:
        break;
    }
    return "";
  }

  bool on_drop(bContext *C, const DragInfo &drag_info) const override
  {
    const wmDragMaterialLayer *drag_data = static_cast<const wmDragMaterialLayer *>(
        drag_info.drag_data.poin);
    if (drag_data == nullptr || drag_data->material != &material_) {
      return false;
    }

    MaterialLayerDropLocation loc;
    switch (drag_info.drop_location) {
      case DropLocation::Before:
        loc = MaterialLayerDropLocation::Before;
        break;
      case DropLocation::After:
        loc = MaterialLayerDropLocation::After;
        break;
      case DropLocation::Into:
        loc = MaterialLayerDropLocation::Into;
        break;
      default:
        return false;
    }

    if (!BKE_material_layer_drop(&material_, drag_data->layer_id, target_layer_id_, loc)) {
      return false;
    }

    Main *bmain = CTX_data_main(C);
    const bool changed_tree = BKE_material_layer_stack_flatten(bmain, &material_);

    ED_undo_push(C, "Reorder Texture Layers");
    DEG_id_tag_update(&material_.id, ID_RECALC_SHADING);
    WM_event_add_notifier(C, NC_MATERIAL | (changed_tree ? ND_SHADING_LINKS : ND_SHADING), &material_);
    return true;
  }
};

class MaterialLayerDragController : public AbstractViewItemDragController {
  Material &material_;
  int layer_id_;

 public:
  MaterialLayerDragController(MaterialLayerTreeView &tree_view, Material &material, int layer_id)
      : AbstractViewItemDragController(tree_view), material_(material), layer_id_(layer_id)
  {
  }

  std::optional<eWM_DragDataType> get_drag_type() const override
  {
    return WM_DRAG_MATERIAL_LAYER;
  }

  void *create_drag_data() const override
  {
    wmDragMaterialLayer *drag_data = MEM_new_zeroed<wmDragMaterialLayer>(__func__);
    drag_data->material = &material_;
    drag_data->layer_id = layer_id_;
    return drag_data;
  }
};

class MaterialLayerViewItem : public AbstractTreeViewItem {
 public:
  MaterialLayerViewItem(Material &material, MaterialLayer &layer)
      : material_(material), layer_(layer)
  {
    this->label_ = layer_.name;
  }

  void build_row(Layout &row) override
  {
    PointerRNA layer_ptr = RNA_pointer_create_discrete(&material_.id, RNA_MaterialLayer, &layer_);

    int icon = ICON_COLOR;
    if (layer_.type == MA_LAYER_TYPE_GROUP) {
      icon = ICON_FILE_FOLDER;
    }
    else if (layer_.type == MA_LAYER_TYPE_PAINT) {
      icon = ICON_BRUSH_DATA;
    }

    Layout &col = row.column(true);
    col.use_property_decorate_set(false);

    /* Line 1: icon + layer name. */
    Layout &line1 = col.row(true);
    Button *but = uiItemL_ex(&line1, layer_.name, icon, false, false);
    if (ID_IS_LINKED(&material_)) {
      button_flag_enable(but, BUT_DISABLED);
    }

    /* Line 2: compact blend mode dropdown + opacity slider. */
    Layout &line2 = col.row(true);
    line2.emboss_set(EmbossType::Emboss);
    line2.scale_y_set(0.85f);
    Layout &blend_sub = line2.row(true);
    blend_sub.ui_units_x_set(4.5f);
    blend_sub.prop(&layer_ptr, "blend_mode", UI_ITEM_NONE, "", ICON_NONE);
    line2.prop(&layer_ptr, "opacity", ITEM_R_SLIDER, "", ICON_NONE);

    /* Right side: mask badge + visibility toggle. */
    Layout &right = row.row(true);
    right.use_property_decorate_set(false);
    right.emboss_set(EmbossType::None);

    if (layer_.flag & MA_LAYER_USE_MASK) {
      right.label("", ICON_MOD_MASK);
    }

    const int vis_icon = (layer_.flag & MA_LAYER_VISIBLE) ? ICON_HIDE_OFF : ICON_HIDE_ON;
    right.prop(&layer_ptr, "visible", ITEM_R_ICON_ONLY, "", vis_icon);
  }

  bool supports_collapsing() const override
  {
    return layer_.type == MA_LAYER_TYPE_GROUP;
  }

  std::optional<bool> should_be_collapsed() const override
  {
    if (layer_.type != MA_LAYER_TYPE_GROUP) {
      return std::nullopt;
    }
    return (layer_.flag & MA_LAYER_EXPANDED) == 0;
  }

  bool set_collapsed(const bool collapsed) override
  {
    if (!AbstractTreeViewItem::set_collapsed(collapsed)) {
      return false;
    }
    if (collapsed) {
      layer_.flag &= ~MA_LAYER_EXPANDED;
    }
    else {
      layer_.flag |= MA_LAYER_EXPANDED;
    }
    return true;
  }

  void on_collapse_change(bContext &C, const bool is_collapsed) override
  {
    PointerRNA layer_ptr = RNA_pointer_create_discrete(&material_.id, RNA_MaterialLayer, &layer_);
    PropertyRNA *prop = RNA_struct_find_property(&layer_ptr, "expanded");
    RNA_property_boolean_set(&layer_ptr, prop, !is_collapsed);
    RNA_property_update(&C, &layer_ptr, prop);
  }

  std::optional<bool> should_be_active() const override
  {
    const MaterialLayerStack *stack = material_.layer_stack;
    if (stack == nullptr) {
      return false;
    }
    const int index = BLI_findindex(&stack->layers, &layer_);
    return index >= 0 && index == stack->active_layer_index;
  }

  void on_activate(bContext &C) override
  {
    MaterialLayerStack *stack = material_.layer_stack;
    if (stack == nullptr) {
      return;
    }
    const int index = BLI_findindex(&stack->layers, &layer_);
    if (index < 0) {
      return;
    }
    stack->active_layer_index = index;
    WM_event_add_notifier(&C, NC_MATERIAL | ND_SHADING, &material_);
  }

  bool supports_renaming() const override
  {
    return true;
  }

  bool rename(const bContext &C, StringRefNull new_name) override
  {
    PointerRNA layer_ptr = RNA_pointer_create_discrete(&material_.id, RNA_MaterialLayer, &layer_);
    PropertyRNA *prop = RNA_struct_find_property(&layer_ptr, "name");
    RNA_property_string_set(&layer_ptr, prop, new_name.c_str());
    RNA_property_update(&const_cast<bContext &>(C), &layer_ptr, prop);
    ED_undo_push(&const_cast<bContext &>(C), "Rename Texture Layer");
    return true;
  }

  StringRef get_rename_string() const override
  {
    return layer_.name;
  }

  void delete_item(bContext *C) override
  {
    MaterialLayerStack *stack = material_.layer_stack;
    if (stack == nullptr) {
      return;
    }
    const int index = BLI_findindex(&stack->layers, &layer_);
    if (index < 0) {
      return;
    }
    if (BKE_material_layer_remove(&material_, index)) {
      Main *bmain = CTX_data_main(C);
      const bool changed_tree = BKE_material_layer_stack_flatten(bmain, &material_);
      DEG_id_tag_update(&material_.id, ID_RECALC_SHADING);
      WM_event_add_notifier(
          C, NC_MATERIAL | (changed_tree ? ND_SHADING_LINKS : ND_SHADING), &material_);
      ED_undo_push(C, "Delete Texture Layer");
    }
  }

  std::unique_ptr<AbstractViewItemDragController> create_drag_controller() const override
  {
    return std::make_unique<MaterialLayerDragController>(
        static_cast<MaterialLayerTreeView &>(get_tree_view()), material_, layer_.layer_id);
  }

  std::unique_ptr<TreeViewItemDropTarget> create_drop_target() override
  {
    /* Allow dropping Before, After, OR Into on every layer (dropping onto a non-group wraps both
     * layers into a new group). */
    return std::make_unique<MaterialLayerDropTarget>(
        *this, material_, layer_.layer_id, DropBehavior::ReorderAndInsert);
  }

 private:
  Material &material_;
  MaterialLayer &layer_;
};

void MaterialLayerTreeView::build_children_recursive(TreeViewOrItem &parent,
                                                     const int parent_id,
                                                     const int depth)
{
  MaterialLayerStack *stack = material_.layer_stack;
  if (stack == nullptr || depth > 64) {
    return;
  }
  for (MaterialLayer &layer : stack->layers) {
    if (layer.parent_id != parent_id) {
      continue;
    }
    MaterialLayerViewItem &item = parent.add_tree_item<MaterialLayerViewItem>(material_, layer);
    if (layer.type == MA_LAYER_TYPE_GROUP) {
      build_children_recursive(item, layer.layer_id, depth + 1);
    }
  }
}

void MaterialLayerTreeView::build_tree()
{
  this->build_children_recursive(*this, -1, 0);
}

}  // namespace material_layers

void template_material_layer_tree(Layout *layout, bContext *C)
{
  PointerRNA mat_ptr = CTX_data_pointer_get_type(C, "material", RNA_Material);
  Material *ma = static_cast<Material *>(mat_ptr.data);
  if (ma == nullptr || ma->layer_stack == nullptr) {
    return;
  }

  Block *block = layout->block();
  AbstractTreeView *tree_view = block_add_view(
      *block,
      "Material Layer Tree View",
      std::make_unique<material_layers::MaterialLayerTreeView>(*ma));
  tree_view->set_context_menu_title("Texture Layer");
  tree_view->set_row_height(int(UI_UNIT_Y * 1.9f));
  tree_view->set_default_rows(4);

  TreeViewBuilder::build_tree_view(*C, *tree_view, *layout);
}

}  // namespace blender::ui
