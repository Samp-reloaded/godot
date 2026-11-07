/**************************************************************************/
/*  shader_baker_export_plugin.cpp                                        */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "shader_baker_export_plugin.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/atomic_file_writer.h"
#include "core/io/content_hash.h"
#include "core/io/dir_access.h"
#include "core/io/marshalls.h"
#include "core/string/string_builder.h"
#include "core/templates/hash_set.h"
#include "core/version.h"
#include "editor/editor_node.h"
#include "scene/3d/label_3d.h"
#include "scene/3d/sprite_3d.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/rendering_shader_container.h"

// Ensure that AlphaCut is the same between the two classes so we can share the code to detect transparency.
static_assert(ENUM_MEMBERS_EQUAL(SpriteBase3D::ALPHA_CUT_DISABLED, Label3D::ALPHA_CUT_DISABLED));
static_assert(ENUM_MEMBERS_EQUAL(SpriteBase3D::ALPHA_CUT_DISCARD, Label3D::ALPHA_CUT_DISCARD));
static_assert(ENUM_MEMBERS_EQUAL(SpriteBase3D::ALPHA_CUT_OPAQUE_PREPASS, Label3D::ALPHA_CUT_OPAQUE_PREPASS));
static_assert(ENUM_MEMBERS_EQUAL(SpriteBase3D::ALPHA_CUT_HASH, Label3D::ALPHA_CUT_HASH));
static_assert(ENUM_MEMBERS_EQUAL(SpriteBase3D::ALPHA_CUT_MAX, Label3D::ALPHA_CUT_MAX));

String ShaderBakerExportPlugin::get_name() const {
	return "ShaderBaker";
}

HashingContext::HashType ShaderBakerExportPlugin::resolve_hash_algorithm(int p_option, HashingContext::HashType p_project_algorithm) {
	switch (p_option) {
		case 0:
			return p_project_algorithm == HashingContext::HASH_XXH128 ? HashingContext::HASH_XXH128 : HashingContext::HASH_SHA256;
		case 1:
			return HashingContext::HASH_SHA256;
		case 2:
			return HashingContext::HASH_XXH128;
		default:
			ERR_FAIL_V_MSG(HashingContext::HASH_SHA256, "Invalid shader baker cache hash algorithm.");
	}
}

HashingContext::HashType ShaderBakerExportPlugin::resolve_hash_algorithm(const Ref<EditorExportPreset> &p_preset) {
	ERR_FAIL_COND_V(p_preset.is_null(), HashingContext::HASH_SHA256);
	const int option = p_preset->get("shader_baker/cache_hash_algorithm");
	const int project_algorithm = p_preset->get_project_setting("rendering/shader_compiler/shader_cache/hash_algorithm");
	return resolve_hash_algorithm(option, static_cast<HashingContext::HashType>(project_algorithm));
}

uint64_t ShaderBakerExportPlugin::get_cache_configuration_hash(const String &p_renderer, const String &p_driver, HashingContext::HashType p_algorithm, uint32_t p_container_version, const String &p_platform) {
	StringBuilder to_hash;
	to_hash.append("[GodotVersionNumber]");
	to_hash.append(GODOT_VERSION_NUMBER);
	to_hash.append("[GodotVersionHash]");
	to_hash.append(GODOT_VERSION_HASH);
	to_hash.append("[Renderer]");
	to_hash.append(p_renderer);
	to_hash.append("[Driver]");
	to_hash.append(p_driver);
	to_hash.append("[Platform]");
	to_hash.append(p_platform);
	to_hash.append("[ContentHashAlgorithm]");
	to_hash.append(ContentHash::get_algorithm_name(p_algorithm));
	to_hash.append("[NativeContainerVersion]");
	to_hash.append(itos(p_container_version));
	return to_hash.as_string().hash64();
}

bool ShaderBakerExportPlugin::_is_active(const Vector<String> &p_features) const {
	// Shader baker should only work when a RendererRD driver is active, as the embedded shaders won't be found otherwise.
	return RendererSceneRenderRD::get_singleton() != nullptr && RendererRD::MaterialStorage::get_singleton() != nullptr && p_features.has("shader_baker");
}

