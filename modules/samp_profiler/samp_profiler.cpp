/**************************************************************************/
/*  samp_profiler.cpp                                                    */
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

#include "samp_profiler.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/image.h"
#include "core/io/missing_resource.h"
#include "core/io/resource_format_binary.h"
#include "core/math/plane.h"
#include "core/object/class_db.h"
#include "core/os/thread.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/profiling/perfetto_capture.h"
#include "core/profiling/profiling.h"
#include "core/templates/hash_set.h"
#include "scene/main/node.h"
#include "scene/resources/packed_scene.h"
#include "servers/rendering/rendering_server.h"

#ifndef _3D_DISABLED
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/node_3d.h"
#include "scene/resources/3d/skin.h"
#endif

#include <cmath>
#include <new>
#include <string>

#ifdef WINDOWS_ENABLED
#include <windows.h>
#endif

namespace {

constexpr uint32_t MAX_ZONE_DEPTH = 256;
std::atomic<uint64_t> next_zone_token{ 1 };
#ifndef GODOT_USE_PERFETTO
std::atomic<uint64_t> next_operation_token{ 1 };
#endif

struct ZoneEntry {
	uint64_t token = 0;
#ifdef GODOT_USE_TRACY
	alignas(tracy::ScopedZone) unsigned char tracy_zone[sizeof(tracy::ScopedZone)];
#endif
#ifdef GODOT_USE_PERFETTO
	uint64_t generation = 0;
	uint64_t marker_id = 0;
	bool context_annotated = false;
	uint64_t prior_execution_marker = 0;
#endif
};

struct ZoneStack {
	uint32_t depth = 0;
	std::array<ZoneEntry, MAX_ZONE_DEPTH> entries;
};

thread_local ZoneStack zone_stack;

const char *backend_name() {
#ifdef GODOT_USE_TRACY
	return "tracy";
#elif defined(GODOT_USE_PERFETTO)
	return "perfetto";
#elif defined(GODOT_USE_INSTRUMENTS)
	return "instruments";
#else
	return "none";
#endif
}

bool events_supported() {
#if defined(GODOT_USE_TRACY) || defined(GODOT_USE_PERFETTO)
	return true;
#else
	return false;
#endif
}

bool events_active() {
#ifdef GODOT_USE_TRACY
#ifdef TRACY_ON_DEMAND
	return tracy::GetProfiler().IsConnected();
#else
	return true;
#endif
#elif defined(GODOT_USE_PERFETTO)
	return TRACE_EVENT_CATEGORY_ENABLED("samp");
#else
	return false;
#endif
}

} // namespace

struct SampProfiler::Marker {
	std::string name;
	std::string source_file;
	uint32_t line = 0;
#ifdef GODOT_USE_TRACY
	const tracy::SourceLocationData *source_location = nullptr;
#endif
};

SampProfiler::SampProfiler() = default;

SampProfiler::~SampProfiler() {
	// Close outstanding scopes on the unloading thread while the backend is
	// alive. Other threads must dispose their scopes before they terminate.
	while (zone_stack.depth) {
		end_zone(int64_t(zone_stack.entries[zone_stack.depth - 1].token));
	}
#ifdef GODOT_USE_PERFETTO
	clear_execution_context();
#endif
}

void SampProfiler::_bind_methods() {
	ClassDB::bind_method(D_METHOD("get_capabilities"), &SampProfiler::get_capabilities);
	ClassDB::bind_method(D_METHOD("prepare_detached_texture_serialization"), &SampProfiler::prepare_detached_texture_serialization);
	ClassDB::bind_method(D_METHOD("serialize_binary_resource", "resource", "path", "maximum_bytes"), &SampProfiler::serialize_binary_resource);
	ClassDB::bind_method(D_METHOD("serialize_binary_canonical_topology", "root", "path", "maximum_bytes"), &SampProfiler::serialize_binary_canonical_topology);
	ClassDB::bind_method(D_METHOD("serialize_binary_canonical_topology_with_readback", "root", "path", "maximum_bytes"), &SampProfiler::serialize_binary_canonical_topology_with_readback);
	ClassDB::bind_method(D_METHOD("serialize_binary_canonical_topology_descriptor", "parents", "names", "kinds", "transforms", "visible", "metadata", "path", "maximum_bytes"), &SampProfiler::serialize_binary_canonical_topology_descriptor);
	ClassDB::bind_method(D_METHOD("describe_binary_canonical_topology", "scene"), &SampProfiler::describe_binary_canonical_topology);
	ClassDB::bind_method(D_METHOD("serialize_binary_texture_leaf", "pixels", "width", "height", "mipmaps", "format", "resource_name", "metadata", "maximum_bytes"), &SampProfiler::serialize_binary_texture_leaf);
	ClassDB::bind_method(D_METHOD("serialize_binary_texture_dictionary", "path", "names", "masks", "texture_rows", "mip_rows", "member_paths", "maximum_bytes"), &SampProfiler::serialize_binary_texture_dictionary);
	ClassDB::bind_method(D_METHOD("write_binary_texture_pack", "staging_path", "payload", "members", "use_xxh128"), &SampProfiler::write_binary_texture_pack);
	ClassDB::bind_method(D_METHOD("write_binary_texture_pack_members", "staging_path", "members", "use_xxh128"), &SampProfiler::write_binary_texture_pack_members);
	ClassDB::bind_method(D_METHOD("generate_indexed_normals", "positions", "clockwise_indices"), &SampProfiler::generate_indexed_normals);
	ClassDB::bind_method(D_METHOD("serialize_binary_static_mesh", "surfaces", "path", "maximum_bytes"), &SampProfiler::serialize_binary_static_mesh);
	ClassDB::bind_method(D_METHOD("serialize_binary_static_model", "meshes", "manifest", "path", "maximum_bytes"), &SampProfiler::serialize_binary_static_model);
	ClassDB::bind_method(D_METHOD("serialize_binary_model", "meshes", "manifest", "path", "maximum_bytes"), &SampProfiler::serialize_binary_model);
	ClassDB::bind_method(D_METHOD("capture_binary_model_save_view", "graph"), &SampProfiler::capture_binary_model_save_view);
	ClassDB::bind_method(D_METHOD("serialize_binary_model_save_view", "view", "path", "maximum_bytes"), &SampProfiler::serialize_binary_model_save_view);
#if !defined(NAVIGATION_3D_DISABLED) && !defined(PHYSICS_3D_DISABLED)
	ClassDB::bind_method(D_METHOD("capture_static_navigation_geometry", "target", "source_group", "collision_mask"), &SampProfiler::capture_static_navigation_geometry);
	ClassDB::bind_method(D_METHOD("fill_static_navigation_geometry", "capture", "geometry"), &SampProfiler::fill_static_navigation_geometry);
#endif
	ClassDB::bind_method(D_METHOD("register_marker", "name", "source_file", "line"), &SampProfiler::register_marker, DEFVAL(""), DEFVAL(0));
	ClassDB::bind_method(D_METHOD("begin_zone", "marker_id"), &SampProfiler::begin_zone);
	ClassDB::bind_method(D_METHOD("end_zone", "token"), &SampProfiler::end_zone);
	ClassDB::bind_method(D_METHOD("annotate_zone", "token", "context"), &SampProfiler::annotate_zone);
	ClassDB::bind_method(D_METHOD("mark_frame", "marker_id"), &SampProfiler::mark_frame);
	ClassDB::bind_method(D_METHOD("mark_operation", "marker_id", "operation_id", "phase"), &SampProfiler::mark_operation);
	ClassDB::bind_method(D_METHOD("record_counter", "marker_id", "value"), &SampProfiler::record_counter);
	ClassDB::bind_method(D_METHOD("next_operation_id"), &SampProfiler::next_operation_id);
	ClassDB::bind_method(D_METHOD("capture_clock_correlation"), &SampProfiler::capture_clock_correlation);
	ClassDB::bind_method(D_METHOD("start_capture", "output_path", "duration_seconds", "buffer_mib", "max_file_mib", "status_path"), &SampProfiler::start_capture, DEFVAL(30), DEFVAL(256), DEFVAL(512), DEFVAL(""));
	ClassDB::bind_method(D_METHOD("stop_capture"), &SampProfiler::stop_capture);
	ClassDB::bind_method(D_METHOD("get_status"), &SampProfiler::get_status);
	ClassDB::bind_method(D_METHOD("get_frame_sample"), &SampProfiler::get_frame_sample);
	ClassDB::bind_method(D_METHOD("configure_execution_categories", "categories"), &SampProfiler::configure_execution_categories);
	ClassDB::bind_method(D_METHOD("configure_capture_base_categories", "categories"), &SampProfiler::configure_capture_base_categories);
	ClassDB::bind_method(D_METHOD("configure_execution_detail", "limit", "managed", "nodes", "queries", "jobs", "io"), &SampProfiler::configure_execution_detail, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("set_execution_context", "stage_id", "source_id", "task_id", "operation_id"), &SampProfiler::set_execution_context);
	ClassDB::bind_method(D_METHOD("clear_execution_context"), &SampProfiler::clear_execution_context);
}

