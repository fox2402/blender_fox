# SPDX-FileCopyrightText: 2009-2023 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import bpy
from bpy.types import Menu, Panel, UIList
from bpy.app.translations import contexts as i18n_contexts
from rna_prop_ui import PropertyPanel
from bpy_extras.node_utils import find_node_input

#FOX
from bpy.types import Menu, Operator, Panel, PropertyGroup, UIList
from bpy.props import CollectionProperty, IntProperty, StringProperty, BoolProperty, FloatProperty, EnumProperty, FloatVectorProperty

from bl_ui.space_properties import PropertiesAnimationMixin


class MATERIAL_MT_context_menu(Menu):
    bl_label = "Material Specials"

    def draw(self, _context):
        layout = self.layout

        layout.operator("material.copy", icon='COPYDOWN')
        layout.operator("object.material_slot_copy")
        layout.operator("material.paste", icon='PASTEDOWN')

        layout.separator()
        layout.operator("object.material_slot_remove_unused")
        layout.operator("object.material_slot_remove_all")


class MATERIAL_UL_matslots(UIList):

    def draw_item(self, _context, layout, _data, item, icon, _active_data, _active_propname, _index):
        # assert(isinstance(item, bpy.types.MaterialSlot)
        # ob = data
        slot = item
        ma = slot.material

        layout.context_pointer_set("id", ma)
        layout.context_pointer_set("material_slot", slot)

        if ma:
            layout.prop(ma, "name", text="", emboss=False, icon_value=icon)
        else:
            layout.label(text="", icon_value=icon)


class MaterialButtonsPanel:
    bl_space_type = 'PROPERTIES'
    bl_region_type = 'WINDOW'
    bl_context = "material"
    # COMPAT_ENGINES must be defined in each subclass, external engines can add themselves here

    @classmethod
    def poll(cls, context):
        mat = context.material
        return mat and (context.engine in cls.COMPAT_ENGINES) and not mat.grease_pencil


class MATERIAL_PT_preview(MaterialButtonsPanel, Panel):
    bl_label = "Preview"
    bl_options = {'DEFAULT_CLOSED'}
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    def draw(self, context):
        self.layout.template_preview(context.material)


class MATERIAL_PT_custom_props(MaterialButtonsPanel, PropertyPanel, Panel):
    COMPAT_ENGINES = {
        'BLENDER_RENDER',
        'BLENDER_EEVEE',
        'BLENDER_WORKBENCH',
    }
    _context_path = "material"
    _property_type = bpy.types.Material


class EEVEE_MATERIAL_PT_context_material(MaterialButtonsPanel, Panel):
    bl_label = ""
    bl_context = "material"
    bl_options = {'HIDE_HEADER'}
    COMPAT_ENGINES = {
        'BLENDER_EEVEE',
        'BLENDER_WORKBENCH',
    }

    @classmethod
    def poll(cls, context):
        ob = context.object
        mat = context.material

        if mat and mat.grease_pencil:
            return False
        if ob and ob.type == 'GREASEPENCIL':
            return False

        return (
            (ob or mat) and
            (context.engine in cls.COMPAT_ENGINES)
        )

    def draw(self, context):
        layout = self.layout

        mat = context.material
        ob = context.object
        slot = context.material_slot
        space = context.space_data

        if ob:
            is_sortable = len(ob.material_slots) > 1
            rows = 3
            if is_sortable:
                rows = 5

            row = layout.row()

            row.template_list("MATERIAL_UL_matslots", "", ob, "material_slots", ob, "active_material_index", rows=rows)

            col = row.column(align=True)
            col.operator("object.material_slot_add", icon='ADD', text="")
            col.operator("object.material_slot_remove", icon='REMOVE', text="")

            col.separator()

            col.menu("MATERIAL_MT_context_menu", icon='DOWNARROW_HLT', text="")

            if is_sortable:
                col.separator()

                col.operator("object.material_slot_move", icon='TRIA_UP', text="").direction = 'UP'
                col.operator("object.material_slot_move", icon='TRIA_DOWN', text="").direction = 'DOWN'

        row = layout.row()

        if ob:
            row.template_ID(ob, "active_material", new="material.new")

            if slot:
                row.prop(slot, "link", icon_only=True)

            if ob.mode == 'EDIT':
                row = layout.row(align=True)
                row.operator("object.material_slot_assign", text="Assign")
                if ob.type != 'FONT':
                    row.operator("object.material_slot_select", text="Select")
                    row.operator("object.material_slot_deselect", text="Deselect")

        elif mat:
            row.template_ID(space, "pin_id")


