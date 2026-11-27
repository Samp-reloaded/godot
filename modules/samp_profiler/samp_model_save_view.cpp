/**************************************************************************/
/*  samp_model_save_view.cpp                                              */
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
#include "core/io/missing_resource.h"
#include "core/io/resource_format_binary.h"
#include "core/object/class_db.h"
#include "core/object/script_language.h"
#include "core/os/thread.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/variant/array.h"

class SampModelSaveView : public RefCounted {
	GDCLASS(SampModelSaveView, RefCounted);

protected:
	static void _bind_methods() {}

public:
	struct ScriptLink {
		Ref<MissingResource> owner;
		Ref<MissingResource> script;
		String global_name;
	};

	Ref<MissingResource> root;
	LocalVector<ScriptLink> scripts;
	LocalVector<Ref<MissingResource>> external_views;
	PackedStringArray dependencies;
	std::atomic<bool> consumed{ false };

	~SampModelSaveView() override {
		for (const Ref<MissingResource> &resource : external_views) {
			resource->set_path_cache(String());
		}
	}
};

void register_samp_model_save_view() {
	GDREGISTER_INTERNAL_CLASS(SampModelSaveView);
}

namespace {

constexpr const char *MODEL_SCRIPT = "res://src/Samp.Godot/Caching/CachedModelGeometryResource.cs";
constexpr const char *METADATA_SCRIPT = "res://src/Samp.Godot/Caching/CachedModelMetadataResource.cs";
constexpr int MAX_CAPTURE_DEPTH = 32;
constexpr int64_t MAX_CAPTURE_BYTES = 64 * 1024 * 1024;

Dictionary save_view_error(Error p_error) {
	return Dictionary{ { "error", p_error } };
}

class ModelSnapshot {
	SampModelSaveView &view;
	HashMap<const Resource *, Ref<MissingResource>> captured;
	HashSet<const Resource *> active;
	int64_t retained_bytes = 0;

	Error charge(int64_t p_bytes) {
		if (p_bytes > MAX_CAPTURE_BYTES - retained_bytes) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		retained_bytes += p_bytes;
		return OK;
	}

	Error capture_value(const Variant &p_value, Variant &r_value, int p_depth);
	Error capture_resource(const Ref<Resource> &p_resource, Ref<MissingResource> &r_resource, int p_depth, bool p_root = false);

public:
	explicit ModelSnapshot(SampModelSaveView &p_view) :
			view(p_view) {}