bool SampProfiler::prepare_detached_texture_serialization() const {
	if (!Thread::is_main_thread() || Engine::get_singleton()->is_editor_hint()) {
		return false;
	}

	// The worker saver receives only an isolated MissingResource view and its Image.
	// Populate their native defaults before workers start so they never instantiate
	// a class or run its default getters during an image save.
	bool view_ready = false;
	bool image_ready = false;
	ClassDB::class_get_default_property_value(SNAME("MissingResource"), SNAME("resource_name"), &view_ready);
	ClassDB::class_get_default_property_value(SNAME("Image"), SNAME("data"), &image_ready);
	return view_ready && image_ready;
}

Dictionary SampProfiler::serialize_binary_resource(const Ref<Resource> &p_resource, const String &p_path, int64_t p_maximum_bytes) const {
	if (p_resource.is_null() || p_path.get_extension() != "res") {
		Dictionary result;
		result["error"] = ERR_INVALID_PARAMETER;
		return result;
	}
	ResourceFormatSaverBinaryInstance saver;
	return saver.save_to_buffer(p_path, p_resource, p_maximum_bytes);
}

#ifndef _3D_DISABLED
namespace {

bool canonical_node_index(const String &p_text) {
	if (p_text.is_empty() || p_text.length() > 10 || (p_text.length() > 1 && p_text[0] == '0')) {
		return false;
	}
	for (int i = 0; i < p_text.length(); i++) {
		if (p_text[i] < '0' || p_text[i] > '9') {
			return false;
		}
	}
	return true;
}

bool canonical_atomic_name(const String &p_name) {
	const int delimiter = p_name.find("_Atomic_", 6);
	return p_name.begins_with("Clump_") && delimiter >= 0
			&& canonical_node_index(p_name.substr(6, delimiter - 6))
			&& canonical_node_index(p_name.substr(delimiter + 8));
}

bool is_canonical_scene_node(Node *p_node, Node *p_owner, const StringName &p_type) {
	return p_node->get_class_name() == p_type && p_node->get_owner() == p_owner
			&& !p_node->is_inside_tree() && p_node->get_scene_file_path().is_empty()
			&& p_node->get_scene_inherited_state().is_null() && p_node->get_script().get_type() == Variant::NIL
			&& p_node->get_child_count(true) == p_node->get_child_count();
}

} // namespace
#endif

Dictionary SampProfiler::_serialize_binary_canonical_topology(Node *p_root, const String &p_path, int64_t p_maximum_bytes, bool p_readback) const {
	Dictionary rejected;
	rejected["error"] = ERR_UNAVAILABLE;
#ifdef _3D_DISABLED
	return rejected;
#else
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_canonical_topology");
	if (Engine::get_singleton()->is_editor_hint()) {
		return rejected;
	}
	rejected["error"] = ERR_INVALID_PARAMETER;
	if (!p_root || p_root->get_parent() || p_root->get_name() != SNAME("CanonicalVisualChunk")
			|| !is_canonical_scene_node(p_root, nullptr, SNAME("Node3D"))
			|| p_path.length() > 4096 || p_path.get_extension() != "scn" || p_maximum_bytes <= 0) {
		return rejected;
	}
	const Node3D *root = Object::cast_to<Node3D>(p_root);
	if (root->get_transform() != Transform3D{} || !root->is_visible()) {
		return rejected;
	}

	constexpr int maximum_nodes = 256;
	constexpr int64_t maximum_buffer = 2 * 1024 * 1024;
	Ref<PackedScene> scene;
	scene.instantiate();
	const Ref<SceneState> state = scene->get_state();
	{
		GodotProfileExecutionZone("godot_resources", "BinaryResource::canonical_scene_state");
		// Only the canonical off-tree producer uses this path. The managed writer
		// verifies the ordinary loaded scene against the source graph before publication.
		const int node_type = state->add_name(SNAME("Node3D"));
		const int mesh_type = state->add_name(SNAME("MeshInstance3D"));
		const int transform_name = state->add_name(SNAME("transform"));
		const int visible_name = state->add_name(SNAME("visible"));
		const int hidden = state->add_value(false);
		const int root_row = state->add_node(-1, -1, node_type, state->add_name(p_root->get_name()), -1, -1, 1);
		for (const char *key : { "samp_static_region_key", "samp_static_region_graph", "samp_static_region_index" }) {
			const StringName metadata_key(key);
			if (!p_root->has_meta(metadata_key)) {
				return rejected;
			}
			const Variant metadata = p_root->get_meta(metadata_key);
			if (metadata.get_type() != Variant::STRING || String(metadata).is_empty() || String(metadata).length() > 128) {
				return rejected;
			}
			const int property = state->add_name("metadata/" + String(metadata_key));
			state->add_node_property(root_row, property, state->add_value(metadata));
		}

		for (int placement_index = 0; placement_index < p_root->get_child_count(); placement_index++) {
			Node *placement = p_root->get_child(placement_index);
			const String name = placement->get_name();
			if (!name.begins_with("Placement_") || !canonical_node_index(name.substr(10))
					|| !is_canonical_scene_node(placement, p_root, SNAME("Node3D")) || state->get_node_count() >= maximum_nodes) {
				return rejected;
			}
			const Node3D *spatial = Object::cast_to<Node3D>(placement);
			if (spatial->get_transform() != Transform3D{} || !spatial->is_visible()) {
				return rejected;
			}
			const int placement_row = state->add_node(root_row, root_row, node_type,
					state->add_name(placement->get_name()), -1, -1, state->get_node_count() + 1);
			for (int atomic_index = 0; atomic_index < placement->get_child_count(); atomic_index++) {
				Node *atomic = placement->get_child(atomic_index);
				if (!canonical_atomic_name(atomic->get_name()) || atomic->get_child_count(true) != 0
						|| !is_canonical_scene_node(atomic, p_root, SNAME("MeshInstance3D")) || state->get_node_count() >= maximum_nodes) {
					return rejected;
				}
				const MeshInstance3D *mesh = Object::cast_to<MeshInstance3D>(atomic);
				const Transform3D transform = mesh->get_transform();
				if (!transform.is_finite() || mesh->get_mesh().is_valid() || mesh->get_skin().is_valid()
						|| mesh->get_material_override().is_valid() || mesh->get_material_overlay().is_valid()) {
					return rejected;
				}
				const int atomic_row = state->add_node(placement_row, root_row, mesh_type,
						state->add_name(atomic->get_name()), -1, -1, state->get_node_count() + 1);
				if (transform != Transform3D{}) {
					state->add_node_property(atomic_row, transform_name, state->add_value(transform));
				}
				if (!mesh->is_visible()) {
					state->add_node_property(atomic_row, visible_name, hidden);
				}
			}
		}
	}
	ResourceFormatSaverBinaryInstance saver;
	Dictionary encoded = saver.save_to_buffer(p_path, scene, MIN(p_maximum_bytes, maximum_buffer), true);
	if (int64_t(encoded["error"]) == OK) {
		encoded["node_count"] = state->get_node_count();
		if (p_readback) {
			const Ref<PackedScene> restored = ResourceFormatLoaderBinary::load_detached_scene_from_buffer(encoded["bytes"], p_path);
			encoded["restored_scene"] = restored;
			encoded["verified_scene_state"] = restored.is_valid() && state->matches_canonical_topology_state(*restored->get_state().ptr());
		}
	}
	return encoded;
#endif
}

Dictionary SampProfiler::serialize_binary_canonical_topology(Node *p_root, const String &p_path, int64_t p_maximum_bytes) const {
	return _serialize_binary_canonical_topology(p_root, p_path, p_maximum_bytes, false);
}

Dictionary SampProfiler::serialize_binary_canonical_topology_with_readback(Node *p_root, const String &p_path, int64_t p_maximum_bytes) const {
	return _serialize_binary_canonical_topology(p_root, p_path, p_maximum_bytes, true);
}

Dictionary SampProfiler::serialize_binary_canonical_topology_descriptor(const PackedInt32Array &p_parents, const PackedStringArray &p_names,
		const PackedInt32Array &p_kinds, const Array &p_transforms, const PackedByteArray &p_visible,
		const PackedStringArray &p_metadata, const String &p_path, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_canonical_topology_descriptor");
	Dictionary rejected;
	rejected["error"] = ERR_UNAVAILABLE;
#ifdef _3D_DISABLED
	return rejected;
#else
	if (Engine::get_singleton()->is_editor_hint()) {
		return rejected;
	}
	rejected["error"] = ERR_INVALID_PARAMETER;
	if (p_path.length() > 4096 || p_path.get_extension() != "scn" || p_maximum_bytes <= 0) {
		return rejected;
	}
	Ref<PackedScene> scene;
	scene.instantiate();
	const Ref<SceneState> state = scene->get_state();
	if (state->set_canonical_topology_descriptor(p_parents, p_names, p_kinds, p_transforms, p_visible, p_metadata) != OK) {
		return rejected;
	}
	ResourceFormatSaverBinaryInstance saver;
	Dictionary encoded = saver.save_to_buffer(p_path, scene, MIN(p_maximum_bytes, int64_t(2 * 1024 * 1024)), true);
	if (int64_t(encoded["error"]) != OK) {
		return encoded;
	}
	const PackedByteArray bytes = encoded["bytes"];
	const Ref<PackedScene> restored = ResourceFormatLoaderBinary::load_detached_scene_from_buffer(bytes, p_path);
	if (restored.is_null() || !state->matches_canonical_topology_state(*restored->get_state().ptr())) {
		rejected["error"] = ERR_INVALID_DATA;
		return rejected;
	}
	encoded["node_count"] = p_parents.size();
	encoded["topology_schema"] = 1;
	encoded["verified_scene_state"] = true;
	return encoded;
#endif
}