def panel_node_draw(layout, ntree, _output_type, input_name):
    node = ntree.get_output_node('EEVEE')

    if node:
        input = find_node_input(node, input_name)
        if input:
            layout.template_node_view(ntree, node, input)
        else:
            layout.label(text="Incompatible output node")
    else:
        layout.label(text="No output node")


class EEVEE_MATERIAL_PT_surface(MaterialButtonsPanel, Panel):
    bl_label = "Surface"
    bl_context = "material"
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    def draw(self, context):
        layout = self.layout

        mat = context.material

        layout.use_property_split = True
        panel_node_draw(layout, mat.node_tree, 'OUTPUT_MATERIAL', "Surface")


class EEVEE_MATERIAL_PT_volume(MaterialButtonsPanel, Panel):
    bl_label = "Volume"
    bl_translation_context = i18n_contexts.id_id
    bl_context = "material"
    bl_options = {'DEFAULT_CLOSED'}
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    @classmethod
    def poll(cls, context):
        engine = context.engine
        mat = context.material
        return mat and (engine in cls.COMPAT_ENGINES) and not mat.grease_pencil

    def draw(self, context):
        layout = self.layout

        layout.use_property_split = True

        mat = context.material

        panel_node_draw(layout, mat.node_tree, 'OUTPUT_MATERIAL', "Volume")


class EEVEE_MATERIAL_PT_displacement(MaterialButtonsPanel, Panel):
    bl_label = "Displacement"
    bl_context = "material"
    bl_options = {'DEFAULT_CLOSED'}
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    @classmethod
    def poll(cls, context):
        engine = context.engine
        mat = context.material
        return mat and (engine in cls.COMPAT_ENGINES) and not mat.grease_pencil

    def draw(self, context):
        layout = self.layout

        layout.use_property_split = True

        mat = context.material

        panel_node_draw(layout, mat.node_tree, 'OUTPUT_MATERIAL', "Displacement")


class EEVEE_MATERIAL_PT_thickness(MaterialButtonsPanel, Panel):
    bl_label = "Thickness"
    bl_translation_context = i18n_contexts.id_material
    bl_context = "material"
    bl_options = {'DEFAULT_CLOSED'}
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    @classmethod
    def poll(cls, context):
        engine = context.engine
        mat = context.material
        return mat and (engine in cls.COMPAT_ENGINES) and not mat.grease_pencil

    def draw(self, context):
        layout = self.layout

        layout.use_property_split = True

        mat = context.material

        panel_node_draw(layout, mat.node_tree, 'OUTPUT_MATERIAL', "Thickness")


def draw_material_surface_settings(layout, mat, is_eevee=True):
    col = layout.column(heading="Backface Culling")
    col.prop(mat, "use_backface_culling", text="Camera")
    col.prop(mat, "use_backface_culling_shadow", text="Shadow")
    col.prop(mat, "use_backface_culling_lightprobe_volume", text="Light Probe Volume")

    col = layout.column(align=True)

    if is_eevee:
        col.prop(mat, "displacement_method", text="Displacement")
        col = col.column(align=True)

    # NOTE: "max_vertex_displacement" also drives the max offset when using Shadow Ray-cast with a custom Position.
    col.enabled = mat.displacement_method != 'BUMP' or is_eevee

    # Clarify that this is for displacement if the displacement method setting is not above.
    max_diplacement_text = "Max Distance" if is_eevee else "Max Displacement"
    col.prop(mat, "max_vertex_displacement", text=max_diplacement_text)

    if mat.displacement_method == 'DISPLACEMENT':
        layout.label(text="Unsupported displacement method", icon='STATUS_ERROR')

    if is_eevee:
        layout.prop(mat, "use_transparent_shadow")

    col = layout.column()
    col.prop(mat, "surface_render_method", text="Render Method")
    if mat.surface_render_method == 'BLENDED':
        col.prop(mat, "use_transparency_overlap", text="Transparency Overlap")
    elif mat.surface_render_method == 'DITHERED':
        col.prop(mat, "use_raytrace_refraction", text="Raytraced Transmission")

    col = layout.column()
    col.prop(mat, "thickness_mode", text="Thickness")
    if mat.surface_render_method == 'DITHERED':
        col.prop(mat, "use_thickness_from_shadow", text="From Shadow")