	Error capture(const Ref<Resource> &p_root) { return capture_resource(p_root, view.root, 0, true); }
	int64_t size() const { return retained_bytes; }
};

Error ModelSnapshot::capture_value(const Variant &p_value, Variant &r_value, int p_depth) {
	if (p_depth > MAX_CAPTURE_DEPTH) {
		return ERR_UNAVAILABLE;
	}
	switch (p_value.get_type()) {
		case Variant::OBJECT: {
			const Ref<Resource> resource = p_value;
			if (resource.is_null()) {
				const Object *object = p_value;
				if (object != nullptr) {
					return ERR_UNAVAILABLE;
				}
				r_value = p_value;
				return OK;
			}
			Ref<MissingResource> saved;
			const Error result = capture_resource(resource, saved, p_depth + 1);
			r_value = saved;
			return result;
		}
		case Variant::ARRAY: {
			const Array source = p_value;
			const Error budget = charge(int64_t(source.size()) * sizeof(Variant));
			if (budget != OK) {
				return budget;
			}
			Array values;
			const Error allocation = values.resize(source.size());
			if (allocation != OK) {
				return allocation;
			}
			for (int index = 0; index < source.size(); ++index) {
				const Error result = capture_value(source[index], values[index], p_depth + 1);
				if (result != OK) {
					return result;
				}
			}
			r_value = values;
			return OK;
		}
		case Variant::DICTIONARY: {
			const Dictionary source = p_value;
			const Error budget = charge(int64_t(source.size()) * (2 * sizeof(Variant)));
			if (budget != OK) {
				return budget;
			}
			Dictionary values;
			for (const KeyValue<Variant, Variant> &item : source) {
				if (item.key.get_type() != Variant::STRING && item.key.get_type() != Variant::STRING_NAME) {
					return ERR_UNAVAILABLE;
				}
				Variant value;
				const Error result = capture_value(item.value, value, p_depth + 1);
				if (result != OK) {
					return result;
				}
				values[item.key] = value;
			}
			r_value = values;
			return OK;
		}
		case Variant::RID:
		case Variant::CALLABLE:
		case Variant::SIGNAL:
			return ERR_UNAVAILABLE;
		default:
			break;
	}
	// Surface data are byte arrays already. A Variant copy retains their
	// copy-on-write backing instead of duplicating the packed mesh streams.
	int64_t bytes = 0;
	switch (p_value.get_type()) {
		case Variant::PACKED_BYTE_ARRAY: bytes = PackedByteArray(p_value).size(); break;
		case Variant::PACKED_INT32_ARRAY: bytes = PackedInt32Array(p_value).size() * sizeof(int32_t); break;
		case Variant::PACKED_INT64_ARRAY: bytes = PackedInt64Array(p_value).size() * sizeof(int64_t); break;
		case Variant::PACKED_FLOAT32_ARRAY: bytes = PackedFloat32Array(p_value).size() * sizeof(float); break;
		case Variant::PACKED_FLOAT64_ARRAY: bytes = PackedFloat64Array(p_value).size() * sizeof(double); break;
		case Variant::PACKED_VECTOR2_ARRAY: bytes = PackedVector2Array(p_value).size() * sizeof(Vector2); break;
		case Variant::PACKED_VECTOR3_ARRAY: bytes = PackedVector3Array(p_value).size() * sizeof(Vector3); break;
		case Variant::PACKED_VECTOR4_ARRAY: bytes = PackedVector4Array(p_value).size() * sizeof(Vector4); break;
		case Variant::PACKED_COLOR_ARRAY: bytes = PackedColorArray(p_value).size() * sizeof(Color); break;
		case Variant::PACKED_STRING_ARRAY: {
			const PackedStringArray strings = p_value;
			for (const String &string : strings) {
				bytes += sizeof(String) + int64_t(string.length()) * sizeof(char32_t);
			}
		} break;
		case Variant::STRING:
		case Variant::STRING_NAME: bytes = int64_t(String(p_value).length()) * sizeof(char32_t); break;
		default: break;
	}
	const Error budget = charge(bytes);
	if (budget == OK) {
		r_value = p_value;
	}
	return budget;
}

Error ModelSnapshot::capture_resource(const Ref<Resource> &p_resource, Ref<MissingResource> &r_resource, int p_depth, bool p_root) {
	if (p_depth > MAX_CAPTURE_DEPTH || active.has(p_resource.ptr()) || p_resource->get_meta(SNAME("_skip_save_"), false) ||
			p_resource->has_meta(META_MISSING_RESOURCES)) {
		return ERR_UNAVAILABLE;
	}
	if (const Ref<MissingResource> *existing = captured.getptr(p_resource.ptr())) {
		r_resource = *existing;
		return OK;
	}
	const Error budget = charge(sizeof(MissingResource));
	if (budget != OK) {
		return budget;
	}

	if (!p_root && !p_resource->is_built_in()) {
		const String path = p_resource->get_path();
		if (!path.begins_with("res://") || path.contains("::") || path.simplify_path() != path) {
			return ERR_UNAVAILABLE;
		}
		r_resource.instantiate();
		r_resource->set_original_class(p_resource->get_save_class());
		r_resource->set_path_cache(path);
		captured.insert(p_resource.ptr(), r_resource);
		view.external_views.push_back(r_resource);
		if (view.dependencies.push_back(path)) {
			return ERR_OUT_OF_MEMORY;
		}
		return charge(int64_t(path.length()) * sizeof(char32_t));
	}

	const Ref<Script> script = p_resource->get_script();
	const StringName &type = p_resource->get_class_name();
	const bool supported = p_root || script.is_valid()
			? script.is_valid() && script->get_path() == (p_root ? MODEL_SCRIPT : METADATA_SCRIPT)
			: type == SNAME("ArrayMesh") || type == SNAME("ShaderMaterial") || type == SNAME("StandardMaterial3D");
	if (!supported) {
		return ERR_UNAVAILABLE;
	}

	r_resource.instantiate();
	r_resource->set_original_class(type);
	r_resource->set_scene_unique_id(p_resource->get_scene_unique_id());
	r_resource->set_recording_properties(true);
	active.insert(p_resource.ptr());
	captured.insert(p_resource.ptr(), r_resource);
	if (script.is_valid()) {
		Ref<MissingResource> script_link;
		const Error result = capture_resource(script, script_link, p_depth + 1);
		if (result != OK) {
			return result;
		}
		view.scripts.push_back({ r_resource, script_link, script->get_global_name() });
	}
	List<PropertyInfo> properties;
	p_resource->get_property_list(&properties);
	for (const PropertyInfo &property : properties) {
		if (!(property.usage & PROPERTY_USAGE_STORAGE) || property.name == "script") {
			continue;
		}
		if (property.usage & PROPERTY_USAGE_RESOURCE_NOT_PERSISTENT) {
			return ERR_UNAVAILABLE;
		}
		const Error property_budget = charge(sizeof(Variant) + int64_t(property.name.length()) * sizeof(char32_t));
		if (property_budget != OK) {
			return property_budget;
		}
		const StringName name = property.name;
		Variant value;
		const Error result = capture_value(p_resource->get(name), value, p_depth + 1);
		if (result != OK) {
			return result;
		}
		r_resource->set(name, value);
	}
	active.erase(p_resource.ptr());
	return OK;
}

} // namespace

Dictionary SampProfiler::capture_binary_model_save_view(const Ref<Resource> &p_graph) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::capture_model_save_view");
	if (!Thread::is_main_thread() || Engine::get_singleton()->is_editor_hint()) {
		return save_view_error(ERR_UNAVAILABLE);
	}
	if (p_graph.is_null()) {
		return save_view_error(ERR_INVALID_PARAMETER);
	}
	Ref<SampModelSaveView> captured;
	captured.instantiate();
	ModelSnapshot snapshot(*captured.ptr());
	const Error error = snapshot.capture(p_graph);
	if (error != OK) {
		return save_view_error(error);
	}
	return Dictionary{ { "error", OK }, { "view", captured }, { "retained_bytes", snapshot.size() },
		{ "dependencies", captured->dependencies } };
}

Dictionary SampProfiler::serialize_binary_model_save_view(const Ref<RefCounted> &p_view, const String &p_path, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_model_save_view");
	const Ref<SampModelSaveView> captured = p_view;
	if (captured.is_null() || p_path.get_extension() != "res" || p_maximum_bytes <= 0) {
		return save_view_error(ERR_INVALID_PARAMETER);
	}
	if (captured->consumed.exchange(true, std::memory_order_acq_rel)) {
		return save_view_error(ERR_BUSY);
	}
	ResourceFormatSaverBinaryInstance saver;
	for (const SampModelSaveView::ScriptLink &script : captured->scripts) {
		saver.set_detached_script(script.owner, script.script, script.global_name);
	}
	return saver.save_view_to_buffer(p_path, captured->root, MIN(p_maximum_bytes, MAX_CAPTURE_BYTES));
}