bool ShaderBakerExportPlugin::_initialize_container_format(const Ref<EditorExportPlatform> &p_platform, const Ref<EditorExportPreset> &p_preset) {
	shader_container_driver = p_preset->get_project_setting("rendering/rendering_device/driver");
	ERR_FAIL_COND_V_MSG(shader_container_driver.is_empty(), false, "Invalid `rendering/rendering_device/driver` setting, disabling shader baking.");

	for (Ref<ShaderBakerExportPluginPlatform> platform : platforms) {
		if (platform->matches_driver(shader_container_driver)) {
			shader_container_format = platform->create_shader_container_format(p_platform, p_preset, shader_hash_algorithm);
			ERR_FAIL_NULL_V_MSG(shader_container_format, false, "Unable to create shader container format for the export platform.");
			shader_container_platform = platform;
			Ref<RenderingShaderContainer> container = shader_container_format->create_container();
			if (container.is_null()) {
				_cleanup_container_format();
				ERR_FAIL_V_MSG(false, "Unable to create a shader container for the export platform.");
			}
			shader_container_format_version = container->get_container_format_version_for_write();
			return true;
		}
	}

	return false;
}

void ShaderBakerExportPlugin::_cleanup_container_format() {
	if (shader_container_format != nullptr) {
		memdelete(shader_container_format);
		shader_container_format = nullptr;
	}
	shader_container_platform.unref();
}

bool ShaderBakerExportPlugin::_initialize_cache_directory() {
	shader_cache_legacy_export_path = get_export_base_path().path_join("shader_baker").path_join(shader_cache_platform_name).path_join(shader_container_driver);
	shader_cache_export_path = shader_cache_legacy_export_path.path_join(ContentHash::get_algorithm_name(shader_hash_algorithm)).path_join("container_" + itos(shader_container_format_version));

	if (!DirAccess::dir_exists_absolute(shader_cache_export_path)) {
		Error err = DirAccess::make_dir_recursive_absolute(shader_cache_export_path);
		ERR_FAIL_COND_V_MSG(err != OK, false, "Can't create shader cache folder for exporting.");
	}
	shader_cache_previous_export_paths.clear();
	// Customization configuration changes move the export root. Exact shader keys and
	// platform/container validation still allow compatible groups from older roots.
	const String exports_dir = get_export_base_path().get_base_dir();
	Ref<DirAccess> exports = DirAccess::open(exports_dir);
	if (exports.is_valid()) {
		exports->list_dir_begin();
		for (String entry = exports->get_next(); !entry.is_empty(); entry = exports->get_next()) {
			if (!exports->current_is_dir() || entry.begins_with(".")) {
				continue;
			}
			String previous = exports_dir.path_join(entry).path_join("shader_baker").path_join(shader_cache_platform_name).path_join(shader_container_driver);
			if (previous != shader_cache_legacy_export_path && DirAccess::dir_exists_absolute(previous)) {
				shader_cache_previous_export_paths.push_back(previous);
			}
		}
		exports->list_dir_end();
	}

	return true;
}