Dictionary SampProfiler::describe_binary_canonical_topology(const Ref<PackedScene> &p_scene) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::describe_canonical_topology");
	if (p_scene.is_null()) {
		Dictionary rejected;
		rejected["error"] = ERR_INVALID_PARAMETER;
		return rejected;
	}
	return p_scene->get_state()->get_canonical_topology_descriptor();
}

static Ref<MissingResource> texture_leaf_save_view(const Ref<Resource> &p_image, const String &p_name, const Dictionary &p_metadata) {
	// A scripted Resource or renderer-backed ImageTexture could acquire references outside this call.
	// The native save view records the same ImageTexture properties without creating a rendering RID.
	if (p_name.length() > 4096 || p_metadata.size() > 64) {
		return {};
	}
	Ref<MissingResource> view;
	view.instantiate();
	view->set_original_class("ImageTexture");
	view->set_recording_properties(true);
	view->set_name(p_name);
	view->set(SNAME("image"), p_image);
	for (const KeyValue<Variant, Variant> &entry : p_metadata) {
		if (entry.key.get_type() != Variant::STRING && entry.key.get_type() != Variant::STRING_NAME) {
			return {};
		}
		const String name = entry.key;
		if (name.length() > 256 || !name.is_valid_ascii_identifier() || name == "_skip_save_") {
			return {};
		}
		switch (entry.value.get_type()) {
			case Variant::NIL:
			case Variant::BOOL:
			case Variant::INT:
			case Variant::FLOAT:
				break;
			case Variant::STRING:
			case Variant::STRING_NAME:
				if (String(entry.value).length() > 4096) {
					return {};
				}
				break;
			default:
				return {};
		}
		view->set_meta(StringName(name), entry.value);
	}
	return view;
}

Error SampProfiler::_encode_texture_pack_leaf(Span<uint8_t> p_pixels, int p_width, int p_height, bool p_mipmaps, int p_format,
		const String &p_name, const Dictionary &p_metadata, int64_t p_maximum_bytes, PackedByteArray &r_metadata,
		uint64_t &r_prefix_size) const {
	GodotProfileExecutionBytes("godot_resources", "BinaryResource::serialize_texture_leaf_metadata", p_pixels.size());
	// The pack admission already validates dimensions, format, and the exact mip payload size.
	// These are the ordinary Image data properties. The serializer expands the private marker
	// to the borrowed pixel range while retaining just the resource bytes around that range.
	PackedByteArray marker;
	RETURN_IF_ERROR(marker.resize_initialized(1));
	Dictionary data;
	data["width"] = p_width;
	data["height"] = p_height;
	data["format"] = Image::get_format_name(Image::Format(p_format));
	data["mipmaps"] = p_mipmaps;
	data["data"] = marker;

	Ref<MissingResource> image;
	image.instantiate();
	image->set_original_class("Image");
	image->set_recording_properties(true);
	image->set(SNAME("data"), data);
	const Ref<MissingResource> view = texture_leaf_save_view(image, p_name, p_metadata);
	if (view.is_null()) {
		return ERR_INVALID_PARAMETER;
	}

	ResourceFormatSaverBinaryInstance saver;
	return saver.save_detached_with_borrowed_bytes("res://samp/texture-leaf.res", view, p_maximum_bytes,
			marker, p_pixels, r_metadata, r_prefix_size);
}

Dictionary SampProfiler::serialize_binary_texture_leaf(const PackedByteArray &p_pixels, int p_width, int p_height, bool p_mipmaps, int p_format, const String &p_resource_name, const Dictionary &p_metadata, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_texture_leaf");
	Dictionary rejected;
	// The editor installs a UID callback in the binary saver. This entry point is for game preparation.
	if (Engine::get_singleton()->is_editor_hint()) {
		rejected["error"] = ERR_UNAVAILABLE;
		return rejected;
	}

	constexpr int64_t maximum_buffer_bytes = 64 * 1024 * 1024;
	if (p_pixels.size() > maximum_buffer_bytes) {
		rejected["error"] = ERR_PARAMETER_RANGE_ERROR;
		return rejected;
	}

	rejected["error"] = ERR_INVALID_PARAMETER;
	if (p_format != Image::FORMAT_RGBA8 && p_format != Image::FORMAT_DXT1 &&
			p_format != Image::FORMAT_DXT3 && p_format != Image::FORMAT_DXT5) {
		return rejected;
	}
	if (p_width <= 0 || p_width > Image::MAX_WIDTH || p_height <= 0 || p_height > Image::MAX_HEIGHT ||
			int64_t(p_width) * p_height > Image::MAX_PIXELS || p_maximum_bytes <= 0) {
		return rejected;
	}
	const Image::Format format = Image::Format(p_format);
	if (p_pixels.size() != Image::get_image_data_size(p_width, p_height, format, p_mipmaps)) {
		return rejected;
	}

	const Ref<Image> image = Image::create_from_data(p_width, p_height, p_mipmaps, format, p_pixels);
	const Ref<MissingResource> view = texture_leaf_save_view(image, p_resource_name, p_metadata);
	if (view.is_null()) {
		return rejected;
	}

	// FLAG_NONE keeps both Resources pathless. The synthetic name gives their local IDs a stable seed.
	ResourceFormatSaverBinaryInstance saver;
	Dictionary encoded = saver.save_view_to_buffer("res://samp/texture-leaf.res", view, MIN(p_maximum_bytes, maximum_buffer_bytes));
	if (int64_t(encoded["error"]) == OK && !PackedStringArray(encoded["dependencies"]).is_empty()) {
		rejected["error"] = ERR_INVALID_DATA;
		return rejected;
	}
	return encoded;
}

Dictionary SampProfiler::generate_indexed_normals(const PackedVector3Array &p_positions, const PackedInt32Array &p_clockwise_indices) const {
	GodotProfileExecutionZone("godot_resources", "Mesh::generate_indexed_normals");
	const int64_t vertex_count = p_positions.size();
	const int64_t index_count = p_clockwise_indices.size();
	if (vertex_count == 0 || index_count == 0 || index_count % 3 != 0) {
		return Dictionary{ { "error", ERR_INVALID_PARAMETER } };
	}
	if (vertex_count > INT32_MAX || index_count > UINT32_MAX) {
		return Dictionary{ { "error", ERR_PARAMETER_RANGE_ERROR } };
	}

	PackedVector3Array normals;
	PackedByteArray referenced;
	if (normals.resize_uninitialized(vertex_count) != OK || referenced.resize_initialized(vertex_count) != OK) {
		return Dictionary{ { "error", ERR_OUT_OF_MEMORY } };
	}
	const Vector3 *positions = p_positions.ptr();
	const int32_t *indices = p_clockwise_indices.ptr();
	Vector3 *sums = normals.ptrw();
	uint8_t *seen = referenced.ptrw();
	for (int64_t corner = 0; corner < index_count; corner += 3) {
		const int32_t *triangle = indices + corner;
		for (int i = 0; i < 3; ++i) {
			if (triangle[i] < 0 || triangle[i] >= vertex_count) {
				return Dictionary{ { "error", ERR_INVALID_DATA } };
			}
		}
		// SurfaceTool inserts the first face normal directly and then adds in face
		// order. The caller assigns a distinct smooth group to each source vertex.
		const Vector3 normal = Plane(positions[triangle[0]], positions[triangle[1]], positions[triangle[2]]).normal;
		for (int i = 0; i < 3; ++i) {
			const int32_t index = triangle[i];
			if (seen[index]) {
				sums[index] += normal;
			} else {
				sums[index] = normal;
				seen[index] = 1;
			}
		}
	}

	PackedInt32Array undefined_vertices;
	int64_t unreferenced_vertices = 0;
	for (int64_t vertex = 0; vertex < vertex_count; ++vertex) {
		if (!positions[vertex].is_finite()) {
			return Dictionary{ { "error", ERR_INVALID_DATA } };
		}
		if (!seen[vertex]) {
			sums[vertex] = Vector3();
			++unreferenced_vertices;
			continue;
		}
		Vector3 &normal = sums[vertex];
		normal.normalize();
		if (!normal.is_finite()) {
			return Dictionary{ { "error", ERR_INVALID_DATA } };
		}
		if (normal.is_zero_approx() && undefined_vertices.push_back(int32_t(vertex))) {
			return Dictionary{ { "error", ERR_OUT_OF_MEMORY } };
		}
	}
	return Dictionary{ { "error", OK }, { "normals", normals }, { "undefined_vertices", undefined_vertices },
		{ "unreferenced_vertices", unreferenced_vertices } };
}

