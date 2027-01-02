/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include <algorithm>
#include <cmath>
#include <string>

#include "MEM_guardedalloc.h"

#include "DNA_image_types.h"
#include "DNA_material_types.h"
#include "DNA_node_types.h"

#include "BLI_listbase.hh"
#include "BLI_math_color_c.hh"
#include "BLI_string.hh"
#include "BLI_vector.hh"

#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"
#include "IMB_partial_update.hh"

#include "BKE_image.hh"
#include "BKE_image_gpu.hh"
#include "BKE_lib_id.hh"
#include "BKE_lib_query.hh"
#include "BKE_main.hh"
#include "BKE_material.hh"
#include "BKE_material_layers.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"
#include "BKE_node_tree_update.hh"

#include "NOD_shader.h"

#include "BLO_read_write.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Lifecycle & .blend I/O
 * \{ */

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

  /* Duplicated materials allocate their own flattened output textures on next flatten. */
  dst->out_base_color = nullptr;
  dst->out_roughness = nullptr;
  dst->out_metallic = nullptr;
  dst->out_height = nullptr;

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
  BKE_LIB_FOREACHID_PROCESS_IDSUPER(data, stack->out_base_color, IDWALK_CB_USER);
  BKE_LIB_FOREACHID_PROCESS_IDSUPER(data, stack->out_roughness, IDWALK_CB_USER);
  BKE_LIB_FOREACHID_PROCESS_IDSUPER(data, stack->out_metallic, IDWALK_CB_USER);
  BKE_LIB_FOREACHID_PROCESS_IDSUPER(data, stack->out_height, IDWALK_CB_USER);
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

/** \} */

/* -------------------------------------------------------------------- */
/** \name Hierarchy & Layer Operations
 * \{ */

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

bool BKE_material_layer_is_descendant_of(MaterialLayerStack *stack, int layer_id, int ancestor_id)
{
  if (stack == nullptr || layer_id < 0 || ancestor_id < 0 || layer_id == ancestor_id) {
    return false;
  }
  const MaterialLayer *layer = BKE_material_layer_find_by_id(stack, layer_id);
  if (layer == nullptr) {
    return false;
  }
  int pid = layer->parent_id;
  int guard = 0;
  while (pid != -1 && guard < 128) {
    if (pid == ancestor_id) {
      return true;
    }
    const MaterialLayer *parent = BKE_material_layer_find_by_id(stack, pid);
    if (parent == nullptr) {
      break;
    }
    pid = parent->parent_id;
    guard++;
  }
  return false;
}

static Vector<MaterialLayer *> collect_subtree(MaterialLayerStack *stack, MaterialLayer *root)
{
  Vector<MaterialLayer *> subtree;
  subtree.append(root);
  if (root->type != MA_LAYER_TYPE_GROUP) {
    return subtree;
  }
  for (MaterialLayer &layer : stack->layers) {
    if (&layer != root && BKE_material_layer_is_descendant_of(stack, layer.layer_id, root->layer_id))
    {
      subtree.append(&layer);
    }
  }
  return subtree;
}

static void insert_subtree_before(ListBaseT<MaterialLayer> &list,
                                  Span<MaterialLayer *> subtree,
                                  MaterialLayer *before_node)
{
  for (MaterialLayer *node : subtree) {
    BLI_remlink(&list, node);
  }
  if (before_node != nullptr) {
    for (MaterialLayer *node : subtree) {
      BLI_insertlinkbefore(&list, before_node, node);
    }
  }
  else {
    for (MaterialLayer *node : subtree) {
      BLI_addtail(&list, node);
    }
  }
}

static MaterialLayer *find_subtree_end_after(MaterialLayerStack *stack, MaterialLayer *root)
{
  MaterialLayer *cursor = root->next;
  if (root->type != MA_LAYER_TYPE_GROUP) {
    return cursor;
  }
  while (cursor != nullptr &&
         BKE_material_layer_is_descendant_of(stack, cursor->layer_id, root->layer_id))
  {
    cursor = cursor->next;
  }
  return cursor;
}

static void unparent_direct_children(MaterialLayerStack *stack, MaterialLayer *group)
{
  for (MaterialLayer &layer : stack->layers) {
    if (layer.parent_id == group->layer_id) {
      layer.parent_id = group->parent_id;
    }
  }
}

static std::string make_unique_group_name(const MaterialLayerStack *stack, const char *base_name)
{
  auto name_exists = [&](const char *candidate) {
    for (const MaterialLayer &layer : stack->layers) {
      if (layer.type == MA_LAYER_TYPE_GROUP && STREQ(layer.name, candidate)) {
        return true;
      }
    }
    return false;
  };

  if (!name_exists(base_name)) {
    return base_name;
  }

  for (int suffix = 2; suffix < 10000; suffix++) {
    char candidate[64];
    SNPRINTF(candidate, "%s %d", base_name, suffix);
    if (!name_exists(candidate)) {
      return candidate;
    }
  }
  return base_name;
}

static MaterialLayer *alloc_layer(MaterialLayerStack *stack,
                                  eMaterialLayerType type,
                                  const char *name)
{
  MaterialLayer *layer = MEM_new<MaterialLayer>(__func__);
  layer->layer_id = stack->next_layer_id++;
  layer->parent_id = -1;
  layer->type = type;
  layer->flag = MA_LAYER_VISIBLE | MA_LAYER_EXPANDED | MA_LAYER_USE_BASE_COLOR |
                MA_LAYER_USE_ROUGHNESS | MA_LAYER_USE_METALLIC;
  layer->blend_mode = MA_RAMP_BLEND;
  layer->opacity = 1.0f;

  if (name != nullptr && name[0] != '\0') {
    STRNCPY(layer->name, name);
  }
  else {
    SNPRINTF(layer->name,
             type == MA_LAYER_TYPE_GROUP ? "Group %d" : "Layer %d",
             stack->layers.count() + 1);
  }
  return layer;
}

MaterialLayer *BKE_material_layer_add(Material *ma, eMaterialLayerType type, const char *name)
{
  MaterialLayerStack *stack = BKE_material_layer_stack_ensure(ma);
  MaterialLayer *layer = alloc_layer(stack, type, name);

  const int new_index = stack->layers.count();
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

  /* Non-destructive: unparent direct children so deleting a group keeps its contents below. */
  if (layer->type == MA_LAYER_TYPE_GROUP) {
    unparent_direct_children(stack, layer);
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

static MaterialLayer *find_adjacent_sibling(MaterialLayerStack *stack,
                                            MaterialLayer *layer,
                                            const int direction)
{
  if (stack == nullptr || layer == nullptr || direction == 0) {
    return nullptr;
  }

  if (direction < 0) {
    for (MaterialLayer *cursor = layer->prev; cursor != nullptr; cursor = cursor->prev) {
      if (cursor->parent_id == layer->parent_id) {
        return cursor;
      }
      if (layer->parent_id != -1 && cursor->layer_id == layer->parent_id) {
        return nullptr;
      }
    }
    return nullptr;
  }

  for (MaterialLayer *cursor = find_subtree_end_after(stack, layer); cursor != nullptr;
       cursor = cursor->next)
  {
    if (cursor->parent_id == layer->parent_id) {
      return cursor;
    }
    if (layer->parent_id != -1 &&
        !BKE_material_layer_is_descendant_of(stack, cursor->layer_id, layer->parent_id))
    {
      return nullptr;
    }
  }
  return nullptr;
}

bool BKE_material_layer_can_move_step(MaterialLayerStack *stack, int index, int direction)
{
  if (stack == nullptr || direction == 0) {
    return false;
  }
  MaterialLayer *layer = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, index));
  return find_adjacent_sibling(stack, layer, direction) != nullptr;
}

bool BKE_material_layer_move_step(Material *ma, int index, int direction)
{
  if (ma == nullptr || ma->layer_stack == nullptr || direction == 0) {
    return false;
  }
  MaterialLayerStack *stack = ma->layer_stack;
  MaterialLayer *layer = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, index));
  MaterialLayer *sibling = find_adjacent_sibling(stack, layer, direction);
  if (sibling == nullptr) {
    return false;
  }

  const MaterialLayerDropLocation loc = (direction < 0) ? MaterialLayerDropLocation::Before :
                                                          MaterialLayerDropLocation::After;
  return BKE_material_layer_drop(ma, layer->layer_id, sibling->layer_id, loc);
}