bool ShaderBakerExportPlugin::_begin_customize_resources(const Ref<EditorExportPlatform> &p_platform, const Vector<String> &p_features) {
	if (!_is_active(p_features)) {
		return false;
	}

	shader_hash_algorithm = resolve_hash_algorithm(get_export_preset());
	if (!_initialize_container_format(p_platform, get_export_preset())) {
		return false;
	}

	if (Engine::get_singleton()->is_generate_spirv_debug_info_enabled()) {
		WARN_PRINT("Shader baker can't generate a compatible shader when run with --generate-spirv-debug-info. Restart the editor without this argument if you want to bake shaders.");
		_cleanup_container_format();
		return false;
	}

	shader_cache_platform_name = p_platform->get_os_name();
	shader_cache_renderer_name = RendererSceneRenderRD::get_singleton()->get_name();
	tasks_processed = 0;
	tasks_total = 0;
	tasks_cancelled = false;

	customization_configuration_hash = get_cache_configuration_hash(shader_cache_renderer_name, shader_container_driver, shader_hash_algorithm, shader_container_format_version, shader_cache_platform_name);

	BitField<RenderingShaderLibrary::FeatureBits> renderer_features = {};
#ifndef XR_DISABLED
	bool xr_enabled = GLOBAL_GET("xr/shaders/enabled");
	renderer_features.set_flag(RenderingShaderLibrary::FEATURE_ADVANCED_BIT);
	if (xr_enabled) {
		renderer_features.set_flag(RenderingShaderLibrary::FEATURE_MULTIVIEW_BIT);
	}
#endif // XR_DISABLED

	int vrs_mode = GLOBAL_GET("rendering/vrs/mode");
	if (vrs_mode != 0) {
		renderer_features.set_flag(RenderingShaderLibrary::FEATURE_VRS_BIT);
	}

	// Both FP16 and FP32 variants should be included.
	renderer_features.set_flag(RenderingShaderLibrary::FEATURE_FP16_BIT);
	renderer_features.set_flag(RenderingShaderLibrary::FEATURE_FP32_BIT);

	RendererSceneRenderRD::get_singleton()->enable_features(renderer_features);

	// Included all shaders created by renderers and effects.
	ShaderRD::shaders_embedded_set_lock();
	const ShaderRD::ShaderVersionPairSet &pair_set = ShaderRD::shaders_embedded_set_get();
	for (Pair<ShaderRD *, RID> pair : pair_set) {
		_customize_shader_version(pair.first, pair.second);
	}

	ShaderRD::shaders_embedded_set_unlock();

	// Include all shaders created by embedded materials.
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	material_storage->shader_embedded_set_lock();
	const HashSet<RID> &rid_set = material_storage->shader_embedded_set_get();
	for (RID rid : rid_set) {
		RendererRD::MaterialStorage::ShaderData *shader_data = material_storage->shader_get_data(rid);
		if (shader_data != nullptr) {
			Pair<ShaderRD *, RID> shader_version_pair = shader_data->get_native_shader_and_version();
			if (shader_version_pair.first != nullptr) {
				_customize_shader_version(shader_version_pair.first, shader_version_pair.second);
			}
		}
	}

	material_storage->shader_embedded_set_unlock();

	return true;
}

bool ShaderBakerExportPlugin::_begin_customize_scenes(const Ref<EditorExportPlatform> &p_platform, const Vector<String> &p_features) {
	if (!_is_active(p_features)) {
		return false;
	}

	if (shader_container_format == nullptr) {
		// Resource customization failed to initialize.
		return false;
	}

	return true;
}

bool ShaderBakerExportPlugin::_decode_cached_group(const PackedByteArray &p_bytes, const ShaderGroupItem &p_group, WorkResult &r_result) const {
	// The outer GDSC format is shared with ShaderRD; native container formats remain driver-specific.
	if (p_bytes.size() < 12 || memcmp(p_bytes.ptr(), "GDSC", 4) != 0 || decode_uint32(p_bytes.ptr() + 4) != 4 || decode_uint32(p_bytes.ptr() + 8) != p_group.variants.size()) {
		return false;
	}
	HashSet<int> required_variants;
	for (const WorkItem &item : p_group.work_items) {
		required_variants.insert(item.variant);
	}
	int64_t offset = 12;
	for (int variant : p_group.variants) {
		if (offset > p_bytes.size() - 4) {
			return false;
		}
		uint32_t size = decode_uint32(p_bytes.ptr() + offset);
		offset += 4;
		if (size > uint64_t(p_bytes.size() - offset)) {
			return false;
		}
		if (size == 0) {
			if (required_variants.has(variant)) {
				return false;
			}
			continue;
		}
		PackedByteArray native_bytes;
		native_bytes.resize(size);
		memcpy(native_bytes.ptrw(), p_bytes.ptr() + offset, size);
		offset += size;
		Ref<RenderingShaderContainer> container = shader_container_format->create_container();
		if (container.is_null() || !container->from_bytes(native_bytes) || container->shaders.is_empty() || !shader_container_platform->is_compatible_container(shader_container_format, container) || container->rehash_content(shader_hash_algorithm) != OK) {
			return false;
		}
		r_result.variant_data.write[variant] = container->to_bytes();
		if (r_result.variant_data[variant].is_empty()) {
			return false;
		}
	}
	return offset == p_bytes.size();
}

