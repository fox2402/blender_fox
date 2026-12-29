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
#include "BKE_material.hh"
#include "BKE_material_layers.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"
#include "BKE_node_tree_update.hh"

#include "NOD_shader.h"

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

/* -------------------------------------------------------------------- */
/** \name Minimal 2D Flattener (Phase 1)
 * \{ */

static bool is_layer_effectively_visible(MaterialLayerStack *stack, const MaterialLayer *layer)
{
  if ((layer->flag & MA_LAYER_VISIBLE) == 0) {
    return false;
  }

  int pid = layer->parent_id;
  int guard = 0;
  while (pid != -1 && guard < 128) {
    const MaterialLayer *parent = BKE_material_layer_find_by_id(stack, pid);
    if (parent == nullptr) {
      break;
    }
    if ((parent->flag & MA_LAYER_VISIBLE) == 0) {
      return false;
    }
    pid = parent->parent_id;
    guard++;
  }
  return true;
}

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
    ima->gen_x = resolution;
    ima->gen_y = resolution;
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

static bNode *ensure_named_node(
    bNodeTree &ntree, const int node_type, const char *name, const float loc_x, const float loc_y, bool &r_changed)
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
    bsdf = ensure_named_node(*ntree, SH_NODE_BSDF_PRINCIPLED, "FoxLayerStack_BSDF", 0.0f, 0.0f, changed);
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
    /* Luminance of RGB. */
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

struct ActiveLayerEval {
  const MaterialLayer *layer = nullptr;
  ImBuf *mask_ibuf = nullptr;
  void *mask_lock = nullptr;
};

static inline void composite_layer_pixel(const MaterialLayer &layer,
                                         const float fac,
                                         float bc[4],
                                         float rough[4],
                                         float metal[4],
                                         float height[4])
{
  if (fac <= 0.0f) {
    return;
  }
  if (layer.flag & MA_LAYER_USE_BASE_COLOR) {
    ramp_blend(layer.blend_mode, bc, fac, layer.base_color);
    bc[3] = 1.0f;
  }
  if (layer.flag & MA_LAYER_USE_ROUGHNESS) {
    const float src[4] = {layer.roughness, layer.roughness, layer.roughness, 1.0f};
    ramp_blend(layer.blend_mode, rough, fac, src);
    rough[0] = std::clamp(rough[0], 0.0f, 1.0f);
    rough[1] = rough[0];
    rough[2] = rough[0];
    rough[3] = 1.0f;
  }
  if (layer.flag & MA_LAYER_USE_METALLIC) {
    const float src[4] = {layer.metallic, layer.metallic, layer.metallic, 1.0f};
    ramp_blend(layer.blend_mode, metal, fac, src);
    metal[0] = std::clamp(metal[0], 0.0f, 1.0f);
    metal[1] = metal[0];
    metal[2] = metal[0];
    metal[3] = 1.0f;
  }
  if (layer.flag & MA_LAYER_USE_HEIGHT) {
    const float h = layer.height * 0.5f + 0.5f;
    const float src[4] = {h, h, h, 1.0f};
    ramp_blend(layer.blend_mode, height, fac, src);
    height[0] = std::clamp(height[0], 0.0f, 1.0f);
    height[1] = height[0];
    height[2] = height[0];
    height[3] = 1.0f;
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
      dst[off + 3] = color[3];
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

  /* Gather active layers bottom-to-top (reverse list order so row 0 is on top). */
  Vector<ActiveLayerEval> active_layers;
  bool any_mask_image = false;

  for (MaterialLayer *layer = stack->layers.last(); layer != nullptr; layer = layer->prev) {
    if (layer->type == MA_LAYER_TYPE_GROUP || layer->opacity <= 0.0f) {
      continue;
    }
    if (!is_layer_effectively_visible(stack, layer)) {
      continue;
    }

    ActiveLayerEval eval;
    eval.layer = layer;
    if ((layer->flag & MA_LAYER_USE_MASK) && layer->mask_image != nullptr) {
      eval.mask_ibuf = BKE_image_acquire_ibuf(layer->mask_image, nullptr, &eval.mask_lock);
      if (eval.mask_ibuf != nullptr) {
        any_mask_image = true;
      }
    }
    active_layers.append(eval);
  }

  if (!any_mask_image) {
    /* Fast path: evaluate a single pixel and fill all 4 output textures. */
    float bc[4] = {default_bc[0], default_bc[1], default_bc[2], 1.0f};
    float rough[4] = {default_rough[0], default_rough[1], default_rough[2], 1.0f};
    float metal[4] = {default_metal[0], default_metal[1], default_metal[2], 1.0f};
    float height[4] = {default_height[0], default_height[1], default_height[2], 1.0f};

    for (const ActiveLayerEval &eval : active_layers) {
      const float mask_val = (eval.layer->flag & MA_LAYER_USE_MASK) ?
                                 ((eval.layer->flag & MA_LAYER_MASK_INVERT) ? 0.0f : 1.0f) :
                                 1.0f;
      composite_layer_pixel(*eval.layer, eval.layer->opacity * mask_val, bc, rough, metal, height);
    }

    fill_image_solid(stack->out_base_color, bc);
    fill_image_solid(stack->out_roughness, rough);
    fill_image_solid(stack->out_metallic, metal);
    fill_image_solid(stack->out_height, height);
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

            float bc[4] = {default_bc[0], default_bc[1], default_bc[2], 1.0f};
            float rough[4] = {default_rough[0], default_rough[1], default_rough[2], 1.0f};
            float metal[4] = {default_metal[0], default_metal[1], default_metal[2], 1.0f};
            float height[4] = {default_height[0], default_height[1], default_height[2], 1.0f};

            for (const ActiveLayerEval &eval : active_layers) {
              float mask_val = 1.0f;
              if (eval.layer->flag & MA_LAYER_USE_MASK) {
                if (eval.mask_ibuf != nullptr) {
                  mask_val = sample_mask_value(eval.mask_ibuf, u, v);
                }
                if (eval.layer->flag & MA_LAYER_MASK_INVERT) {
                  mask_val = 1.0f - mask_val;
                }
              }
              composite_layer_pixel(
                  *eval.layer, eval.layer->opacity * mask_val, bc, rough, metal, height);
            }

            const size_t off = (size_t(y) * size_t(res) + size_t(x)) * 4;
            dst_bc[off + 0] = bc[0];
            dst_bc[off + 1] = bc[1];
            dst_bc[off + 2] = bc[2];
            dst_bc[off + 3] = 1.0f;

            dst_r[off + 0] = rough[0];
            dst_r[off + 1] = rough[1];
            dst_r[off + 2] = rough[2];
            dst_r[off + 3] = 1.0f;

            dst_m[off + 0] = metal[0];
            dst_m[off + 1] = metal[1];
            dst_m[off + 2] = metal[2];
            dst_m[off + 3] = 1.0f;

            dst_h[off + 0] = height[0];
            dst_h[off + 1] = height[1];
            dst_h[off + 2] = height[2];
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

  for (ActiveLayerEval &eval : active_layers) {
    if (eval.mask_ibuf != nullptr) {
      BKE_image_release_ibuf(eval.layer->mask_image, eval.mask_ibuf, eval.mask_lock);
    }
  }

  return changed_tree;
}

/** \} */

}  // namespace blender
