# Firestorm MCP Server: Tools

This project lets AI agents such as Claude Code, Codex and ChatGPT see, debug and operate a running Firestorm viewer in Second Life, through MCP (Model Context Protocol).

**Status:** all 304 tools are written. Only a few have been tried in a running Firestorm so far.

Some tools only open the matching Firestorm window, and the user finishes there: object export and import, mesh and PBR material upload, and buying land.

Tools without a description do what their name says.

## MCP tab in Firestorm Preferences

- Turn the MCP server on or off, and see its status and port
- Copy or regenerate the access token
- Set each tool category to Off, Read only, Ask me first or Allow
- Choose which folders on the computer agents may use
- See recent agent actions
- Install Firestorm in the Claude app, the ChatGPT app and Codex, or Gemini CLI, with setup help for the others

## 1. Session and debugging

- `get_status`: login state, region, position and FPS
- `read_log`: filtered viewer log, with secrets hidden
- `take_screenshot`: the agent can look at the picture and read text in it
- `capture_object`: pictures of an object from several sides, so an agent can check its own building work
- `compare_screenshots`: show what changed before and after an edit
- `save_snapshot`: save a full-size picture to the computer
- `open_snapshot_window`
- `get_setting`
- `set_setting`
- `set_world_rendering`: turn 3D world drawing on or off to save GPU
- `get_events`: new chat, IMs, friend changes, arrivals and script errors

## 2. Scripts and notecards

These work in inventory and directly inside objects.

- `read_script`
- `read_notecard`
- `create_script`
- `create_notecard`
- `edit_script`: change only specific text
- `edit_notecard`: change only specific text
- `replace_script`: overwrite the whole script
- `replace_notecard`: overwrite the whole notecard
- `search_in_scripts`: find text across a folder or object
- `compile_script`: save, and return errors with line numbers
- `set_script_running`
- `reset_script`
- `get_script_errors`: runtime errors from your objects
- `restore_previous_version`: undo an agent's edit from a local backup

## 3. Object contents

- `list_object_contents`
- `add_to_object`: copy scripts or other items in from inventory
- `copy_from_object`: copy contents to inventory
- `rename_object_item`: rename a script, notecard or other item inside an object
- `set_object_item_description`
- `set_object_item_permissions`
- `remove_object_item`

## 4. Inventory

- `list_folder`
- `search_inventory`
- `get_item_info`
- `create_folder`
- `rename_item`
- `move_items`
- `copy_items`
- `create_link`
- `set_item_description`
- `set_item_permissions`
- `find_duplicates`: copies of items and folders, with the Inventory Organizer's choices of what to keep and leave out
- `find_demos`
- `search_inventory_regex`
- `plan_organization`: preview a tidy-up before anything moves
- `apply_organization`: run the approved preview
- `trash_items`
- `restore_from_trash`

## 5. Finding and inspecting objects

- `find_objects`: search by name, owner, distance or whether scripted
- `get_selected_objects`: whatever is selected in Firestorm
- `select_object`: highlight an object in Firestorm
- `get_object`: size, position, permissions and land impact
- `list_linkset`: every part of an object with its link number
- `list_faces`: texture, colour and material of each face
- `identify_face`: highlight a face to confirm which one it is

## 6. Building

Covers the Build window's General, Object and Features tabs, plus linking, grid and land tools. Every editing tool works on a whole object, on one linked part by its link number, or on several parts at once.

**Create and place**

- `create_prim`: box, prism, pyramid, tetrahedron, cylinder, cone, sphere, torus, tube or ring, including the half shapes
- `create_plant`: Second Life trees and grass
- `rez_object`: place an object from inventory into the world
- `duplicate_object`: make one copy or a row of copies with even spacing
- `take_object`: pick up into inventory
- `take_copy`
- `return_to_trash`: remove an object from the world into Trash

**Move and size**

- `move_object`
- `rotate_object`
- `scale_object`: includes stretching both sides and scaling textures with the object
- `align_objects`: line objects up by edge or centre
- `snap_to_grid`
- `set_grid_options`: world, local or reference grid, grid size and snapping
- `copy_transform`: copy position, size or rotation from one object to another

**Linked objects**