bool ShaderBakerExportPlugin::_load_cached_group(const ShaderGroupItem &p_group) {
	Vector<String> candidates;
	candidates.push_back(shader_cache_export_path.path_join(p_group.cache_path));
	const String &user_dir = ShaderRD::get_shader_cache_user_dir();
	const String &res_dir = ShaderRD::get_shader_cache_res_dir();
	if (!user_dir.is_empty()) {
		candidates.push_back(user_dir.path_join(p_group.cache_path));
	}
	if (!res_dir.is_empty()) {
		candidates.push_back(res_dir.path_join(p_group.cache_path));
	}
	for (const String &previous : shader_cache_previous_export_paths) {
		candidates.push_back(previous.path_join(ContentHash::get_algorithm_name(shader_hash_algorithm)).path_join("container_" + itos(shader_container_format_version)).path_join(p_group.cache_path));
	}
	bool legacy_appended = false;
	for (int i = 0;; i++) {
		if (i == candidates.size() && !legacy_appended) {
			// Reconstruct the exact nested SHA256 key only after every selected-cache miss.
			const String legacy_path = shader_hash_algorithm == HashingContext::HASH_SHA256 ? p_group.cache_path : p_group.key_snapshot.get_relative_path(HashingContext::HASH_SHA256);
			if (!legacy_path.is_empty()) {
				candidates.push_back(shader_cache_legacy_export_path.path_join(legacy_path));
				if (!user_dir.is_empty() && legacy_path != p_group.cache_path) {
					candidates.push_back(user_dir.path_join(legacy_path));
				}
				if (!res_dir.is_empty() && legacy_path != p_group.cache_path) {
					candidates.push_back(res_dir.path_join(legacy_path));
				}
				for (const String &previous : shader_cache_previous_export_paths) {
					candidates.push_back(previous.path_join(legacy_path));
				}
			}
			legacy_appended = true;
		}
		if (i == candidates.size()) {
			break;
		}
		const String &path = candidates[i];
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::READ);
		if (file.is_null()) {
			continue;
		}
		PackedByteArray bytes = file->get_buffer(file->get_length());
		if (uint64_t(bytes.size()) != file->get_length()) {
			continue;
		}
		WorkResult result;
		{
			MutexLock lock(shader_work_results_mutex);
			result.variant_data.resize(shader_work_results[p_group.cache_path].variant_data.size());
		}
		if (!_decode_cached_group(bytes, p_group, result)) {
			continue;
		}
		{
			MutexLock lock(shader_work_results_mutex);
			shader_work_results[p_group.cache_path] = result;
		}
		return true;
	}
	return false;
}