def draw_material_volume_settings(layout, mat, is_eevee=True):
    layout.prop(mat, "volume_intersection_method", text="Intersection" if is_eevee else "Volume Intersection")


def draw_material_settings(self, context):
    layout = self.layout
    layout.use_property_split = True
    layout.use_property_decorate = False

    mat = context.material

    draw_material_surface_settings(layout, mat, False)
    draw_material_volume_settings(layout, mat, False)


class EEVEE_MATERIAL_PT_viewport_settings(MaterialButtonsPanel, Panel):
    bl_label = "Settings"
    bl_context = "material"
    bl_parent_id = "MATERIAL_PT_viewport"
    COMPAT_ENGINES = {'BLENDER_RENDER'}

    def draw(self, context):
        draw_material_settings(self, context)


class EEVEE_MATERIAL_PT_settings(MaterialButtonsPanel, Panel):
    bl_label = "Settings"
    bl_context = "material"
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True
        layout.use_property_decorate = False

        mat = context.material

        layout.prop(mat, "pass_index")


class EEVEE_MATERIAL_PT_settings_surface(MaterialButtonsPanel, Panel):
    bl_label = "Surface"
    bl_context = "material"
    bl_parent_id = "EEVEE_MATERIAL_PT_settings"
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True
        layout.use_property_decorate = False

        mat = context.material

        draw_material_surface_settings(layout, mat)


class EEVEE_MATERIAL_PT_settings_volume(MaterialButtonsPanel, Panel):
    bl_label = "Volume"
    bl_context = "material"
    bl_parent_id = "EEVEE_MATERIAL_PT_settings"
    COMPAT_ENGINES = {'BLENDER_EEVEE'}

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True
        layout.use_property_decorate = False

        mat = context.material

        draw_material_volume_settings(layout, mat)


class MATERIAL_PT_viewport(MaterialButtonsPanel, Panel):
    bl_label = "Viewport Display"
    bl_context = "material"
    bl_options = {'DEFAULT_CLOSED'}
    bl_order = 10

    @classmethod
    def poll(cls, context):
        mat = context.material
        return mat and not mat.grease_pencil

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True

        mat = context.material

        col = layout.column()
        col.prop(mat, "diffuse_color", text="Color")
        col.prop(mat, "metallic")
        col.prop(mat, "roughness")


class MATERIAL_PT_lineart(MaterialButtonsPanel, Panel):
    bl_label = "Line Art"
    bl_options = {'DEFAULT_CLOSED'}
    bl_order = 10

    @classmethod
    def poll(cls, context):
        mat = context.material
        return mat and not mat.grease_pencil

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True

        mat = context.material
        lineart = mat.lineart

        layout.prop(lineart, "use_material_mask", text="Material Mask")

        col = layout.column(align=True)
        col.active = lineart.use_material_mask
        row = col.row(align=True, heading="Masks")
        for i in range(8):
            row.prop(lineart, "use_material_mask_bits", text=" ", index=i, toggle=True)
            if i == 3:
                row = col.row(align=True)

        row = layout.row(align=True, heading="Custom Occlusion")
        row.prop(lineart, "mat_occlusion", text="Levels")

        row = layout.row(heading="Intersection Priority")
        row.prop(lineart, "use_intersection_priority_override", text="")
        subrow = row.row()
        subrow.active = lineart.use_intersection_priority_override
        subrow.prop(lineart, "intersection_priority", text="")


class MATERIAL_PT_animation(MaterialButtonsPanel, Panel, PropertiesAnimationMixin):
    COMPAT_ENGINES = {
        'BLENDER_RENDER',
        'BLENDER_EEVEE',
        'BLENDER_WORKBENCH',
    }

    def draw(self, context):
        layout = self.layout
        layout.use_property_split = True
        layout.use_property_decorate = False

        # MaterialButtonsPanel.poll ensures this is not None.
        material = context.material

        col = layout.column(align=True)
        col.label(text="Material")
        self.draw_action_and_slot_selector(context, col, material)

        if node_tree := material.node_tree:
            col = layout.column(align=True)
            col.label(text="Shader Node Tree")
            self.draw_action_and_slot_selector(context, col, node_tree)