- `link_objects`: includes choosing which part becomes the root
- `unlink_objects`: unlink everything
- `unlink_part`: remove chosen parts and keep the rest linked
- `add_to_linkset`: link more parts into an existing object
- `set_root_part`: make a different part the root
- `edit_linked_part`: move, rotate, resize or restyle one part without unlinking
- `select_linked_part`: select a part in Firestorm, or step to the next or previous one
- `rename_linked_part`
- `find_linked_part`: find parts by name, size, texture or script

**Shape**

- `set_prim_type`: change a prim from one shape to another
- `set_prim_shape`: path cut, hollow, hole shape, twist, taper, shear, slice, skew, radius and revolutions
- `set_sculpt`: sculpt texture, stitching type, mirror and inside-out
- `copy_shape`: copy one prim's shape settings to another

**General**

- `rename_object`
- `set_object_description`
- `set_object_flags`: locked, physical, temporary or phantom
- `set_object_permissions`: next owner, group, everyone and export
- `set_object_group`
- `share_with_group`
- `set_click_action`: touch, sit, buy, pay, open, play media or zoom
- `set_for_sale`: price and sale type; always asks first
- `deed_to_group`: give ownership to the group; always asks first
- `set_show_in_search`

**Features**

- `set_light`: colour, intensity, radius, falloff, and projector texture, FOV, focus and ambiance
- `set_flexi`: softness, gravity, drag, wind, tension and force
- `set_object_physics`: shape type, gravity, friction, density and bounciness
- `set_prim_material`: stone, metal, glass, wood, flesh, plastic or rubber
- `set_animated_mesh`
- `set_reflection_probe`: volume type, ambiance, near clip and what it reflects
- `copy_features`: copy these settings to another object

**Check and undo**

- `get_land_impact`: land impact and physics cost, and what drives it
- `check_build`: find problems such as high land impact, wrong permissions or stray parts
- `undo_edit`
- `redo_edit`

**Land**

- `edit_terrain`: flatten, raise, lower, smooth, roughen or revert
- `subdivide_land`: always asks first
- `join_land`: always asks first
- `set_parcel_settings`: name, build, script, entry, fly and push rules, music, media and landing point; always asks first
- `set_parcel_access`: public or group access, and allowed and banned avatars; always asks first
- `set_region_settings`: region rules, for its owner or managers; always asks first

## 7. Textures and materials

Covers the Build window's Texture tab. These work on one face, several faces or all faces, including faces of a linked part.

**Any face**

- `set_face_color`
- `set_face_alpha`: transparency, alpha mode and mask cutoff
- `set_face_effects`: glow, fullbright and hide water
- `copy_face_style`: copy one face's look to others
- `find_matching_faces`: select every face that uses the same texture or material
- `clear_face`: go back to a plain face

**Classic textures (Blinn-Phong)**

- `set_face_texture`
- `set_normal_map`: bump texture, or a built-in bumpiness
- `set_specular_map`: shine texture, colour, glossiness and environment
- `set_texture_mapping`: scale, flip, offset, rotation, repeats per metre, and default or planar mapping, separately for each map
- `align_planar_faces`: line textures up across neighbouring faces
- `sync_texture_maps`: keep the normal and shine maps lined up with the main texture

**PBR materials**

- `apply_pbr_material`: apply a material from inventory
- `remove_pbr_material`
- `edit_pbr_material`: tint, transparency, metallic, roughness, emissive tint and double-sided
- `set_pbr_textures`: base colour, normal, metallic-roughness and emissive textures
- `set_pbr_mapping`: scale, offset and rotation, for each texture or all together
- `create_pbr_material`: make a new material in inventory
- `save_face_as_material`: save a face's edited PBR look to inventory

**Media**

- `set_face_media`: show a web page or video on a face
- `remove_face_media`
- `align_media`: fit the media to the face

## 8. Uploads

- `upload_script`
- `upload_notecard`
- `upload_folder`: upload every supported file, keeping subfolders
- `upload_files_to_object`: put scripts, notecards, textures, sounds, animations and materials straight into an object
- `upload_texture`
- `upload_sound`
- `upload_animation`
- `upload_pbr_material`
- `upload_mesh`
- `get_upload_cost`

## 9. Chat, people and groups