void ShaderBakerExportPlugin::_end_customize_resources() {
	if (!_initialize_cache_directory()) {
		shader_paths_processed.clear();
		shader_work_results.clear();
		shader_group_items.clear();
		_cleanup_container_format();
		return;
	}

	// The export cache root is assigned after _begin_customize_resources(). Defer work until
	// now so a valid persisted group can be reused before any compiler work is submitted.
	for (const ShaderGroupItem &group : shader_group_items) {
		tasks_total += group.work_items.size();
	}
	EditorProgress editor_progress("baking_shaders", TTR("Baking shaders"), MAX(1u, tasks_total));
	for (ShaderGroupItem &group : shader_group_items) {
		if (_load_cached_group(group)) {
			MutexLock lock(tasks_mutex);
			tasks_processed += group.work_items.size();
		} else {
			for (const WorkItem &item : group.work_items) {
				WorkerThreadPool::TaskID task_id = WorkerThreadPool::get_singleton()->add_template_task(this, &ShaderBakerExportPlugin::_process_work_item, item);
				group.variant_tasks.push_back(task_id);
			}
		}
		uint32_t completed;
		{
			MutexLock lock(tasks_mutex);
			completed = tasks_processed;
		}
		if (editor_progress.step(TTR("Checking shader cache..."), completed)) {
			tasks_cancelled = true;
			break;
		}
	}

	// Run a progress bar that waits for all shader baking tasks to finish.
	bool progress_active = !tasks_cancelled;
	while (progress_active) {
		uint32_t tasks_for_progress = 0;
		{
			MutexLock lock(tasks_mutex);
			if (tasks_processed >= tasks_total) {
				progress_active = false;
			} else {
				tasks_condition.wait(lock);
				tasks_for_progress = tasks_processed;
			}
		}

		if (progress_active && editor_progress.step("Baking...", tasks_for_progress)) {
			// User skipped the shader baker, we just don't pack the shaders in the project.
			tasks_cancelled = true;
			progress_active = false;
		}
	}

	String shader_cache_user_dir = ShaderRD::get_shader_cache_user_dir();
	for (const ShaderGroupItem &group_item : shader_group_items) {
		// Wait for all shader compilation tasks of the group to be finished.
		for (WorkerThreadPool::TaskID task_id : group_item.variant_tasks) {
			WorkerThreadPool::get_singleton()->wait_for_task_completion(task_id);
		}

		if (!tasks_cancelled) {
			WorkResult work_result;
			{
				MutexLock lock(shader_work_results_mutex);
				work_result = shader_work_results[group_item.cache_path];
			}
			if (work_result.failed) {
				shader_paths_processed.erase(group_item.cache_path);
				continue;
			}

			PackedByteArray cache_file_bytes = ShaderRD::save_shader_cache_bytes(group_item.variants, work_result.variant_data);
			add_file(shader_cache_user_dir.path_join(group_item.cache_path), cache_file_bytes, false);

			String cache_file_path = shader_cache_export_path.path_join(group_item.cache_path);
			if (!DirAccess::exists(cache_file_path)) {
				DirAccess::make_dir_recursive_absolute(cache_file_path.get_base_dir());
			}

			if (AtomicFileWriter::write(cache_file_path, cache_file_bytes) != OK) {
				WARN_PRINT(vformat("Unable to save baked shader cache '%s'.", cache_file_path));
			}
		}
	}

	if (!tasks_cancelled) {
		String file_cache_path = shader_cache_export_path.path_join("file_cache");
		Ref<FileAccess> cache_list_access = FileAccess::open(file_cache_path, FileAccess::READ);
		RBSet<String> cache_paths(shader_paths_processed);
		if (cache_list_access.is_valid()) {
			String cache_list_line;
			while (cache_list_line = cache_list_access->get_line(), !cache_list_line.is_empty()) {
				if (cache_list_line.is_absolute_path() || cache_list_line.simplify_path() != cache_list_line || cache_list_line.begins_with("..")) {
					continue;
				}
				// Only add if it wasn't already added.
				if (!shader_paths_processed.has(cache_list_line)) {
					PackedByteArray cache_file_bytes = FileAccess::get_file_as_bytes(shader_cache_export_path.path_join(cache_list_line));
					if (!cache_file_bytes.is_empty()) {
						add_file(shader_cache_user_dir.path_join(cache_list_line), cache_file_bytes, false);
						cache_paths.insert(cache_list_line);
					}
				}
			}
			cache_list_access->close();
		}
		StringBuilder cache_list;
		for (const String &shader_path : cache_paths) {
			cache_list.append(shader_path);
			cache_list.append("\n");
		}
		if (AtomicFileWriter::write(file_cache_path, cache_list.as_string().to_utf8_buffer()) != OK) {
			WARN_PRINT(vformat("Unable to save baked shader cache list '%s'.", file_cache_path));
		}
	}

	shader_paths_processed.clear();
	shader_work_results.clear();
	shader_group_items.clear();
	shader_cache_previous_export_paths.clear();

	_cleanup_container_format();
}

Ref<Resource> ShaderBakerExportPlugin::_customize_resource(const Ref<Resource> &p_resource, const String &p_path) {
	RendererRD::MaterialStorage *singleton = RendererRD::MaterialStorage::get_singleton();
	DEV_ASSERT(singleton != nullptr);

	Ref<Material> material = p_resource;
	if (material.is_valid()) {
		RID material_rid = material->get_rid();
		if (material_rid.is_valid()) {
			RendererRD::MaterialStorage::ShaderData *shader_data = singleton->material_get_shader_data(material_rid);
			if (shader_data != nullptr) {
				Pair<ShaderRD *, RID> shader_version_pair = shader_data->get_native_shader_and_version();
				if (shader_version_pair.first != nullptr) {
					_customize_shader_version(shader_version_pair.first, shader_version_pair.second);
				}
			}
		}
	}

	return Ref<Resource>();
}

