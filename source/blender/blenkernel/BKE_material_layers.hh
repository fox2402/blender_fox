/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bke
 * \brief Multi-channel texture layer stack data management for materials.
 */

#include "DNA_material_types.h"

namespace blender {

struct BlendDataReader;
struct BlendWriter;
struct LibraryForeachIDData;
struct Main;
struct Material;
struct MaterialLayer;
struct MaterialLayerStack;

/* Lifecycle & .blend I/O. */
MaterialLayerStack *BKE_material_layer_stack_ensure(Material *ma);
MaterialLayerStack *BKE_material_layer_stack_copy(const MaterialLayerStack *src, bool is_localized);
void BKE_material_layer_stack_free(MaterialLayerStack **layer_stack);
void BKE_material_layer_stack_foreach_id(MaterialLayerStack *stack, LibraryForeachIDData *data);
void BKE_material_layer_stack_blend_write(BlendWriter *writer, MaterialLayerStack *stack);
void BKE_material_layer_stack_blend_read_data(BlendDataReader *reader,
                                              MaterialLayerStack **layer_stack);

/* Layer operations. */
MaterialLayer *BKE_material_layer_add(Material *ma, eMaterialLayerType type, const char *name);
bool BKE_material_layer_remove(Material *ma, int index);
bool BKE_material_layer_move(Material *ma, int from_index, int to_index);
MaterialLayer *BKE_material_layer_find_by_id(MaterialLayerStack *stack, int layer_id);

/**
 * Flatten the material's layer stack (bottom-to-top, i.e. reverse list order so row 0 is on top)
 * into its fixed output #Image textures and ensure they are wired into a Principled BSDF.
 *
 * \return true if the shader node tree topology was created or relinked.
 */
bool BKE_material_layer_stack_flatten(Main *bmain, Material *ma);

}  // namespace blender