bool BKE_material_layer_can_move_out(MaterialLayerStack *stack, int index)
{
  if (stack == nullptr) {
    return false;
  }
  const MaterialLayer *layer = static_cast<const MaterialLayer *>(
      BLI_findlink(&stack->layers, index));
  if (layer == nullptr || layer->parent_id == -1) {
    return false;
  }
  return BKE_material_layer_find_by_id(stack, layer->parent_id) != nullptr;
}

bool BKE_material_layer_move_out(Material *ma, int index)
{
  if (ma == nullptr || ma->layer_stack == nullptr) {
    return false;
  }
  MaterialLayerStack *stack = ma->layer_stack;
  MaterialLayer *layer = static_cast<MaterialLayer *>(BLI_findlink(&stack->layers, index));
  if (layer == nullptr || layer->parent_id == -1) {
    return false;
  }
  MaterialLayer *parent = BKE_material_layer_find_by_id(stack, layer->parent_id);
  if (parent == nullptr) {
    return false;
  }
  /* Move directly below the parent group, inheriting the parent group's own parent. */
  return BKE_material_layer_drop(ma, layer->layer_id, parent->layer_id, MaterialLayerDropLocation::After);
}

bool BKE_material_layer_set_type(Material *ma, MaterialLayer *layer, eMaterialLayerType new_type)
{
  if (ma == nullptr || ma->layer_stack == nullptr || layer == nullptr) {
    return false;
  }
  if (layer->type == new_type) {
    return false;
  }

  /* Switching a group to another type keeps everything grouped under it directly below it. */
  if (layer->type == MA_LAYER_TYPE_GROUP && new_type != MA_LAYER_TYPE_GROUP) {
    unparent_direct_children(ma->layer_stack, layer);
  }
  layer->type = new_type;
  return true;
}