Node *ShaderBakerExportPlugin::_customize_scene(Node *p_root, const String &p_path) {
	LocalVector<Node *> nodes_to_visit;
	nodes_to_visit.push_back(p_root);
	while (!nodes_to_visit.is_empty()) {
		// Visit all nodes recursively in the scene to find the Label3Ds and Sprite3Ds.
		Node *node = nodes_to_visit[nodes_to_visit.size() - 1];
		nodes_to_visit.remove_at(nodes_to_visit.size() - 1);

		Label3D *label_3d = Object::cast_to<Label3D>(node);
		Sprite3D *sprite_3d = Object::cast_to<Sprite3D>(node);
		if (label_3d != nullptr || sprite_3d != nullptr) {
			// Create materials for Label3D and Sprite3D, which are normally generated at runtime on demand.
			HashMap<StringName, Variant> properties;

			// These must match the defaults set by Sprite3D/Label3D.
			properties["transparent"] = true; // Label3D doesn't have this property, but it is always true anyway.
			properties["shaded"] = false;
			properties["double_sided"] = true;
			properties["no_depth_test"] = false;
			properties["fixed_size"] = false;
			properties["billboard"] = StandardMaterial3D::BILLBOARD_DISABLED;
			properties["texture_filter"] = StandardMaterial3D::TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
			properties["alpha_antialiasing_mode"] = StandardMaterial3D::ALPHA_ANTIALIASING_OFF;
			properties["alpha_cut"] = SpriteBase3D::ALPHA_CUT_DISABLED;

			List<PropertyInfo> property_list;
			node->get_property_list(&property_list);
			for (const PropertyInfo &info : property_list) {
				bool valid = false;
				Variant property = node->get(info.name, &valid);
				if (valid) {
					properties[info.name] = property;
				}
			}

			// This must follow the logic in Sprite3D::draw_texture_rect().
			BaseMaterial3D::Transparency mat_transparency = BaseMaterial3D::Transparency::TRANSPARENCY_DISABLED;
			if (properties["transparent"]) {
				SpriteBase3D::AlphaCutMode acm = SpriteBase3D::AlphaCutMode(int(properties["alpha_cut"]));
				if (acm == SpriteBase3D::ALPHA_CUT_DISCARD) {
					mat_transparency = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA_SCISSOR;
				} else if (acm == SpriteBase3D::ALPHA_CUT_OPAQUE_PREPASS) {
					mat_transparency = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA_DEPTH_PRE_PASS;
				} else if (acm == SpriteBase3D::ALPHA_CUT_HASH) {
					mat_transparency = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA_HASH;
				} else {
					mat_transparency = BaseMaterial3D::Transparency::TRANSPARENCY_ALPHA;
				}
			}

			StandardMaterial3D::BillboardMode billboard_mode = StandardMaterial3D::BillboardMode(int(properties["billboard"]));
			Ref<Material> sprite_3d_material = StandardMaterial3D::get_material_for_2d(bool(properties["shaded"]), mat_transparency, bool(properties["double_sided"]), billboard_mode == StandardMaterial3D::BILLBOARD_ENABLED, billboard_mode == StandardMaterial3D::BILLBOARD_FIXED_Y, false, bool(properties["no_depth_test"]), bool(properties["fixed_size"]), BaseMaterial3D::TextureFilter(int(properties["texture_filter"])), BaseMaterial3D::AlphaAntiAliasing(int(properties["alpha_antialiasing_mode"])));
			_customize_resource(sprite_3d_material, String());

			if (label_3d != nullptr) {
				// Generate variants with and without MSDF support since we don't have access to the font here.
				Ref<Material> label_3d_material = StandardMaterial3D::get_material_for_2d(bool(properties["shaded"]), mat_transparency, bool(properties["double_sided"]), billboard_mode == StandardMaterial3D::BILLBOARD_ENABLED, billboard_mode == StandardMaterial3D::BILLBOARD_FIXED_Y, true, bool(properties["no_depth_test"]), bool(properties["fixed_size"]), BaseMaterial3D::TextureFilter(int(properties["texture_filter"])), BaseMaterial3D::AlphaAntiAliasing(int(properties["alpha_antialiasing_mode"])));
				_customize_resource(label_3d_material, String());
			}
		}

		// Visit children.
		int child_count = node->get_child_count();
		for (int i = 0; i < child_count; i++) {
			nodes_to_visit.push_back(node->get_child(i));
		}
	}

	return nullptr;
}