- `read_nearby_chat`
- `send_nearby_chat`
- `read_ims`
- `send_im`
- `list_friends`: friends and who is online
- `list_nearby_avatars`
- `get_profile`
- `list_groups`
- `read_group_chat`
- `send_group_message`
- `add_friend`, `offer_teleport`, `request_teleport`
- `list_quiet_mutes`, `set_quiet_mute`: drop an avatar's IMs, calls and teleport offers without blocking them
- `get_ai_assistant`: provider, model and switches of Firestorm's own AI assistant, without its keys
- `suggest_rewrites`, `suggest_replies`, `translate_text`: use that assistant. The text goes to the user's AI provider, never into chat

## 10. Avatar and movement

- `get_position`
- `teleport`
- `teleport_home`
- `list_teleport_history`: places visited, with region, position and time
- `teleport_back`: go to the previous place, or any place in the history
- `search_teleport_history`
- `clear_teleport_history`
- `list_landmarks`
- `create_landmark`
- `walk_to`
- `stop_moving`
- `sit`
- `stand`
- `touch_object`
- `list_script_dialogs`, `answer_script_dialog`: menus and text boxes from vendors, HUDs and doors. Permission requests stay with the user
- `play_animation`
- `stop_animation`
- `set_camera`: point the view at something

**Outfits**

- `list_outfits`
- `get_current_outfit`: everything being worn, with attachment points and layers
- `replace_outfit`: take off the current outfit and wear another one
- `add_outfit`: wear another outfit on top of the current one
- `remove_outfit`: take off only the items that belong to an outfit
- `save_outfit`: save what is being worn as a new outfit, or update an existing one
- `list_makeover_presets`, `get_makeover_preset`, `save_makeover_preset`, `delete_makeover_preset`: Make Over Studio presets
- `set_makeover_role`: choose My Body or Outfit Base
- `apply_makeover_preset`, `reset_makeover`: replace the outfit, and put the earlier one back

**Clothing and items**

- `add_items`: wear items and keep everything already on
- `wear_items`: wear items, replacing whatever is in the same place
- `remove_items`: take off chosen items
- `set_clothing_order`: move a clothing layer above or below another

**Attachments and HUDs**

- `list_attachment_points`: body and HUD points, and what is on each
- `attach_item`: attach to a chosen body point, adding to or replacing what is there
- `attach_to_hud`: attach to a chosen HUD position, such as top left, centre or bottom
- `attach_from_world`: wear an object that is placed in the world
- `change_attachment_point`: move an attachment to another point
- `set_attachment_position`: position, rotation and size on the body or HUD, including linked parts
- `align_hud`: place HUDs neatly at a screen edge or corner, without overlap
- `reset_attachment_position`: bring a lost or off-screen attachment back
- `copy_attachment_position`: match one attachment's placement to another
- `detach_item`: take it off and return it to inventory
- `drop_attachment`: drop it on the ground, where allowed
- `touch_hud`: click a HUD button
- `get_attachment_usage`: scripts, memory and complexity of each attachment

## 11. Money, giving and permanent deletion

Firestorm always asks the user before running any of these except `get_balance`.

- `get_balance`
- `pay_avatar`
- `pay_object`
- `buy_object`: buy an object that is set for sale
- `give_item`: send an inventory item to someone
- `give_folder`: send an inventory folder to someone
- `delete_permanently`: delete without going through Trash
- `empty_trash`
- `buy_land`
- `abandon_land`

## 12. UUIDs and lookup

- `get_object_uuids`: UUIDs of an object, all its linked parts, its owner, creator and group
- `get_content_uuids`: UUIDs of the items inside an object
- `get_inventory_uuids`: UUIDs of items and folders
- `get_location_uuids`: UUIDs of the current region and parcel
- `copy_uuid`: put a UUID on the clipboard
- `identify_uuid`: say whether a UUID is an object, item, avatar, group or asset, if known
- `find_object_by_uuid`
- `find_item_by_uuid`: find an inventory item by its item or asset UUID
- `get_asset_uuid`: the asset behind a texture, sound, mesh or other item
- `get_face_uuids`: texture and material UUIDs on every face
- `find_asset_uses`: where an asset is used in inventory and nearby objects
- `replace_asset_uuid`: swap one texture or material for another across an object
- `find_uuids_in_scripts`: list UUIDs written in scripts and notecards
- `preview_texture`: view a texture from its UUID
- `export_uuid_report`: save item names and UUIDs as a report
- `create_uuid_notecard`: the UUID Fetch Report, as a notecard
- `find_avatar`: name to UUID, and back
- `find_group`: name to UUID, and back
- `search_places`, `search_groups`, `search_events`: Second Life's own search. For people, use `find_avatar`
- `get_event_info`
- `get_region_info`
- `get_parcel_info`: land details, including land impact used and free
- `get_land_permissions`: what you may do here, such as build, rez, run scripts, fly or push
- `get_parcel_access`: who may enter, with allowed and banned avatars
- `get_script_usage`: script count and memory for an object