#FOX Pannel
class TextureLayerItem(PropertyGroup):
    name: StringProperty(name="Name", default="Layer")
    visible: BoolProperty(name="Visible", default=True)
    isExpanded: BoolProperty(name="IsExpanded", default=True)
    layer_id: IntProperty(default=0)
    parent_id: IntProperty(default=-1)
    opacity: FloatProperty(name="Opacity", default=1.0, min=0.0, max=1.0, subtype='FACTOR')
    layer_type: EnumProperty(
        name="Layer Type",
        items=[
            ('FILL', " Fill", ""),
            ('PAINT', "Paint", ""),
            ('MASK', "Mask", ""),
            ('GROUP', "Group", ""),
        ],
        default='FILL',
    )
    blend_mode: EnumProperty(
        name="Blend Mode",
        items=[
            ('MIX', "Mix", ""),
            ('MULTIPLY', "Multiply", ""),
            ('ADD', "Add", ""),
            ('SCREEN', "Screen", ""),
        ],
        default='MIX',
    )
    base_color: FloatVectorProperty(
        name="Base Color",
        subtype='COLOR',
        size=4,
        default=(0.8, 0.8, 0.8, 1.0),
        min=0.0,
        max=1.0,
    )


def get_layer_depth(layers, item):
    by_id = {layer.layer_id: layer for layer in layers}
    depth = 0
    visited = {item.layer_id}
    pid = item.parent_id
    while pid != -1 and pid in by_id and pid not in visited:
        visited.add(pid)
        depth += 1
        pid = by_id[pid].parent_id
    return depth

class MATERIAL_UL_texture_layers(UIList):
    def draw_item(self, _context, layout, data, item, _icon, _active_data, _active_propname, _index):

        depth = get_layer_depth(data.texture_layers, item)

        row = layout.row(align=True)
        row.prop(item, "visible", text="", icon=('HIDE_OFF' if item.visible else 'HIDE_ON'), emboss=False)
        if depth > 0:
            pad = row.row(align=True)
            pad.ui_units_x = depth * 0.8
            pad.label(text="")
        if item.layer_type == "GROUP":
            tri = 'TRIA_DOWN' if item.isExpanded else 'TRIA_RIGHT'
            row.prop(item, "expanded", text="", icon=tri, emboss=False)
            row.label(text="", icon='FILE_FOLDER')
        else:
            row.label(text="", icon='IMAGE_DATA')

        row = layout.row(align=True)
        icon = 'HIDE_OFF' if item.visible else 'HIDE_ON'
        row.prop(item, "visible", text="", icon=icon, emboss=False)


        col = row.column(align=True)
        col.prop(item, "name", text="", emboss=False)
        sub = col.row(align=True)
        sub.scale_y = 0.85
        sub.prop(item, "blend_mode", text="")
        sub.prop(item, "opacity", text="")
        row.prop(item, "layer_type", text="")

def filter_items(self, _context, data, propname):
    items = getattr(data, propname)
    by_id = {it.layer_id: it for it in items}
    flt_flags = []
    for it in items:
        hidden = False
        pid = it.parent_id
        while pid != -1 and pid in by_id:
            parent = by_id[pid]
            if not parent.expanded:
                hidden = True
                break
            pid = parent.parent_id
        # 0 hides the row; self.bitflag_filter_item shows it
        flt_flags.append(0 if hidden else self.bitflag_filter_item)
    return flt_flags, []
        

class MATERIAL_OT_texture_layer_move(Operator):
    bl_idname = "material.texture_layer_move"
    bl_label = "Move Texture Layer"
    bl_options = {'REGISTER', 'UNDO'}

    direction: EnumProperty(
        items=[
            ('UP', "Up", "Move layer up"),
            ('DOWN', "Down", "Move layer down"),
        ]
    )

    def execute(self, context):
        mat = context.material
        layers = mat.texture_layers
        idx = mat.active_texture_layer_index

        if self.direction == 'UP' and idx > 0:
            new_idx = idx - 1
        elif self.direction == 'DOWN' and idx < len(layers) - 1:
            new_idx = idx + 1
        else:
            return {'CANCELLED'}

        layers.move(idx, new_idx)
        mat.active_texture_layer_index = new_idx
        return {'FINISHED'}