bool BKE_material_layer_drop(Material *ma,
                             int drag_layer_id,
                             int target_layer_id,
                             MaterialLayerDropLocation location)
{
  if (ma == nullptr || ma->layer_stack == nullptr || drag_layer_id == target_layer_id) {
    return false;
  }

  MaterialLayerStack *stack = ma->layer_stack;
  MaterialLayer *drag = BKE_material_layer_find_by_id(stack, drag_layer_id);
  MaterialLayer *target = BKE_material_layer_find_by_id(stack, target_layer_id);
  if (drag == nullptr || target == nullptr || drag == target) {
    return false;
  }

  /* Cannot drop a group onto one of its own descendants. */
  if (drag->type == MA_LAYER_TYPE_GROUP &&
      BKE_material_layer_is_descendant_of(stack, target->layer_id, drag->layer_id))
  {
    return false;
  }

  Vector<MaterialLayer *> drag_subtree = collect_subtree(stack, drag);

  switch (location) {
    case MaterialLayerDropLocation::Before: {
      drag->parent_id = target->parent_id;
      insert_subtree_before(stack->layers, drag_subtree, target);
      break;
    }
    case MaterialLayerDropLocation::After: {
      /* Compute the end of target's subtree BEFORE changing drag->parent_id, otherwise drag
       * stops the scan early when moving out of target itself. */
      MaterialLayer *insert_before = find_subtree_end_after(stack, target);
      drag->parent_id = target->parent_id;
      /* Skip any node that belongs to drag_subtree itself. */
      while (insert_before != nullptr && drag_subtree.contains(insert_before)) {
        insert_before = insert_before->next;
      }
      insert_subtree_before(stack->layers, drag_subtree, insert_before);
      break;
    }
    case MaterialLayerDropLocation::Into: {
      if (target->type == MA_LAYER_TYPE_GROUP) {
        drag->parent_id = target->layer_id;
        target->flag |= MA_LAYER_EXPANDED;
        MaterialLayer *first_child = target->next;
        while (first_child != nullptr && drag_subtree.contains(first_child)) {
          first_child = first_child->next;
        }
        insert_subtree_before(stack->layers, drag_subtree, first_child);
      }
      else {
        /* Dropping onto a non-group layer creates a new group containing both:
         * target on top, dropped layer directly below it. */
        const std::string group_name = make_unique_group_name(stack, "new group");
        MaterialLayer *group = alloc_layer(stack, MA_LAYER_TYPE_GROUP, group_name.c_str());
        group->parent_id = target->parent_id;
        BLI_insertlinkbefore(&stack->layers, target, group);

        target->parent_id = group->layer_id;
        drag->parent_id = group->layer_id;

        /* Ensure drag_subtree sits directly after target. */
        MaterialLayer *after_target = target->next;
        while (after_target != nullptr && drag_subtree.contains(after_target)) {
          after_target = after_target->next;
        }
        insert_subtree_before(stack->layers, drag_subtree, after_target);
      }
      break;
    }
  }

  const int new_active = BLI_findindex(&stack->layers, drag);
  if (new_active >= 0) {
    stack->active_layer_index = new_active;
  }
  return true;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Minimal 2D Flattener (Phase 1, Isolated Group Evaluation)
 * \{ */

static Image *ensure_output_image(Main *bmain,
                                  Image **r_image,
                                  const int resolution,
                                  const char *name,
                                  const bool is_data,
                                  const float default_color[4])
{
  Image *ima = *r_image;
  if (ima == nullptr) {
    ima = BKE_image_add_generated(bmain,
                                  uint(resolution),
                                  uint(resolution),
                                  name,
                                  32,
                                  true,
                                  IMA_GENTYPE_BLANK,
                                  default_color,
                                  false,
                                  is_data,
                                  false);
    *r_image = ima;
    return ima;
  }

  ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, nullptr);
  const bool need_resize = (ibuf == nullptr || ibuf->x != resolution || ibuf->y != resolution);
  BKE_image_release_ibuf(ima, ibuf, nullptr);

  if (need_resize) {
    if (ImageTile *tile = ima->tiles.first()) {
      tile->gen_x = resolution;
      tile->gen_y = resolution;
    }
    BKE_image_scale(ima, resolution, resolution, nullptr);
    BKE_image_free_gpu_texture_caches(ima);
  }

  return ima;
}

static bool ensure_link(bNodeTree &ntree,
                        bNode &from_node,
                        const UString from_sock_id,
                        bNode &to_node,
                        const UString to_sock_id)
{
  bNodeSocket *from_sock = bke::node_find_socket(from_node, SOCK_OUT, from_sock_id);
  bNodeSocket *to_sock = bke::node_find_socket(to_node, SOCK_IN, to_sock_id);
  if (from_sock == nullptr || to_sock == nullptr) {
    return false;
  }
  if (to_sock->link != nullptr && to_sock->link->fromnode == &from_node &&
      to_sock->link->fromsock == from_sock)
  {
    return false;
  }
  if (to_sock->link != nullptr) {
    bke::node_remove_link(&ntree, *to_sock->link);
  }
  bke::node_add_link(ntree, from_node, *from_sock, to_node, *to_sock);
  return true;
}

static bNode *ensure_named_node(bNodeTree &ntree,
                                const int node_type,
                                const char *name,
                                const float loc_x,
                                const float loc_y,
                                bool &r_changed)
{
  bNode *node = bke::node_find_node_by_name(ntree, name);
  if (node == nullptr) {
    node = bke::node_add_static_node(nullptr, ntree, node_type);
    STRNCPY(node->name, name);
    node->location[0] = loc_x;
    node->location[1] = loc_y;
    r_changed = true;
  }
  return node;
}

static bool ensure_image_node_image(bNode &node, Image *ima)
{
  if (node.id == &ima->id) {
    return false;
  }
  if (node.id != nullptr) {
    id_us_min(node.id);
  }
  node.id = &ima->id;
  if (node.id != nullptr) {
    id_us_plus(node.id);
  }
  return true;
}

static bool ensure_shader_nodes(Main *bmain, Material *ma, MaterialLayerStack *stack)
{
  bNodeTree *ntree = ma->nodetree;
  if (ntree == nullptr) {
    return false;
  }

  bool changed = false;

  bNode *output = ntreeShaderOutputNode(ntree, SHD_OUTPUT_EEVEE);
  if (output == nullptr) {
    output = bke::node_add_static_node(nullptr, *ntree, SH_NODE_OUTPUT_MATERIAL);
    output->location[0] = 300.0f;
    output->location[1] = 0.0f;
    bke::node_set_active(*ntree, *output);
    changed = true;
  }

  bNode *bsdf = nullptr;
  if (bNodeSocket *surface_in = bke::node_find_socket(*output, SOCK_IN, "Surface"_ustr)) {
    if (surface_in->link != nullptr && surface_in->link->fromnode != nullptr &&
        surface_in->link->fromnode->type_legacy == SH_NODE_BSDF_PRINCIPLED)
    {
      bsdf = surface_in->link->fromnode;
    }
  }
  if (bsdf == nullptr) {
    bsdf = ensure_named_node(
        *ntree, SH_NODE_BSDF_PRINCIPLED, "FoxLayerStack_BSDF", 0.0f, 0.0f, changed);
    changed |= ensure_link(*ntree, *bsdf, "BSDF"_ustr, *output, "Surface"_ustr);
  }

  bNode *tex_bc = ensure_named_node(
      *ntree, SH_NODE_TEX_IMAGE, "FoxLayerStack_BaseColor", -600.0f, 300.0f, changed);
  bNode *tex_rough = ensure_named_node(
      *ntree, SH_NODE_TEX_IMAGE, "FoxLayerStack_Roughness", -600.0f, 0.0f, changed);
  bNode *tex_metal = ensure_named_node(
      *ntree, SH_NODE_TEX_IMAGE, "FoxLayerStack_Metallic", -600.0f, -300.0f, changed);
  bNode *tex_height = ensure_named_node(
      *ntree, SH_NODE_TEX_IMAGE, "FoxLayerStack_Height", -600.0f, -600.0f, changed);
  bNode *bump = ensure_named_node(
      *ntree, SH_NODE_BUMP, "FoxLayerStack_Bump", -280.0f, -450.0f, changed);

  changed |= ensure_image_node_image(*tex_bc, stack->out_base_color);
  changed |= ensure_image_node_image(*tex_rough, stack->out_roughness);
  changed |= ensure_image_node_image(*tex_metal, stack->out_metallic);
  changed |= ensure_image_node_image(*tex_height, stack->out_height);

  changed |= ensure_link(*ntree, *tex_bc, "Color"_ustr, *bsdf, "Base Color"_ustr);
  changed |= ensure_link(*ntree, *tex_rough, "Color"_ustr, *bsdf, "Roughness"_ustr);
  changed |= ensure_link(*ntree, *tex_metal, "Color"_ustr, *bsdf, "Metallic"_ustr);
  changed |= ensure_link(*ntree, *tex_height, "Color"_ustr, *bump, "Height"_ustr);
  changed |= ensure_link(*ntree, *bump, "Normal"_ustr, *bsdf, "Normal"_ustr);

  if (changed) {
    if (bNodeSocket *dist_sock = bke::node_find_socket(*bump, SOCK_IN, "Distance"_ustr)) {
      static_cast<bNodeSocketValueFloat *>(dist_sock->default_value)->value = 0.05f;
    }
    BKE_ntree_update_tag_all(ntree);
    BKE_ntree_update_after_single_tree_change(*bmain, *ntree);
  }

  return changed;
}

static float sample_mask_value(const ImBuf *mask_ibuf, const float u, const float v)
{
  const int mw = mask_ibuf->x;
  const int mh = mask_ibuf->y;
  if (mw <= 0 || mh <= 0) {
    return 1.0f;
  }

  const int mx = std::clamp(int(u * mw), 0, mw - 1);
  const int my = std::clamp(int(v * mh), 0, mh - 1);
  const size_t idx = (size_t(my) * size_t(mw) + size_t(mx)) * 4;

  if (const float *fbuf = mask_ibuf->float_data()) {
    const float lum = 0.2126f * fbuf[idx] + 0.7152f * fbuf[idx + 1] + 0.0722f * fbuf[idx + 2];
    return std::clamp(lum, 0.0f, 1.0f);
  }
  if (const uchar *bbuf = mask_ibuf->byte_data()) {
    const float lum = (0.2126f * bbuf[idx] + 0.7152f * bbuf[idx + 1] + 0.0722f * bbuf[idx + 2]) *
                      (1.0f / 255.0f);
    return std::clamp(lum, 0.0f, 1.0f);
  }
  return 1.0f;
}

struct ChannelSample {
  float val[4] = {0.0f, 0.0f, 0.0f, 0.0f}; /* val[3] = accumulated alpha in [0, 1] */
};

struct LayerEvalResult {
  ChannelSample base_color;
  ChannelSample roughness;
  ChannelSample metallic;
  ChannelSample height;
};

static inline void blend_channel(ChannelSample &dst,
                                 const float src[4],
                                 const float fac,
                                 const int blend_mode,
                                 const bool clamp_rgb)
{
  const float f = std::clamp(fac, 0.0f, 1.0f);
  if (f <= 0.0f) {
    return;
  }
  if (dst.val[3] <= 0.0f) {
    dst.val[0] = src[0];
    dst.val[1] = src[1];
    dst.val[2] = src[2];
    dst.val[3] = f;
  }
  else {
    ramp_blend(blend_mode, dst.val, f, src);
    dst.val[3] = std::clamp(dst.val[3] + f * (1.0f - dst.val[3]), 0.0f, 1.0f);
  }
  if (clamp_rgb) {
    dst.val[0] = std::clamp(dst.val[0], 0.0f, 1.0f);
    dst.val[1] = dst.val[0];
    dst.val[2] = dst.val[0];
  }
}

struct EvalNode {
  const MaterialLayer *layer = nullptr;
  ImBuf *mask_ibuf = nullptr;
  void *mask_lock = nullptr;
  /* Children ordered bottom-to-top for compositing. */
  Vector<EvalNode *> children;
};

static void build_eval_nodes_recursive(MaterialLayerStack *stack,
                                       const int parent_id,
                                       Vector<std::unique_ptr<EvalNode>> &storage,
                                       Vector<EvalNode *> &r_out_children,
                                       bool &r_any_mask_image,
                                       const int depth = 0)
{
  if (depth > 64) {
    return;
  }
  /* Reverse order: bottom row composites first, top row composites last. */
  for (MaterialLayer *layer = stack->layers.last(); layer != nullptr; layer = layer->prev) {
    if (layer->parent_id != parent_id) {
      continue;
    }
    if ((layer->flag & MA_LAYER_VISIBLE) == 0 || layer->opacity <= 0.0f) {
      continue;
    }

    auto node = std::make_unique<EvalNode>();
    node->layer = layer;
    if ((layer->flag & MA_LAYER_USE_MASK) && layer->mask_image != nullptr) {
      node->mask_ibuf = BKE_image_acquire_ibuf(layer->mask_image, nullptr, &node->mask_lock);
      if (node->mask_ibuf != nullptr) {
        r_any_mask_image = true;
      }
    }

    EvalNode *node_ptr = node.get();
    storage.append(std::move(node));

    if (layer->type == MA_LAYER_TYPE_GROUP) {
      build_eval_nodes_recursive(
          stack, layer->layer_id, storage, node_ptr->children, r_any_mask_image, depth + 1);
      if (node_ptr->children.is_empty()) {
        continue;
      }
    }

    r_out_children.append(node_ptr);
  }
}

static void eval_node_list(Span<EvalNode *> nodes,
                           const bool use_mask_images,
                           const float u,
                           const float v,
                           LayerEvalResult &r_dst)
{
  for (const EvalNode *node : nodes) {
    const MaterialLayer &layer = *node->layer;

    float mask_val = 1.0f;
    if (layer.flag & MA_LAYER_USE_MASK) {
      if (use_mask_images && node->mask_ibuf != nullptr) {
        mask_val = sample_mask_value(node->mask_ibuf, u, v);
      }
      if (layer.flag & MA_LAYER_MASK_INVERT) {
        mask_val = 1.0f - mask_val;
      }
    }

    const float fac = layer.opacity * mask_val;
    if (fac <= 0.0f) {
      continue;
    }

    if (layer.type == MA_LAYER_TYPE_GROUP) {
      /* Evaluate group isolated starting from transparent (alpha = 0 per channel). */
      LayerEvalResult group_res;
      eval_node_list(node->children, use_mask_images, u, v, group_res);

      if (group_res.base_color.val[3] > 0.0f) {
        blend_channel(r_dst.base_color,
                      group_res.base_color.val,
                      fac * group_res.base_color.val[3],
                      layer.blend_mode,
                      false);
      }
      if (group_res.roughness.val[3] > 0.0f) {
        blend_channel(r_dst.roughness,
                      group_res.roughness.val,
                      fac * group_res.roughness.val[3],
                      layer.blend_mode,
                      true);
      }
      if (group_res.metallic.val[3] > 0.0f) {
        blend_channel(r_dst.metallic,
                      group_res.metallic.val,
                      fac * group_res.metallic.val[3],
                      layer.blend_mode,
                      true);
      }
      if (group_res.height.val[3] > 0.0f) {
        blend_channel(r_dst.height,
                      group_res.height.val,
                      fac * group_res.height.val[3],
                      layer.blend_mode,
                      true);
      }
    }
    else {
      if (layer.flag & MA_LAYER_USE_BASE_COLOR) {
        blend_channel(r_dst.base_color, layer.base_color, fac, layer.blend_mode, false);
      }
      if (layer.flag & MA_LAYER_USE_ROUGHNESS) {
        const float src[4] = {layer.roughness, layer.roughness, layer.roughness, 1.0f};
        blend_channel(r_dst.roughness, src, fac, layer.blend_mode, true);
      }
      if (layer.flag & MA_LAYER_USE_METALLIC) {
        const float src[4] = {layer.metallic, layer.metallic, layer.metallic, 1.0f};
        blend_channel(r_dst.metallic, src, fac, layer.blend_mode, true);
      }
      if (layer.flag & MA_LAYER_USE_HEIGHT) {
        const float h = layer.height * 0.5f + 0.5f;
        const float src[4] = {h, h, h, 1.0f};
        blend_channel(r_dst.height, src, fac, layer.blend_mode, true);
      }
    }
  }
}

static void fill_image_solid(Image *ima, const float color[4])
{
  void *lock = nullptr;
  ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, &lock);
  if (ibuf == nullptr) {
    BKE_image_release_ibuf(ima, ibuf, lock);
    return;
  }

  float *dst = ibuf->float_data_for_write();
  const size_t pixel_count = size_t(ibuf->x) * size_t(ibuf->y);
  if (dst != nullptr) {
    for (size_t i = 0; i < pixel_count; i++) {
      const size_t off = i * 4;
      dst[off + 0] = color[0];
      dst[off + 1] = color[1];
      dst[off + 2] = color[2];
      dst[off + 3] = 1.0f;
    }
    IMB_mark_dirty(ibuf);
    IMB_partial_update_mark_full(ibuf);
  }

  BKE_image_release_ibuf(ima, ibuf, lock);
  BKE_image_free_gpu_texture_caches(ima);
}

