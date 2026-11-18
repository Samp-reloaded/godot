/**************************************************************************/
/*  samp_profiler.h                                                      */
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

#pragma once

#include "core/object/object.h"
#include "core/variant/dictionary.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>

class Resource;
class Node;
class PackedScene;

class SampProfiler : public Object {
	GDCLASS(SampProfiler, Object);

	static constexpr uint32_t MAX_MARKERS = 4096;
	struct Marker;
	std::array<std::unique_ptr<Marker>, MAX_MARKERS> markers;
	std::array<std::atomic<Marker *>, MAX_MARKERS> marker_slots{};
	std::mutex marker_mutex;
	std::atomic<uint32_t> marker_count{ 0 };
	std::atomic<uint64_t> rejected_zones{ 0 };
	std::atomic<uint64_t> invalid_zone_ends{ 0 };
	Marker *get_marker(int64_t p_marker_id) const;

protected:
	static void _bind_methods();

public:
	Dictionary get_capabilities() const;
	bool prepare_detached_texture_serialization() const;
	Dictionary serialize_binary_resource(const Ref<Resource> &p_resource, const String &p_path, int64_t p_maximum_bytes) const;
	Dictionary serialize_binary_canonical_topology(Node *p_root, const String &p_path, int64_t p_maximum_bytes) const;
	Dictionary serialize_binary_canonical_topology_with_readback(Node *p_root, const String &p_path, int64_t p_maximum_bytes) const;
	Dictionary serialize_binary_canonical_topology_descriptor(const PackedInt32Array &p_parents, const PackedStringArray &p_names,
			const PackedInt32Array &p_kinds, const Array &p_transforms, const PackedByteArray &p_visible,
			const PackedStringArray &p_metadata, const String &p_path, int64_t p_maximum_bytes) const;
	Dictionary describe_binary_canonical_topology(const Ref<PackedScene> &p_scene) const;
	Dictionary serialize_binary_texture_leaf(const PackedByteArray &p_pixels, int p_width, int p_height, bool p_mipmaps, int p_format, const String &p_resource_name, const Dictionary &p_metadata, int64_t p_maximum_bytes) const;
	Dictionary serialize_binary_static_mesh(const Array &p_surfaces, const String &p_path, int64_t p_maximum_bytes) const;
	Dictionary serialize_binary_static_model(const Array &p_meshes, const Dictionary &p_manifest,
			const String &p_path, int64_t p_maximum_bytes) const;
	int64_t register_marker(const String &p_name, const String &p_source_file = "", int64_t p_line = 0);
	int64_t begin_zone(int64_t p_marker_id);
	bool end_zone(int64_t p_token);
	bool annotate_zone(int64_t p_token, const Dictionary &p_context);
	bool mark_frame(int64_t p_marker_id);
	bool mark_operation(int64_t p_marker_id, int64_t p_operation_id, const String &p_phase);
	bool record_counter(int64_t p_marker_id, double p_value);
	int64_t next_operation_id();
	Dictionary capture_clock_correlation() const;
	bool start_capture(const String &p_output_path, int64_t p_duration_seconds = 30, int64_t p_buffer_mib = 256, int64_t p_max_file_mib = 512, const String &p_status_path = "");
	Dictionary stop_capture();
	Dictionary get_status() const;
	Dictionary get_frame_sample() const;
	bool configure_execution_categories(const PackedStringArray &p_categories);
	bool configure_capture_base_categories(const PackedStringArray &p_categories);
	bool configure_execution_detail(int64_t p_limit, bool p_managed, bool p_nodes, bool p_queries, bool p_jobs, bool p_io = false);
	bool set_execution_context(int64_t p_stage_id, int64_t p_source_id, int64_t p_task_id, int64_t p_operation_id);
	void clear_execution_context();

	SampProfiler();
	~SampProfiler();
};