uint64_t ShaderBakerExportPlugin::_get_customization_configuration_hash() const {
	return customization_configuration_hash;
}

void ShaderBakerExportPlugin::_customize_shader_version(ShaderRD *p_shader, RID p_version) {
	const int64_t variant_count = p_shader->get_variant_count();
	const int64_t group_count = p_shader->get_group_count();
	LocalVector<ShaderGroupItem> group_items;
	group_items.resize(group_count);

	RBSet<uint32_t> groups_to_compile;
	for (int64_t i = 0; i < group_count; i++) {
		if (!p_shader->is_group_enabled(i)) {
			continue;
		}

		String cache_path = p_shader->version_get_cache_file_relative_path(p_version, i, shader_container_driver, shader_hash_algorithm);
		if (shader_paths_processed.has(cache_path)) {
			continue;
		}

		shader_paths_processed.insert(cache_path);
		groups_to_compile.insert(i);

		group_items[i].cache_path = cache_path;
		group_items[i].key_snapshot = p_shader->version_get_cache_key_snapshot(p_version, i, shader_container_driver);
		group_items[i].variants = p_shader->get_group_to_variants(i);

		{
			MutexLock lock(shader_work_results_mutex);
			shader_work_results[cache_path].variant_data.resize(variant_count);
		}
	}

	for (int64_t i = 0; i < variant_count; i++) {
		int group = p_shader->get_variant_to_group(i);
		if (!p_shader->is_variant_enabled(i) || !groups_to_compile.has(group)) {
			continue;
		}

		WorkItem work_item;
		work_item.cache_path = group_items[group].cache_path;
		work_item.shader_name = p_shader->get_name();
		work_item.stage_sources = p_shader->version_build_variant_stage_sources(p_version, i);
		work_item.dynamic_buffers = p_shader->get_dynamic_buffers();
		work_item.variant = i;
		work_item.hash_algorithm = shader_hash_algorithm;

		group_items[group].work_items.push_back(work_item);
	}

	for (uint32_t i : groups_to_compile) {
		shader_group_items.push_back(group_items[i]);
	}
}

void ShaderBakerExportPlugin::_process_work_item(WorkItem p_work_item) {
	bool failed = false;
	if (!tasks_cancelled) {
		// Only process the item if the tasks haven't been cancelled by the user yet.
		Vector<RD::ShaderStageSPIRVData> spirv_data = ShaderRD::compile_stages(p_work_item.stage_sources, p_work_item.dynamic_buffers);
		if (unlikely(spirv_data.is_empty())) {
			ERR_PRINT("Unable to retrieve SPIR-V data for shader.");
			failed = true;
		} else {
			Ref<RenderingShaderContainer> shader_container = shader_container_format->create_container();

			// Compile shader binary from SPIR-V.
			bool code_compiled = shader_container->set_code_from_spirv(p_work_item.shader_name, spirv_data);
			if (unlikely(!code_compiled || shader_container->rehash_content(p_work_item.hash_algorithm) != OK)) {
				ERR_PRINT("Failed to compile code to native for SPIR-V.");
				failed = true;
			} else {
				PackedByteArray shader_bytes = shader_container->to_bytes();
				failed = shader_bytes.is_empty();
				{
					MutexLock lock(shader_work_results_mutex);
					shader_work_results[p_work_item.cache_path].variant_data.ptrw()[p_work_item.variant] = shader_bytes;
				}
			}
		}
	}
	if (failed) {
		MutexLock lock(shader_work_results_mutex);
		shader_work_results[p_work_item.cache_path].failed = true;
	}

	{
		MutexLock lock(tasks_mutex);
		tasks_processed++;
	}

	tasks_condition.notify_one();
}

ShaderBakerExportPlugin::ShaderBakerExportPlugin() {
	// Do nothing.
}

ShaderBakerExportPlugin::~ShaderBakerExportPlugin() {
	// Do nothing.
}

void ShaderBakerExportPlugin::add_platform(Ref<ShaderBakerExportPluginPlatform> p_platform) {
	platforms.push_back(p_platform);
}

void ShaderBakerExportPlugin::remove_platform(Ref<ShaderBakerExportPluginPlatform> p_platform) {
	platforms.erase(p_platform);
}