bool BKE_material_layer_stack_flatten(Main *bmain, Material *ma)
{
  if (bmain == nullptr || ma == nullptr || ma->layer_stack == nullptr) {
    return false;
  }

  MaterialLayerStack *stack = ma->layer_stack;
  const int res = std::clamp(stack->resolution, 64, 16384);
  const std::string mat_name = ma->id.name + 2;

  const float default_bc[4] = {0.5f, 0.5f, 0.5f, 1.0f};
  const float default_rough[4] = {0.5f, 0.5f, 0.5f, 1.0f};
  const float default_metal[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  const float default_height[4] = {0.5f, 0.5f, 0.5f, 1.0f};

  ensure_output_image(
      bmain, &stack->out_base_color, res, (mat_name + "_BaseColor").c_str(), false, default_bc);
  ensure_output_image(
      bmain, &stack->out_roughness, res, (mat_name + "_Roughness").c_str(), true, default_rough);
  ensure_output_image(
      bmain, &stack->out_metallic, res, (mat_name + "_Metallic").c_str(), true, default_metal);
  ensure_output_image(
      bmain, &stack->out_height, res, (mat_name + "_Height").c_str(), true, default_height);

  const bool changed_tree = ensure_shader_nodes(bmain, ma, stack);

  Vector<std::unique_ptr<EvalNode>> node_storage;
  Vector<EvalNode *> root_nodes;
  bool any_mask_image = false;
  build_eval_nodes_recursive(stack, -1, node_storage, root_nodes, any_mask_image);

  auto init_defaults = [&]() {
    LayerEvalResult r;
    std::copy_n(default_bc, 4, r.base_color.val);
    std::copy_n(default_rough, 4, r.roughness.val);
    std::copy_n(default_metal, 4, r.metallic.val);
    std::copy_n(default_height, 4, r.height.val);
    return r;
  };

  if (!any_mask_image) {
    LayerEvalResult result = init_defaults();
    eval_node_list(root_nodes, false, 0.0f, 0.0f, result);

    fill_image_solid(stack->out_base_color, result.base_color.val);
    fill_image_solid(stack->out_roughness, result.roughness.val);
    fill_image_solid(stack->out_metallic, result.metallic.val);
    fill_image_solid(stack->out_height, result.height.val);
  }
  else {
    void *lock_bc = nullptr, *lock_r = nullptr, *lock_m = nullptr, *lock_h = nullptr;
    ImBuf *ibuf_bc = BKE_image_acquire_ibuf(stack->out_base_color, nullptr, &lock_bc);
    ImBuf *ibuf_r = BKE_image_acquire_ibuf(stack->out_roughness, nullptr, &lock_r);
    ImBuf *ibuf_m = BKE_image_acquire_ibuf(stack->out_metallic, nullptr, &lock_m);
    ImBuf *ibuf_h = BKE_image_acquire_ibuf(stack->out_height, nullptr, &lock_h);

    if (ibuf_bc && ibuf_r && ibuf_m && ibuf_h) {
      float *dst_bc = ibuf_bc->float_data_for_write();
      float *dst_r = ibuf_r->float_data_for_write();
      float *dst_m = ibuf_m->float_data_for_write();
      float *dst_h = ibuf_h->float_data_for_write();

      if (dst_bc && dst_r && dst_m && dst_h) {
        const float inv_w = 1.0f / float(res);
        const float inv_h = 1.0f / float(res);

        for (int y = 0; y < res; y++) {
          const float v = (float(y) + 0.5f) * inv_h;
          for (int x = 0; x < res; x++) {
            const float u = (float(x) + 0.5f) * inv_w;

            LayerEvalResult result = init_defaults();
            eval_node_list(root_nodes, true, u, v, result);

            const size_t off = (size_t(y) * size_t(res) + size_t(x)) * 4;
            dst_bc[off + 0] = result.base_color.val[0];
            dst_bc[off + 1] = result.base_color.val[1];
            dst_bc[off + 2] = result.base_color.val[2];
            dst_bc[off + 3] = 1.0f;

            dst_r[off + 0] = result.roughness.val[0];
            dst_r[off + 1] = result.roughness.val[1];
            dst_r[off + 2] = result.roughness.val[2];
            dst_r[off + 3] = 1.0f;

            dst_m[off + 0] = result.metallic.val[0];
            dst_m[off + 1] = result.metallic.val[1];
            dst_m[off + 2] = result.metallic.val[2];
            dst_m[off + 3] = 1.0f;

            dst_h[off + 0] = result.height.val[0];
            dst_h[off + 1] = result.height.val[1];
            dst_h[off + 2] = result.height.val[2];
            dst_h[off + 3] = 1.0f;
          }
        }

        IMB_mark_dirty(ibuf_bc);
        IMB_mark_dirty(ibuf_r);
        IMB_mark_dirty(ibuf_m);
        IMB_mark_dirty(ibuf_h);
        IMB_partial_update_mark_full(ibuf_bc);
        IMB_partial_update_mark_full(ibuf_r);
        IMB_partial_update_mark_full(ibuf_m);
        IMB_partial_update_mark_full(ibuf_h);
      }
    }

    BKE_image_release_ibuf(stack->out_base_color, ibuf_bc, lock_bc);
    BKE_image_release_ibuf(stack->out_roughness, ibuf_r, lock_r);
    BKE_image_release_ibuf(stack->out_metallic, ibuf_m, lock_m);
    BKE_image_release_ibuf(stack->out_height, ibuf_h, lock_h);

    BKE_image_free_gpu_texture_caches(stack->out_base_color);
    BKE_image_free_gpu_texture_caches(stack->out_roughness);
    BKE_image_free_gpu_texture_caches(stack->out_metallic);
    BKE_image_free_gpu_texture_caches(stack->out_height);
  }

  for (std::unique_ptr<EvalNode> &node : node_storage) {
    if (node->mask_ibuf != nullptr) {
      BKE_image_release_ibuf(node->layer->mask_image, node->mask_ibuf, node->mask_lock);
    }
  }

  return changed_tree;
}

void BKE_material_layer_stacks_flatten_all(Main *bmain)
{
  if (bmain == nullptr) {
    return;
  }
  for (Material &ma : bmain->materials) {
    if (ma.layer_stack != nullptr) {
      BKE_material_layer_stack_flatten(bmain, &ma);
    }
  }
}

/** \} */

}  // namespace blender