static Error pack_model_mesh_surface(RenderingServer &p_server, const Array &p_arrays, const Array &p_blend_shapes,
		bool p_allow_skin, uint64_t p_flags, int64_t &r_remaining, Dictionary &r_storage) {
	constexpr uint64_t custom_format_flags = ((1ULL << (RSE::ARRAY_CUSTOM_COUNT * RSE::ARRAY_FORMAT_CUSTOM_BITS)) - 1) << RSE::ARRAY_FORMAT_CUSTOM_BASE;
	if ((p_flags & ~(custom_format_flags | RSE::ARRAY_FLAG_USE_DYNAMIC_UPDATE)) ||
			p_arrays.size() != RSE::ARRAY_MAX || p_arrays[RSE::ARRAY_VERTEX].get_type() != Variant::PACKED_VECTOR3_ARRAY) {
		return ERR_INVALID_PARAMETER;
	}

	const PackedVector3Array positions = p_arrays[RSE::ARRAY_VERTEX];
	const Variant &index_array = p_arrays[RSE::ARRAY_INDEX];
	const bool indexed = index_array.get_type() != Variant::NIL;
	if (indexed && index_array.get_type() != Variant::PACKED_INT32_ARRAY) {
		return ERR_INVALID_PARAMETER;
	}
	const PackedInt32Array indices = indexed ? PackedInt32Array(index_array) : PackedInt32Array();
	const int64_t vertex_count = positions.size();
	const int64_t draw_count = indexed ? indices.size() : vertex_count;
	if (vertex_count < 3 || draw_count < 3 || draw_count % 3 != 0 || vertex_count > INT32_MAX || draw_count > INT32_MAX) {
		return ERR_INVALID_DATA;
	}

	uint64_t format = p_flags;
	for (int slot = 0; slot < RSE::ARRAY_MAX; slot++) {
		if (p_arrays[slot].get_type() != Variant::NIL) {
			format |= (1ULL << slot);
		}
	}
	if (format & RSE::ARRAY_FORMAT_NORMAL) {
		format |= RSE::ARRAY_FORMAT_TANGENT;
	}
	const Variant &bone_array = p_arrays[RSE::ARRAY_BONES];
	const Variant &weight_array = p_arrays[RSE::ARRAY_WEIGHTS];
	int64_t bone_bounds_bytes = 0;
	if (bone_array.get_type() != Variant::NIL || weight_array.get_type() != Variant::NIL) {
		if (!p_allow_skin || bone_array.get_type() != Variant::PACKED_INT32_ARRAY || weight_array.get_type() != Variant::PACKED_FLOAT32_ARRAY) {
			return ERR_INVALID_PARAMETER;
		}
		const PackedInt32Array bones = bone_array;
		const PackedFloat32Array weights = weight_array;
		const bool eight_weights = bones.size() == vertex_count * 8;
		if ((!eight_weights && bones.size() != vertex_count * 4) || weights.size() != bones.size()) {
			return ERR_INVALID_DATA;
		}
		if (eight_weights) {
			format |= RSE::ARRAY_FLAG_USE_8_BONE_WEIGHTS;
		}
		int32_t maximum_bone = 0;
		for (int64_t index = 0; index < bones.size(); ++index) {
			const int32_t bone = bones[index];
			if (bone < 0 || bone > UINT16_MAX || !Math::is_finite(weights[index])) {
				return ERR_INVALID_DATA;
			}
			maximum_bone = MAX(maximum_bone, bone);
		}
		bone_bounds_bytes = (int64_t(maximum_bone) + 1) * sizeof(AABB);
	}

	// Bound the allocations inside the numeric packer, before it creates contiguous surface streams.
	uint32_t offsets[RSE::ARRAY_MAX];
	uint32_t vertex_stride, normal_stride, attribute_stride, skin_stride;
	p_server.mesh_surface_make_offsets_from_format(format, int(vertex_count), int(indices.size()), offsets, vertex_stride, normal_stride, attribute_stride, skin_stride);
	const int64_t vertex_bytes = int64_t(vertex_stride + normal_stride) * vertex_count;
	const int64_t vertex_buffers = int64_t(p_blend_shapes.size()) + 1;
	if (vertex_bytes > r_remaining / vertex_buffers) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	const int64_t storage_bytes = vertex_bytes * vertex_buffers + int64_t(attribute_stride + skin_stride) * vertex_count +
			int64_t(offsets[RSE::ARRAY_INDEX]) * indices.size() + bone_bounds_bytes;
	if (storage_bytes > r_remaining) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	for (int index : indices) {
		if (index < 0 || index >= vertex_count) {
			return ERR_INVALID_DATA;
		}
	}

	RenderingServerTypes::SurfaceData surface;
	// This inherited packer operates on value arrays. It never creates or reads a rendering RID.
	const Error packed = p_server.mesh_create_surface_data_from_arrays(&surface, RSE::PRIMITIVE_TRIANGLES, p_arrays, p_blend_shapes, Dictionary(), p_flags);
	if (packed != OK) {
		return packed;
	}
	r_remaining -= storage_bytes;

	// Match the stored 3D surface fields of ArrayMesh::_get_surfaces.
	r_storage["format"] = surface.format;
	r_storage["primitive"] = surface.primitive;
	r_storage["vertex_data"] = surface.vertex_data;
	r_storage["vertex_count"] = surface.vertex_count;
	if (!surface.attribute_data.is_empty()) {
		r_storage["attribute_data"] = surface.attribute_data;
	}
	if (!surface.skin_data.is_empty()) {
		r_storage["skin_data"] = surface.skin_data;
	}
	r_storage["aabb"] = surface.aabb;
	r_storage["uv_scale"] = surface.uv_scale;
	if (surface.index_count) {
		r_storage["index_data"] = surface.index_data;
		r_storage["index_count"] = surface.index_count;
	}
	if (!surface.bone_aabbs.is_empty()) {
		Array bone_aabbs;
		const Error allocation = bone_aabbs.resize(int(surface.bone_aabbs.size()));
		if (allocation != OK) {
			return allocation;
		}
		for (int index = 0; index < bone_aabbs.size(); ++index) {
			bone_aabbs[index] = surface.bone_aabbs[index];
		}
		r_storage["bone_aabbs"] = bone_aabbs;
	}
	if (!surface.blend_shape_data.is_empty()) {
		r_storage["blend_shapes"] = surface.blend_shape_data;
	}
	return OK;
}

static bool is_static_mesh_dependency_path(const String &p_path, const String &p_output, bool p_shader = false) {
	const String extension = p_path.get_extension();
	return p_path.length() <= 4096 && (p_path.begins_with("res://") || p_path.begins_with("user://")) &&
			(extension == "res" || extension == "tres" || (p_shader && extension == "gdshader")) &&
			p_path.simplify_path() == p_path && !p_path.contains("/../") && !p_path.contains("::") && p_path != p_output;
}

static Ref<MissingResource> static_mesh_external_resource(HashMap<String, Ref<MissingResource>> &r_cache,
		const String &p_path, const String &p_class) {
	Ref<MissingResource> &resource = r_cache[p_path];
	if (resource.is_null()) {
		resource.instantiate();
		resource->set_original_class(p_class);
		// These are external links without a ResourceCache registration or loaded dependencies.
		resource->set_path_cache(p_path);
	}
	return resource;
}

static bool is_static_material_parameter(const Variant &p_value) {
	switch (p_value.get_type()) {
		case Variant::BOOL:
		case Variant::INT:
		case Variant::FLOAT:
		case Variant::COLOR:
		case Variant::VECTOR2:
		case Variant::VECTOR3:
		case Variant::VECTOR4:
			return true;
		default:
			return false;
	}
}

