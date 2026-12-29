/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include <algorithm>

#include "MEM_guardedalloc.h"

#include "DNA_image_types.h"
#include "DNA_material_types.h"

#include "BLI_listbase.hh"
#include "BLI_string.hh"

#include "BKE_lib_id.hh"
#include "BKE_lib_query.hh"
#include "BKE_material_layers.hh"

#include "BLO_read_write.hh"

namespace blender {

MaterialLayerStack *BKE_material_layer_stack_ensure(Material *ma)
{
  if (ma->layer_stack == nullptr) {
    ma->layer_stack = MEM_new<MaterialLayerStack>(__func__);
  }
  return ma->layer_stack;
}

MaterialLayerStack *BKE_material_layer_stack_copy(const MaterialLayerStack *src, bool is_localized)
{
  if (src == nullptr || is_localized) {
    return nullptr;
  }

  MaterialLayerStack *dst = MEM_new<MaterialLayerStack>(__func__);
  dst->active_layer_index = src->active_layer_index;
  dst->next_layer_id = src->next_layer_id;
  dst->resolution = src->resolution;
  dst->layers.clear_no_delete();

  for (const MaterialLayer &src_layer : src->layers) {
    MaterialLayer *dst_layer = static_cast<MaterialLayer *>(MEM_dupalloc(&src_layer));
    dst_layer->next = nullptr;
    dst_layer->prev = nullptr;
    BLI_addtail(&dst->layers, dst_layer);
  }

  return dst;
}

void BKE_material_layer_stack_free(MaterialLayerStack **layer_stack)
{
  if (*layer_stack == nullptr) {
    return;
  }
  (*layer_stack)->layers.free_no_destruct();
  MEM_SAFE_DELETE(*layer_stack);
}

void BKE_material_layer_stack_foreach_id(MaterialLayerStack *stack, LibraryForeachIDData *data)
{
  if (stack == nullptr) {
    return;
  }
  for (MaterialLayer &layer : stack->layers) {
    BKE_LIB_FOREACHID_PROCESS_IDSUPER(data, layer.mask_image, IDWALK_CB_USER);
  }
}

void BKE_material_layer_stack_blend_write(BlendWriter *writer, MaterialLayerStack *stack)
{
  if (stack == nullptr) {
    return;
  }
  writer->write_struct(stack);
  writer->write_struct_list(&stack->layers);
}

void BKE_material_layer_stack_blend_read_data(BlendDataReader *reader,
                                              MaterialLayerStack **layer_stack)
{
  BLO_read_struct(reader, MaterialLayerStack, layer_stack);
  if (*layer_stack != nullptr) {
    BLO_read_struct_list(reader, MaterialLayer, &(*layer_stack)->layers);
  }
}

MaterialLayer *BKE_material_layer_add(Material *ma, eMaterialLayerType type, const char *name)
{
  MaterialLayerStack *stack = BKE_material_layer_stack_ensure(ma);
  MaterialLayer *layer = MEM_new<MaterialLayer>(__func__);

  layer->layer_id = stack->next_layer_id++;
  layer->parent_id = -1;
  layer->type = type;
  layer->flag = MA_LAYER_VISIBLE | MA_LAYER_EXPANDED | MA_LAYER_USE_BASE_COLOR |
                MA_LAYER_USE_ROUGHNESS | MA_LAYER_USE_METALLIC;
  layer->blend_mode = MA_RAMP_BLEND;
  layer->opacity = 1.0f;

  const int new_index = stack->layers.count();
  if (name != nullptr && name[0] != '\0') {
    STRNCPY(layer->name, name);
  }
  else {
    SNPRINTF(layer->name, "Layer %d", new_index + 1);
  }

  BLI_addtail(&stack->layers, layer);
  stack->active_layer_index = new_index;
  return layer;
}

bool BKE_material_layer_remove(Material *ma, int index)
{
  MaterialLayerStack *stack = ma->layer_stack;
  if (stack == nullptr) {
    return false;
  }

  MaterialLayer *layer = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, index));
  if (layer == nullptr) {
    return false;
  }

  BLI_remlink(&stack->layers, layer);
  if (layer->mask_image != nullptr) {
    id_us_min(&layer->mask_image->id);
  }
  MEM_delete(layer);

  const int new_count = stack->layers.count();
  if (new_count == 0) {
    stack->active_layer_index = 0;
  }
  else {
    stack->active_layer_index = std::clamp(stack->active_layer_index, 0, new_count - 1);
  }
  return true;
}

bool BKE_material_layer_move(Material *ma, int from_index, int to_index)
{
  MaterialLayerStack *stack = ma->layer_stack;
  if (stack == nullptr || from_index == to_index) {
    return false;
  }

  const int count = stack->layers.count();
  if (from_index < 0 || from_index >= count || to_index < 0 || to_index >= count) {
    return false;
  }

  MaterialLayer *layer = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, from_index));
  if (layer == nullptr) {
    return false;
  }

  BLI_remlink(&stack->layers, layer);
  MaterialLayer *target = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, to_index));
  if (target != nullptr) {
    BLI_insertlinkbefore(&stack->layers, target, layer);
  }
  else {
    BLI_addtail(&stack->layers, layer);
  }

  stack->active_layer_index = to_index;
  return true;
}

MaterialLayer *BKE_material_layer_find_by_id(MaterialLayerStack *stack, int layer_id)
{
  if (stack == nullptr || layer_id < 0) {
    return nullptr;
  }
  for (MaterialLayer &layer : stack->layers) {
    if (layer.layer_id == layer_id) {
      return &layer;
    }
  }
  return nullptr;
}

}  // namespace blender