## 13. Lighting and EEP environments

EEP is Second Life's system for sky, water and day cycles.

**Quick lighting, visible only to the user**

- `set_time_of_day`: sunrise, midday, sunset, midnight or an exact time
- `set_sun_and_moon`: position, size, brightness and colour
- `set_sky`: ambient light, haze, clouds, gamma and stars
- `set_water`: colour, fog, waves and reflections
- `use_shared_environment`: go back to what everyone else sees
- `save_lighting_as_eep`: keep the current look as an inventory item
- `set_graphics_for_photos`: shadows, ambient occlusion, depth of field, draw distance and quality
- `restore_graphics`: put graphics settings back afterwards

**EEP files and items**

- `create_eep_xml`: make a new EEP file from a description
- `read_eep_xml`
- `edit_eep_xml`: change chosen values, such as haze, clouds or sun angle
- `validate_eep_xml`: check for missing or out-of-range values
- `import_eep_xml`: turn a file into an inventory item
- `export_eep_xml`: save an inventory EEP as a file
- `convert_windlight_xml`: turn old Windlight presets into EEP
- `create_eep`: create one directly in inventory
- `read_eep`
- `edit_eep`
- `build_day_cycle`: place skies and water along a day's timeline
- `get_current_environment`
- `preview_eep`: show it only to the user
- `reset_preview`: return to the shared environment
- `apply_eep_to_parcel`
- `apply_eep_to_region`

## 14. Imports and exports

- `check_export`: what can be exported, and what is blocked and why
- `export_object`: save as a Firestorm backup file (`.oxp`)
- `export_object_dae`: save as Collada for Blender and similar apps
- `read_export_file`: see what a file contains before importing it
- `import_object`: rebuild an object from an `.oxp` file
- `preview_local_mesh`: free preview of a mesh file, visible only to the user
- `preview_local_texture`: free preview of an image file, visible only to the user
- `preview_local_material`: free preview of a material file, visible only to the user
- `export_texture`
- `export_script`
- `export_notecard`
- `export_folder`: save a folder's scripts, notecards, textures and EEPs
- `export_object_contents`
- `sync_folder`: keep a computer folder of scripts and notecards matched with Second Life
- `get_job_status`: progress of a long import or export
- `cancel_job`

## 15. Show me in Firestorm

These open or highlight things on the user's screen, so the user can watch and take over.

- `open_script`: open a script in Firestorm's editor, optionally at a line, from inventory or inside an object
- `open_notecard`: open a notecard window, from inventory or inside an object
- `run_script`: compile a script inside an object, start it, and show any errors
- `show_script_errors`: open the script error window
- `open_inventory`
- `show_in_inventory`: open inventory, scroll to an item or folder and highlight it
- `open_item`: open a texture, sound, animation, material, landmark or EEP in its own window
- `open_object_contents`: open the Build window on an object's Content tab
- `open_build_window`: open the Build window on a chosen tab
- `highlight_object`: mark an object in the world with a beacon
- `highlight_face`: select and outline one face
- `look_at_object`: move the camera to an object
- `open_profile`: open an avatar's or group's profile
- `open_conversation`: open a chat or IM window
- `show_on_map`
- `show_message`: show a short notice in Firestorm
- `close_window`: close a window the agent opened

## Limits and safety

- Second Life permissions always apply. Agents can't read or change no-modify items, or export content the user has no right to export.
- Objects must be loaded in the region around the avatar.
- Anything that costs L$ shows the price and asks first, within a daily limit. The user can choose an amount below which uploads, payments and purchases don't ask.
- Applying an environment to a parcel or region always asks first.
- Agents have no tool that can approve a confirmation.
- The server runs only on the user's own computer and needs an access token.
- Every agent action is logged.

## Build order

1. MCP tab, connection, permissions and confirmations
2. Categories 1 to 5, 12 and 15
3. Categories 6, 7 and 13
4. Categories 8, 9, 10 and 14
5. Category 11