static Ref<MissingResource> pack_static_mesh_material(const Dictionary &p_input, const String &p_output,
		HashMap<String, Ref<MissingResource>> &r_shaders, HashMap<String, Ref<MissingResource>> &r_textures) {
	const Variant shader_path = p_input.get("shader_path", Variant());
	const Variant resource_name = p_input.get("resource_name", String());
	const Variant render_priority = p_input.get("render_priority", 0);
	const Variant parameters = p_input.get("parameters", Dictionary());
	const Variant texture_paths = p_input.get("texture_paths", Dictionary());
	const Variant metadata = p_input.get("metadata", Dictionary());
	if (shader_path.get_type() != Variant::STRING || resource_name.get_type() != Variant::STRING ||
			render_priority.get_type() != Variant::INT || parameters.get_type() != Variant::DICTIONARY ||
			texture_paths.get_type() != Variant::DICTIONARY || metadata.get_type() != Variant::DICTIONARY) {
		return Ref<MissingResource>();
	}

	const int64_t priority = render_priority;
	const String shader = shader_path;
	const String name = resource_name;
	if (!is_static_mesh_dependency_path(shader, p_output, true) || name.length() > 4096 ||
			priority < RSE::MATERIAL_RENDER_PRIORITY_MIN || priority > RSE::MATERIAL_RENDER_PRIORITY_MAX) {
		return Ref<MissingResource>();
	}
	const Dictionary scalar_parameters = parameters;
	const Dictionary texture_parameters = texture_paths;
	const Dictionary resource_metadata = metadata;
	if (scalar_parameters.size() + texture_parameters.size() > 256 || resource_metadata.size() > 64) {
		return Ref<MissingResource>();
	}

	Ref<MissingResource> material;
	material.instantiate();
	material->set_original_class("ShaderMaterial");
	material->set_recording_properties(true);
	material->set(SNAME("shader"), static_mesh_external_resource(r_shaders, shader, "Shader"));
	material->set(SNAME("render_priority"), priority);
	material->set_name(name);
	for (const KeyValue<Variant, Variant> &property : scalar_parameters) {
		if (property.key.get_type() != Variant::STRING || texture_parameters.has(property.key) ||
				!is_static_material_parameter(property.value)) {
			return Ref<MissingResource>();
		}
		const String parameter = property.key;
		if (parameter.length() > 128 || !parameter.is_valid_identifier()) {
			return Ref<MissingResource>();
		}
		material->set(StringName("shader_parameter/" + parameter), property.value);
	}
	for (const KeyValue<Variant, Variant> &property : texture_parameters) {
		if (property.key.get_type() != Variant::STRING || property.value.get_type() != Variant::STRING) {
			return Ref<MissingResource>();
		}
		const String parameter = property.key;
		const String path = property.value;
		if (parameter.length() > 128 || !parameter.is_valid_identifier() || !is_static_mesh_dependency_path(path, p_output)) {
			return Ref<MissingResource>();
		}
		material->set(StringName("shader_parameter/" + parameter), static_mesh_external_resource(r_textures, path, "Texture2D"));
	}
	for (const KeyValue<Variant, Variant> &property : resource_metadata) {
		if (property.key.get_type() != Variant::STRING || property.value.get_type() != Variant::STRING) {
			return Ref<MissingResource>();
		}
		const String tag = property.key;
		if (tag.length() > 128 || !tag.is_valid_identifier() || String(property.value).length() > 4096) {
			return Ref<MissingResource>();
		}
		material->set_meta(StringName(tag), property.value);
	}
	return material;
}

struct StaticMeshDependencyViews {
	HashMap<String, Ref<MissingResource>> materials;
	HashMap<String, Ref<MissingResource>> shaders;
	HashMap<String, Ref<MissingResource>> textures;
};

static Error pack_model_mesh(RenderingServer &p_server, const Variant &p_mesh, bool p_generalized, const String &p_local_path,
		int64_t &r_remaining, StaticMeshDependencyViews &r_dependencies, Ref<MissingResource> &r_mesh) {
	Array surfaces;
	PackedStringArray blend_shape_names;
	Array blend_shape_arrays;
	int64_t blend_shape_mode = RSE::BLEND_SHAPE_MODE_NORMALIZED;
	if (p_generalized) {
		if (p_mesh.get_type() != Variant::DICTIONARY) {
			return ERR_INVALID_PARAMETER;
		}
		const Dictionary mesh = p_mesh;
		const Variant surface_rows = mesh.get("surfaces", Variant());
		const Variant names = mesh.get("blend_shape_names", Variant());
		const Variant shapes = mesh.get("blend_shape_arrays", Variant());
		const Variant mode = mesh.get("blend_shape_mode", int(RSE::BLEND_SHAPE_MODE_NORMALIZED));
		if (surface_rows.get_type() != Variant::ARRAY || names.get_type() != Variant::PACKED_STRING_ARRAY ||
				shapes.get_type() != Variant::ARRAY || mode.get_type() != Variant::INT) {
			return ERR_INVALID_PARAMETER;
		}
		surfaces = surface_rows;
		blend_shape_names = names;
		blend_shape_arrays = shapes;
		blend_shape_mode = mode;
		if (blend_shape_names.size() != blend_shape_arrays.size() ||
				(blend_shape_mode != RSE::BLEND_SHAPE_MODE_NORMALIZED && blend_shape_mode != RSE::BLEND_SHAPE_MODE_RELATIVE)) {
			return ERR_INVALID_DATA;
		}
		HashSet<String> unique_names;
		for (int index = 0; index < blend_shape_arrays.size(); ++index) {
			const String &name = blend_shape_names[index];
			const Variant &shape = blend_shape_arrays[index];
			if (name.is_empty() || name.length() > 4096 || unique_names.has(name) ||
					shape.get_type() != Variant::ARRAY || Array(shape).size() != RSE::ARRAY_MAX) {
				return ERR_INVALID_DATA;
			}
			unique_names.insert(name);
		}
	} else {
		if (p_mesh.get_type() != Variant::ARRAY) {
			return ERR_INVALID_PARAMETER;
		}
		surfaces = p_mesh;
	}
	if (surfaces.is_empty() || surfaces.size() > RSE::MAX_MESH_SURFACES) {
		return ERR_INVALID_PARAMETER;
	}
	Array storage;
	const Error allocation = storage.resize(surfaces.size());
	if (allocation != OK) {
		return allocation;
	}
	{
		GodotProfileExecutionZone("godot_resources", "BinaryResource::pack_static_mesh_surfaces");
		for (int i = 0; i < surfaces.size(); i++) {
			if (surfaces[i].get_type() != Variant::DICTIONARY) {
				return ERR_INVALID_PARAMETER;
			}
			const Dictionary input = surfaces[i];
			const Variant arrays = input.get("arrays", Variant());
			const Variant flags = input.get("flags", 0);
			const Variant name = input.get("name", String());
			const Variant material_path = input.get("material_path", String());
			const Variant material_recipe = input.get("material", Variant());
			if (arrays.get_type() != Variant::ARRAY || flags.get_type() != Variant::INT ||
					name.get_type() != Variant::STRING || material_path.get_type() != Variant::STRING ||
					(material_recipe.get_type() != Variant::NIL && material_recipe.get_type() != Variant::DICTIONARY)) {
				return ERR_INVALID_PARAMETER;
			}
			const String surface_name = name;
			const String external_path = material_path;
			if (surface_name.length() > 4096 || (!external_path.is_empty() &&
					(material_recipe.get_type() != Variant::NIL || !is_static_mesh_dependency_path(external_path, p_local_path)))) {
				return ERR_INVALID_PARAMETER;
			}

			Dictionary surface;
			const Error packed = pack_model_mesh_surface(p_server, arrays, blend_shape_arrays, p_generalized, uint64_t(flags), r_remaining, surface);
			if (packed != OK) {
				return packed;
			}
			if (!external_path.is_empty()) {
				surface["material"] = static_mesh_external_resource(r_dependencies.materials, external_path, "ShaderMaterial");
			} else if (material_recipe.get_type() != Variant::NIL) {
				const Ref<MissingResource> material = pack_static_mesh_material(material_recipe, p_local_path, r_dependencies.shaders, r_dependencies.textures);
				if (material.is_null()) {
					return ERR_INVALID_PARAMETER;
				}
				surface["material"] = material;
			}
			if (!surface_name.is_empty()) {
				surface["name"] = surface_name;
			}
			storage[i] = surface;
		}
	}

	r_mesh.instantiate();
	r_mesh->set_original_class("ArrayMesh");
	r_mesh->set_recording_properties(true);
	if (!blend_shape_names.is_empty()) {
		// ArrayMesh creates the renderer mesh and its blend shape count while loading _surfaces.
		r_mesh->set(SNAME("_blend_shape_names"), blend_shape_names);
	}
	r_mesh->set(SNAME("_surfaces"), storage);
	r_mesh->set(SNAME("blend_shape_mode"), blend_shape_mode);
	return OK;
}

static uint64_t model_save_buffer_capacity(int64_t p_limit, int64_t p_remaining) {
	const int64_t packed_bytes = p_limit - p_remaining;
	// The packed streams dominate the output. Leave space for binary resource properties,
	// materials and dependencies before the saver has to grow this buffer.
	const int64_t overhead = MAX(int64_t(4096), packed_bytes / 8);
	return MIN(p_limit, packed_bytes + overhead);
}

Dictionary SampProfiler::serialize_binary_static_mesh(const Array &p_surfaces, const String &p_path, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_static_mesh");
	RenderingServer *server = RenderingServer::get_singleton();
	if (!server || Engine::get_singleton()->is_editor_hint()) {
		return Dictionary{ { "error", ERR_UNAVAILABLE } };
	}
	if (p_path.length() > 4096 || p_path.get_extension() != "res" || p_maximum_bytes <= 0) {
		return Dictionary{ { "error", ERR_INVALID_PARAMETER } };
	}

	const int64_t limit = MIN(p_maximum_bytes, int64_t(64 * 1024 * 1024));
	const String local_path = ProjectSettings::get_singleton()->localize_path(p_path);
	int64_t remaining = limit;
	StaticMeshDependencyViews dependencies;
	Ref<MissingResource> view;
	const Error packed = pack_model_mesh(*server, p_surfaces, false, local_path, remaining, dependencies, view);
	if (packed != OK) {
		return Dictionary{ { "error", packed } };
	}
	ResourceFormatSaverBinaryInstance saver;
	return saver.save_view_to_buffer(p_path, view, limit, model_save_buffer_capacity(limit, remaining));
}

Dictionary SampProfiler::serialize_binary_static_model(const Array &p_meshes, const Dictionary &p_manifest,
		const String &p_path, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_static_model");
	return _serialize_binary_model(p_meshes, p_manifest, p_path, p_maximum_bytes, false);
}