class MATERIAL_OT_texture_layer_add(Operator):
    bl_idname = "material.texture_layer_add"
    bl_label = "Add Texture Layer"
    bl_options = {'REGISTER', 'UNDO'}

    def execute(self, context):
        mat = context.material
        layer = mat.texture_layers.add()
        layer.name = f"Layer {len(mat.texture_layers)}"
        mat.active_texture_layer_index = len(mat.texture_layers) - 1
        return {'FINISHED'}


class MATERIAL_OT_texture_layer_remove(Operator):
    bl_idname = "material.texture_layer_remove"
    bl_label = "Remove Texture Layer"
    bl_options = {'REGISTER', 'UNDO'}

    def execute(self, context):
        mat = context.material
        idx = mat.active_texture_layer_index
        if 0 <= idx < len(mat.texture_layers):
            mat.texture_layers.remove(idx)
            mat.active_texture_layer_index = max(0, idx - 1)
        return {'FINISHED'}

    
class MATERIAL_PT_texture_layers(MaterialButtonsPanel, Panel):
    bl_label = "Texture Layers"
    bl_context = "material"
    bl_options = {'DEFAULT_CLOSED'}  # remove this line if you want it open by default
    COMPAT_ENGINES = {
        'BLENDER_RENDER',
        'BLENDER_EEVEE',
        'BLENDER_WORKBENCH',
    }

    def draw(self, context):
        layout = self.layout
        mat = context.material

        row = layout.row()
        row.template_list(
            "MATERIAL_UL_texture_layers", "",
            mat, "texture_layers",
            mat, "active_texture_layer_index",
            rows=4,
        )

        col = row.column(align=True)
        col.operator("material.texture_layer_add", icon='ADD', text="")
        col.operator("material.texture_layer_remove", icon='REMOVE', text="")

        if len(mat.texture_layers) > 1:
            idx = mat.active_texture_layer_index
            col.separator()

            up = col.row(align=True)
            up.enabled = idx > 0
            up.operator("material.texture_layer_move", icon='TRIA_UP', text="").direction = 'UP'

            down = col.row(align=True)
            down.enabled = idx < len(mat.texture_layers) - 1
            down.operator("material.texture_layer_move", icon='TRIA_DOWN', text="").direction = 'DOWN'

#FOX Pannel ends

classes = (
    #FOX register
    TextureLayerItem,
    MATERIAL_UL_texture_layers,
    MATERIAL_OT_texture_layer_move,
    MATERIAL_OT_texture_layer_add,
    MATERIAL_OT_texture_layer_remove,
    MATERIAL_PT_texture_layers,
    #FOX ends register
    MATERIAL_MT_context_menu,
    MATERIAL_UL_matslots,
    MATERIAL_PT_preview,
    EEVEE_MATERIAL_PT_context_material,
    EEVEE_MATERIAL_PT_surface,
    EEVEE_MATERIAL_PT_volume,
    EEVEE_MATERIAL_PT_displacement,
    EEVEE_MATERIAL_PT_thickness,
    EEVEE_MATERIAL_PT_settings,
    EEVEE_MATERIAL_PT_settings_surface,
    EEVEE_MATERIAL_PT_settings_volume,
    MATERIAL_PT_lineart,
    MATERIAL_PT_viewport,
    EEVEE_MATERIAL_PT_viewport_settings,
    MATERIAL_PT_animation,
    MATERIAL_PT_custom_props,
)

def register_props():
    bpy.types.Material.texture_layers = CollectionProperty(type=TextureLayerItem)
    bpy.types.Material.active_texture_layer_index = IntProperty(default=0)


def unregister_props():
    del bpy.types.Material.active_texture_layer_index
    del bpy.types.Material.texture_layers

if __name__ == "__main__":  # only for live edit.
    from bpy.utils import register_class
    for cls in classes:
        register_class(cls)