Dictionary SampProfiler::serialize_binary_model(const Array &p_meshes, const Dictionary &p_manifest,
		const String &p_path, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_model");
	return _serialize_binary_model(p_meshes, p_manifest, p_path, p_maximum_bytes, true);
}

Dictionary SampProfiler::_serialize_binary_model(const Array &p_meshes, const Dictionary &p_manifest,
		const String &p_path, int64_t p_maximum_bytes, bool p_generalized) const {
	RenderingServer *server = RenderingServer::get_singleton();
	if (!server || Engine::get_singleton()->is_editor_hint()) {
		return Dictionary{ { "error", ERR_UNAVAILABLE } };
	}
	if (p_path.length() > 4096 || p_path.get_extension() != "res" || p_maximum_bytes <= 0 ||
			p_meshes.is_empty() || p_meshes.size() > 4096) {
		return Dictionary{ { "error", ERR_INVALID_PARAMETER } };
	}
	const Variant counts = p_manifest.get("geometry_counts", Variant());
	const Variant codes = p_manifest.get("diagnostic_codes", Variant());
	const Variant messages = p_manifest.get("diagnostic_messages", Variant());
	const Variant uv = p_manifest.get("uv_animation_count", Variant());
	const Variant clumps = p_manifest.get("clump_rows", Variant());
	const Variant frames = p_manifest.get("frame_rows", Variant());
	const Variant transforms = p_manifest.get("frame_transforms", Variant());
	const Variant names = p_manifest.get("frame_names", Variant());
	const Variant atomics = p_manifest.get("atomic_rows", Variant());
	if (counts.get_type() != Variant::PACKED_INT32_ARRAY || codes.get_type() != Variant::PACKED_STRING_ARRAY ||
			messages.get_type() != Variant::PACKED_STRING_ARRAY || uv.get_type() != Variant::INT ||
			clumps.get_type() != Variant::PACKED_INT32_ARRAY || frames.get_type() != Variant::PACKED_INT32_ARRAY ||
			transforms.get_type() != Variant::PACKED_FLOAT64_ARRAY || names.get_type() != Variant::PACKED_STRING_ARRAY ||
			atomics.get_type() != Variant::PACKED_INT64_ARRAY) {
		return Dictionary{ { "error", ERR_INVALID_PARAMETER } };
	}
	const PackedInt32Array geometry_counts = counts;
	int64_t mesh_count = 0;
	for (int count : geometry_counts) {
		if (count < 0) {
			return Dictionary{ { "error", ERR_INVALID_DATA } };
		}
		mesh_count += count;
	}
	if (mesh_count != p_meshes.size() || PackedStringArray(codes).size() != PackedStringArray(messages).size() ||
			int64_t(PackedInt32Array(clumps).size()) != int64_t(geometry_counts.size()) * 5 ||
			int64_t(PackedInt32Array(frames).size()) != int64_t(PackedStringArray(names).size()) * 4 ||
			int64_t(PackedFloat64Array(transforms).size()) != int64_t(PackedStringArray(names).size()) * 12 ||
			PackedInt64Array(atomics).size() % 13 != 0) {
		return Dictionary{ { "error", ERR_INVALID_DATA } };
	}

	const int64_t limit = MIN(p_maximum_bytes, int64_t(64 * 1024 * 1024));
	const String local_path = ProjectSettings::get_singleton()->localize_path(p_path);
	int64_t remaining = limit;
	StaticMeshDependencyViews dependencies;
	Array meshes;
	meshes.resize(p_meshes.size());
	for (int index = 0; index < p_meshes.size(); ++index) {
		Ref<MissingResource> mesh;
		const Error packed = pack_model_mesh(*server, p_meshes[index], p_generalized, local_path, remaining, dependencies, mesh);
		if (packed != OK) {
			return Dictionary{ { "error", packed } };
		}
		meshes[index] = mesh;
	}

	Ref<MissingResource> metadata;
	metadata.instantiate();
	metadata->set_original_class("Resource");
	metadata->set_recording_properties(true);
	metadata->set(SNAME("RowFormat"), 1);
	metadata->set(SNAME("UvAnimationCount"), uv);
	metadata->set(SNAME("ClumpRows"), clumps);
	metadata->set(SNAME("FrameRows"), frames);
	metadata->set(SNAME("FrameTransforms"), transforms);
	metadata->set(SNAME("FrameNames"), names);
	metadata->set(SNAME("AtomicRows"), atomics);
	Ref<MissingResource> root;
	root.instantiate();
	root->set_original_class("Resource");
	root->set_recording_properties(true);
	root->set(SNAME("GeometryCounts"), counts);
	root->set(SNAME("Meshes"), meshes);
	root->set(SNAME("ModelMetadata"), metadata);
	root->set(SNAME("DiagnosticCodes"), codes);
	root->set(SNAME("DiagnosticMessages"), messages);

	HashMap<String, Ref<MissingResource>> scripts;
	ResourceFormatSaverBinaryInstance saver;
	saver.set_detached_script(root, static_mesh_external_resource(scripts,
			"res://src/Samp.Godot/Caching/CachedModelGeometryResource.cs", "CSharpScript"), "CachedModelGeometryResource");
	saver.set_detached_script(metadata, static_mesh_external_resource(scripts,
			"res://src/Samp.Godot/Caching/CachedModelMetadataResource.cs", "CSharpScript"), "CachedModelMetadataResource");
	return saver.save_view_to_buffer(p_path, root, limit, model_save_buffer_capacity(limit, remaining));
}

Dictionary SampProfiler::get_capabilities() const {
	Dictionary capabilities;
	capabilities["schema_version"] = 1;
	capabilities["backend"] = backend_name();
	capabilities["available"] = events_supported();
	capabilities["zones"] = events_supported();
	capabilities["frames"] = events_supported();
	capabilities["operations"] = events_supported();
	capabilities["counters"] = events_supported();
	capabilities["same_thread_zones"] = true;
	capabilities["max_zone_depth"] = MAX_ZONE_DEPTH;
	capabilities["max_markers"] = MAX_MARKERS;
	capabilities["zone_context_annotations"] = false;
#ifdef GODOT_USE_PERFETTO
	capabilities["zone_context_annotations"] = true;
	capabilities["native_execution_details"] = true;
	capabilities["native_execution_detail_io"] = true;
	capabilities["max_native_execution_details"] = 100000;
	capabilities["execution_context_ids"] = true;
	capabilities["execution_category_selection"] = true;
	capabilities["native_frame_sample"] = true;
	PackedStringArray categories;
	for (uint32_t index = 0; index < GODOT_EXECUTION_CATEGORY_COUNT; index++) {
		categories.push_back(godot_execution_category_name(index));
	}
	capabilities["execution_categories"] = categories;
#endif
#if defined(GODOT_USE_PERFETTO) && defined(WINDOWS_ENABLED)
	capabilities["capture_control"] = true;
	capabilities["capture_base_category_selection"] = true;
	PackedStringArray base_categories;
	for (uint32_t index = 0; index < GODOT_CAPTURE_BASE_CATEGORY_COUNT; index++) {
		base_categories.push_back(godot_capture_base_category_name(index));
	}
	capabilities["capture_base_categories"] = base_categories;
#else
	capabilities["capture_control"] = false;
#endif
#ifdef WINDOWS_ENABLED
	capabilities["clock_correlation"] = true;
#else
	capabilities["clock_correlation"] = false;
#endif
	return capabilities;
}

bool SampProfiler::configure_capture_base_categories(const PackedStringArray &p_categories) {
#if defined(GODOT_USE_PERFETTO) && defined(WINDOWS_ENABLED)
	uint32_t mask = 0;
	for (const String &category : p_categories) {
		uint32_t index = 0;
		while (index < GODOT_CAPTURE_BASE_CATEGORY_COUNT && category != godot_capture_base_category_name(index)) {
			index++;
		}
		if (index == GODOT_CAPTURE_BASE_CATEGORY_COUNT || (mask & (1u << index)) != 0) {
			return false;
		}
		mask |= 1u << index;
	}
	godot_capture_configure_base_categories(mask);
	return true;
#else
	return false;
#endif
}

bool SampProfiler::configure_execution_categories(const PackedStringArray &p_categories) {
#ifdef GODOT_USE_PERFETTO
	uint32_t mask = 0;
	for (const String &category : p_categories) {
		bool found = false;
		for (uint32_t index = 0; index < GODOT_EXECUTION_CATEGORY_COUNT; index++) {
			if (category == godot_execution_category_name(index)) {
				mask |= 1u << index;
				found = true;
				break;
			}
		}
		if (!found) {
			return false;
		}
	}
	godot_execution_category_configure(mask);
	return true;
#else
	return false;
#endif
}

bool SampProfiler::configure_execution_detail(int64_t p_limit, bool p_managed, bool p_nodes, bool p_queries, bool p_jobs, bool p_io) {
#ifdef GODOT_USE_PERFETTO
	return p_limit >= 0 && p_limit <= 100000 && godot_execution_detail_configure(uint32_t(p_limit), p_managed, p_nodes, p_queries, p_jobs, p_io);
#else
	return false;
#endif
}

bool SampProfiler::set_execution_context(int64_t p_stage_id, int64_t p_source_id, int64_t p_task_id, int64_t p_operation_id) {
#ifdef GODOT_USE_PERFETTO
	if (p_stage_id < 0 || p_source_id < 0 || p_task_id < 0 || p_operation_id < 0) {
		return false;
	}
	GodotExecutionContextIds ids = godot_execution_context_get();
	ids.stage_id = uint64_t(p_stage_id);
	ids.source_id = uint64_t(p_source_id);
	ids.task_id = uint64_t(p_task_id);
	ids.operation_id = uint64_t(p_operation_id);
	godot_execution_context_set(ids);
	return true;
#else
	return false;
#endif
}

void SampProfiler::clear_execution_context() {
#ifdef GODOT_USE_PERFETTO
	GodotExecutionContextIds ids;
	ids.marker_id = godot_execution_context_get().marker_id;
	godot_execution_context_set(ids);
#endif
}

SampProfiler::Marker *SampProfiler::get_marker(int64_t p_marker_id) const {
	if (p_marker_id < 1 || p_marker_id > MAX_MARKERS) {
		return nullptr;
	}
	return marker_slots[p_marker_id - 1].load(std::memory_order_acquire);
}

int64_t SampProfiler::register_marker(const String &p_name, const String &p_source_file, int64_t p_line) {
	if (!events_supported() || p_name.is_empty() || p_name.length() > 256 || p_source_file.length() > 2048 || p_line < 0 || p_line > UINT32_MAX) {
		return 0;
	}
	std::lock_guard<std::mutex> lock(marker_mutex);
	std::string name = p_name.utf8().get_data();
	std::string file = p_source_file.utf8().get_data();
	uint32_t count = marker_count.load(std::memory_order_relaxed);
	for (uint32_t i = 0; i < count; i++) {
		const Marker &existing = *markers[i];
		if (existing.name == name && existing.source_file == file && existing.line == p_line) {
			return i + 1;
		}
	}
	if (count == MAX_MARKERS) {
		return 0;
	}
	std::unique_ptr<Marker> marker = std::make_unique<Marker>();
	marker->name = std::move(name);
	marker->source_file = std::move(file);
	marker->line = uint32_t(p_line);
#ifdef GODOT_USE_TRACY
	// Interned names and source locations outlive module teardown and remain
	// valid until godot_cleanup_profiler drains its intern tables at process end.
	marker->source_location = tracy::intern_source_location(marker.get(), p_source_file, "SampProfiler", p_name, uint32_t(p_line), false);
#endif
	markers[count] = std::move(marker);
	marker_slots[count].store(markers[count].get(), std::memory_order_release);
	marker_count.store(count + 1, std::memory_order_release);
	return count + 1;
}

int64_t SampProfiler::begin_zone(int64_t p_marker_id) {
	Marker *marker = get_marker(p_marker_id);
	if (!marker || !events_active()) {
		return 0;
	}
	if (zone_stack.depth == MAX_ZONE_DEPTH) {
		rejected_zones.fetch_add(1, std::memory_order_relaxed);
		return 0;
	}
	ZoneEntry &entry = zone_stack.entries[zone_stack.depth++];
	entry.token = next_zone_token.fetch_add(1, std::memory_order_relaxed);
#ifdef GODOT_USE_TRACY
	// Fixed TLS storage avoids a heap allocation or dynamic source location on
	// each zone. ScopedZone also guards against on-demand reconnects.
	new (entry.tracy_zone) tracy::ScopedZone(marker->source_location, -1, true);
#elif defined(GODOT_USE_PERFETTO)
	entry.generation = godot_perfetto_capture_generation();
	entry.marker_id = uint64_t(p_marker_id);
	entry.context_annotated = false;
	GodotExecutionContextIds context = godot_execution_context_get();
	entry.prior_execution_marker = context.marker_id;
	context.marker_id = uint64_t(p_marker_id);
	godot_execution_context_set(context);
	TRACE_EVENT_BEGIN("samp", perfetto::DynamicString(marker->name.c_str()), "marker_id", p_marker_id, "zone_id", entry.token);
#endif
	return int64_t(entry.token);
}

bool SampProfiler::end_zone(int64_t p_token) {
	if (p_token == 0) {
		return true;
	}
	if (p_token < 0 || zone_stack.depth == 0 || zone_stack.entries[zone_stack.depth - 1].token != uint64_t(p_token)) {
		invalid_zone_ends.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	ZoneEntry &entry = zone_stack.entries[--zone_stack.depth];
#ifdef GODOT_USE_TRACY
	std::launder(reinterpret_cast<tracy::ScopedZone *>(entry.tracy_zone))->~ScopedZone();
#elif defined(GODOT_USE_PERFETTO)
	GodotExecutionContextIds context = godot_execution_context_get();
	context.marker_id = entry.prior_execution_marker;
	godot_execution_context_set(context);
	if (entry.generation == godot_perfetto_capture_generation()) {
		TRACE_EVENT_END("samp");
	}
#else
	(void)entry;
#endif
	return true;
}

bool SampProfiler::annotate_zone(int64_t p_token, const Dictionary &p_context) {
#ifdef GODOT_USE_PERFETTO
	if (p_token <= 0 || zone_stack.depth == 0 || !events_active()) {
		return false;
	}
	ZoneEntry &entry = zone_stack.entries[zone_stack.depth - 1];
	if (entry.token != uint64_t(p_token) || entry.context_annotated || entry.generation != godot_perfetto_capture_generation() || p_context.is_empty() || p_context.size() > 16) {
		return false;
	}
	struct ContextField {
		const char *name;
		bool numeric = false;
	};
	static constexpr ContextField fields[] = {
		{ "class_name" }, { "method_name" }, { "entity_kind" }, { "entity_id" },
		{ "model_name" }, { "resource_path" }, { "texture_name" }, { "material_name" },
		{ "task_type" }, { "event_type" }, { "event_name" }, { "outcome" }, { "payload_summary" },
		{ "model_id", true }, { "entity_generation", true }
	};
	struct ContextValue {
		const char *name = nullptr;
		bool numeric = false;
		int64_t number = 0;
		std::string text;
	};
	std::array<ContextValue, 16> snapshot;
	uint32_t count = 0;
	int remaining_chars = 2048;
	for (const ContextField &field : fields) {
		const Variant *value = p_context.getptr(String(field.name));
		if (!value) {
			continue;
		}
		if (value->get_type() != (field.numeric ? Variant::INT : Variant::STRING)) {
			return false;
		}
		ContextValue &copy = snapshot[count++];
		copy.name = field.name;
		copy.numeric = field.numeric;
		if (field.numeric) {
			copy.number = int64_t(*value);
		} else {
			const String text = String(*value).left(MIN(256, remaining_chars));
			remaining_chars -= text.length();
			const CharString utf8 = text.utf8();
			copy.text.assign(utf8.get_data(), utf8.length());
		}
	}
	// Unknown keys and non-primitive values never enter the trace. Copying above
	// is bounded and the callback below retains no Dictionary/Object references.
	if (count != uint32_t(p_context.size()) || entry.generation != godot_perfetto_capture_generation()) {
		return false;
	}
	entry.context_annotated = true;
	TRACE_EVENT_INSTANT("samp", "Managed.Context", "zone_id", entry.token, "marker_id", entry.marker_id,
			[&snapshot, count](perfetto::EventContext p_event) {
				for (uint32_t index = 0; index < count; index++) {
					const ContextValue &copy = snapshot[index];
					auto *annotation = p_event.event()->add_debug_annotations();
					annotation->set_name(copy.name);
					if (copy.numeric) {
						annotation->set_int_value(copy.number);
					} else {
						annotation->set_string_value(copy.text.data(), copy.text.size());
					}
				}
			});
	return true;
#else
	return false;
#endif
}

bool SampProfiler::mark_frame(int64_t p_marker_id) {
	Marker *marker = get_marker(p_marker_id);
	if (!marker || !events_active()) {
		return false;
	}
#ifdef GODOT_USE_TRACY
	tracy::Profiler::SendFrameMark(marker->source_location->name);
#elif defined(GODOT_USE_PERFETTO)
	TRACE_EVENT_INSTANT("samp", perfetto::DynamicString(marker->name.c_str()), "marker_id", p_marker_id, "kind", "frame");
#endif
	return true;
}

bool SampProfiler::mark_operation(int64_t p_marker_id, int64_t p_operation_id, const String &p_phase) {
	Marker *marker = get_marker(p_marker_id);
	if (!marker || p_operation_id < 1 || (p_phase != "begin" && p_phase != "step" && p_phase != "end") || !events_active()) {
		return false;
	}
#ifdef GODOT_USE_TRACY
	std::string message = "operation " + std::to_string(p_operation_id) + " " + p_phase.utf8().get_data() + " " + marker->name;
	tracy::Profiler::Message(message.c_str(), message.size(), -1);
#elif defined(GODOT_USE_PERFETTO)
	CharString phase = p_phase.utf8();
	if (p_phase == "end") {
		TRACE_EVENT_INSTANT("samp", perfetto::DynamicString(marker->name.c_str()), perfetto::TerminatingFlow::ProcessScoped(uint64_t(p_operation_id)), "marker_id", p_marker_id, "operation_id", p_operation_id, "phase", phase.get_data());
	} else {
		TRACE_EVENT_INSTANT("samp", perfetto::DynamicString(marker->name.c_str()), perfetto::Flow::ProcessScoped(uint64_t(p_operation_id)), "marker_id", p_marker_id, "operation_id", p_operation_id, "phase", phase.get_data());
	}
#endif
	return true;
}

bool SampProfiler::record_counter(int64_t p_marker_id, double p_value) {
	Marker *marker = get_marker(p_marker_id);
	if (!marker || !std::isfinite(p_value) || !events_active()) {
		return false;
	}
#ifdef GODOT_USE_TRACY
	tracy::Profiler::PlotData(marker->source_location->name, p_value);
#elif defined(GODOT_USE_PERFETTO)
	TRACE_COUNTER("samp", perfetto::CounterTrack(perfetto::DynamicString(marker->name.c_str())), p_value);
#endif
	return true;
}

int64_t SampProfiler::next_operation_id() {
#ifdef GODOT_USE_PERFETTO
	return int64_t(godot_profile_next_operation_id());
#else
	return int64_t(next_operation_token.fetch_add(1, std::memory_order_relaxed));
#endif
}

Dictionary SampProfiler::capture_clock_correlation() const {
	Dictionary clock;
	clock["schema_version"] = 1;
	clock["backend"] = backend_name();
	clock["available"] = false;
#ifdef WINDOWS_ENABLED
	LARGE_INTEGER before;
	LARGE_INTEGER after;
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&before);
	uint64_t trace_ns = 0;
	uint32_t trace_clock = 0;
#ifdef GODOT_USE_PERFETTO
	trace_ns = perfetto::TrackEvent::GetTraceTimeNs();
	trace_clock = uint32_t(perfetto::TrackEvent::GetTraceClockId());
#endif
	QueryPerformanceCounter(&after);
	FILETIME system_time;
	GetSystemTimePreciseAsFileTime(&system_time);
	uint64_t utc_100ns = (uint64_t(system_time.dwHighDateTime) << 32) | system_time.dwLowDateTime;
	uint64_t utc_ns = (utc_100ns - 116444736000000000ULL) * 100;
	clock["available"] = true;
	clock["process_id"] = uint64_t(GetCurrentProcessId());
	clock["native_thread_id"] = uint64_t(GetCurrentThreadId());
	clock["qpc_before"] = uint64_t(before.QuadPart);
	clock["qpc_after"] = uint64_t(after.QuadPart);
	clock["qpc_frequency"] = uint64_t(frequency.QuadPart);
	clock["trace_time_ns"] = trace_ns;
	clock["trace_clock_id"] = trace_clock;
	clock["utc_unix_ns"] = utc_ns;
#ifdef GODOT_USE_PERFETTO
	TRACE_EVENT_INSTANT("samp", "clock_correlation", "qpc_before", uint64_t(before.QuadPart), "qpc_after", uint64_t(after.QuadPart), "qpc_frequency", uint64_t(frequency.QuadPart), "trace_time_ns", trace_ns, "trace_clock_id", trace_clock, "utc_unix_ns", utc_ns);
#elif defined(GODOT_USE_TRACY)
	std::string message = "clock_correlation qpc_before=" + std::to_string(before.QuadPart) + " qpc_after=" + std::to_string(after.QuadPart) + " qpc_frequency=" + std::to_string(frequency.QuadPart) + " utc_unix_ns=" + std::to_string(utc_ns);
	tracy::Profiler::Message(message.c_str(), message.size(), -1);
#endif
#endif
	return clock;
}

bool SampProfiler::start_capture(const String &p_output_path, int64_t p_duration_seconds, int64_t p_buffer_mib, int64_t p_max_file_mib, const String &p_status_path) {
	if (p_duration_seconds < 1 || p_duration_seconds > 600 || p_buffer_mib < 1 || p_buffer_mib > 1024 || p_max_file_mib < 1 || p_max_file_mib > 16384) {
		return false;
	}
	return godot_perfetto_start_capture(p_output_path.utf8().get_data(), uint32_t(p_duration_seconds), uint32_t(p_buffer_mib), uint32_t(p_max_file_mib), p_status_path.utf8().get_data());
}

Dictionary SampProfiler::stop_capture() {
	godot_perfetto_stop_capture();
	return get_status();
}

Dictionary SampProfiler::get_frame_sample() const {
	Dictionary result;
#ifdef GODOT_USE_PERFETTO
	const GodotFrameSample sample = godot_profile_get_frame_sample();
	if (sample.iteration_id != 0) {
		result["iteration_id"] = sample.iteration_id;
		result["interval_ns"] = sample.interval_ns;
		result["iteration_ns"] = sample.iteration_ns;
		result["physics_steps_requested"] = sample.physics_steps_requested;
		result["physics_steps_executed"] = sample.physics_steps_executed;
		result["render_submission_id"] = sample.render_submission_id;
	}
#endif
	return result;
}

Dictionary SampProfiler::get_status() const {
	GodotPerfettoStatus native = godot_perfetto_get_status();
	Dictionary status;
	status["schema_version"] = 1;
	status["backend"] = backend_name();
	status["active"] = events_active() || !native.finished;
	status["registered_markers"] = marker_count.load(std::memory_order_relaxed);
	status["current_thread_zone_depth"] = zone_stack.depth;
	status["rejected_zones"] = rejected_zones.load(std::memory_order_relaxed);
	status["invalid_zone_ends"] = invalid_zone_ends.load(std::memory_order_relaxed);
#ifdef GODOT_USE_PERFETTO
	PackedStringArray categories;
	const uint32_t category_mask = godot_execution_category_mask();
	for (uint32_t index = 0; index < GODOT_EXECUTION_CATEGORY_COUNT; index++) {
		if ((category_mask & (1u << index)) != 0) {
			categories.push_back(godot_execution_category_name(index));
		}
	}
	status["next_capture_execution_categories"] = categories;
	status["native_execution_detail_limit"] = godot_execution_detail_limit();
	status["native_execution_detail_remaining"] = godot_execution_detail_remaining();
	status["native_execution_detail_managed"] = godot_execution_detail_enabled(GodotExecutionDetailKind::MANAGED);
	status["native_execution_detail_nodes"] = godot_execution_detail_enabled(GodotExecutionDetailKind::NODE);
	status["native_execution_detail_queries"] = godot_execution_detail_enabled(GodotExecutionDetailKind::QUERY);
	status["native_execution_detail_jobs"] = godot_execution_detail_enabled(GodotExecutionDetailKind::JOB);
	status["native_execution_detail_io"] = godot_execution_detail_enabled(GodotExecutionDetailKind::IO);
#endif
#if defined(GODOT_USE_PERFETTO) && defined(WINDOWS_ENABLED)
	PackedStringArray base_categories;
	const uint32_t base_mask = godot_capture_base_category_mask();
	for (uint32_t index = 0; index < GODOT_CAPTURE_BASE_CATEGORY_COUNT; index++) {
		if ((base_mask & (1u << index)) != 0) {
			base_categories.push_back(godot_capture_base_category_name(index));
		}
	}
	status["next_capture_base_categories"] = base_categories;
#endif
#define COPY_FIELD(m_field) status[#m_field] = native.m_field
#define COPY_STRING(m_field) status[#m_field] = String::utf8(native.m_field.c_str())
	COPY_FIELD(available);
	COPY_FIELD(running);
	COPY_FIELD(finished);
	COPY_STRING(state);
	COPY_STRING(stop_reason);
	COPY_STRING(error);
	COPY_STRING(status_write_error);
	COPY_STRING(output_path);
	COPY_STRING(status_path);
	COPY_FIELD(pid);
	COPY_FIELD(duration_seconds);
	COPY_FIELD(buffer_mib);
	COPY_FIELD(max_file_bytes);
	COPY_FIELD(file_bytes);
	COPY_FIELD(flush_attempted);
	COPY_FIELD(flush_succeeded);
	COPY_FIELD(stats_available);
	COPY_FIELD(duration_satisfied);
	COPY_FIELD(data_loss);
	COPY_FIELD(service_counts_are_cumulative);
	COPY_FIELD(bytes_overwritten);
	COPY_FIELD(chunks_overwritten);
	COPY_FIELD(chunks_discarded);
	COPY_FIELD(trace_writer_packet_loss);
	COPY_FIELD(oversized_packets_dropped);
	COPY_FIELD(service_chunks_discarded);
	COPY_FIELD(invalid_packets);
	COPY_FIELD(patches_discarded);
	COPY_FIELD(flushes_failed);
	COPY_FIELD(final_flush_outcome);
	COPY_FIELD(start_trace_ns);
	COPY_FIELD(end_trace_ns);
	COPY_FIELD(start_qpc_ticks);
	COPY_FIELD(end_qpc_ticks);
	COPY_FIELD(qpc_frequency);
	COPY_FIELD(trace_clock_id);
#undef COPY_STRING
#undef COPY_FIELD
	return status;
}
