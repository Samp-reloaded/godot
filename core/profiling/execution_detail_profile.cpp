/**************************************************************************/
/*  execution_detail_profile.cpp                                          */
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

#include "execution_detail_profile.h"

#ifdef GODOT_USE_PERFETTO
#include "scene_process_profile.h"

#include "core/io/resource.h"
#include "core/object/object.h"
#include "core/os/os.h"
#include "core/variant/variant.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <mutex>

namespace {
uint32_t launch_limit() {
	const char *value = std::getenv("SAMP_NATIVE_EXECUTION_DETAIL_LIMIT");
	if (!value || !*value) {
		return 0;
	}
	char *end = nullptr;
	errno = 0;
	const unsigned long parsed = std::strtoul(value, &end, 10);
	return errno == 0 && end != value && *end == '\0' && parsed <= 100000 ? uint32_t(parsed) : 0;
}
struct DetailControls {
	std::atomic<uint32_t> category_mask{ GODOT_EXECUTION_DEFAULT_CATEGORIES };
	std::atomic<uint32_t> limit{ launch_limit() };
	std::atomic<uint32_t> remaining{ limit.load(std::memory_order_relaxed) };
	std::atomic<bool> managed{ true };
	std::atomic<bool> nodes{ false };
	std::atomic<bool> queries{ false };
	std::atomic<bool> jobs{ false };
	std::atomic<bool> io{ false };
};
DetailControls &controls() {
	static DetailControls value;
	return value;
}
thread_local GodotExecutionContextIds context_ids;
thread_local uint64_t render_submission_id = 0;
std::atomic<uint64_t> next_operation_id{ 1 };
std::mutex frame_sample_mutex;
GodotFrameSample frame_sample;
} // namespace

const char *godot_execution_category_name(uint32_t p_index) {
	static constexpr const char *names[] = { "godot_lifecycle", "godot_scene_callbacks", "godot_deferred", "godot_managed", "godot_jolt_queries", "godot_jolt_jobs", "godot_execution_detail", "godot_resources", "godot_io", "godot_uploads", "godot_frames", "godot_animation", "godot_navigation", "godot_editor_import", "godot_render", "godot_gpu", "godot_gpu_passes" };
	static_assert(sizeof(names) / sizeof(names[0]) == GODOT_EXECUTION_CATEGORY_COUNT);
	return p_index < GODOT_EXECUTION_CATEGORY_COUNT ? names[p_index] : nullptr;
}

uint32_t godot_execution_category_mask() {
	return controls().category_mask.load(std::memory_order_relaxed);
}

void godot_execution_category_configure(uint32_t p_mask) {
	// Capture startup snapshots this selection; an active capture is never reconfigured.
	controls().category_mask.store(p_mask & GODOT_EXECUTION_ALL_CATEGORIES, std::memory_order_relaxed);
}

uint32_t godot_execution_detail_limit() {
	return controls().limit.load(std::memory_order_relaxed);
}

uint32_t godot_execution_detail_remaining() {
	return controls().remaining.load(std::memory_order_relaxed);
}

bool godot_execution_detail_enabled(GodotExecutionDetailKind p_kind) {
	DetailControls &settings = controls();
	switch (p_kind) {
		case GodotExecutionDetailKind::MANAGED: return settings.managed.load(std::memory_order_relaxed);
		case GodotExecutionDetailKind::NODE: return settings.nodes.load(std::memory_order_relaxed);
		case GodotExecutionDetailKind::QUERY: return settings.queries.load(std::memory_order_relaxed);
		case GodotExecutionDetailKind::JOB: return settings.jobs.load(std::memory_order_relaxed);
		case GodotExecutionDetailKind::IO: return settings.io.load(std::memory_order_relaxed);
	}
	return false;
}

bool godot_execution_detail_configure(uint32_t p_limit, bool p_managed, bool p_nodes, bool p_queries, bool p_jobs, bool p_io) {
	if (p_limit > 100000) {
		return false;
	}
	DetailControls &settings = controls();
	settings.remaining.store(0, std::memory_order_relaxed);
	settings.managed.store(p_managed, std::memory_order_relaxed);
	settings.nodes.store(p_nodes, std::memory_order_relaxed);
	settings.queries.store(p_queries, std::memory_order_relaxed);
	settings.jobs.store(p_jobs, std::memory_order_relaxed);
	settings.io.store(p_io, std::memory_order_relaxed);
	settings.limit.store(p_limit, std::memory_order_relaxed);
	settings.remaining.store(p_limit, std::memory_order_relaxed);
	return true;
}

bool godot_execution_detail_acquire(GodotExecutionDetailKind p_kind) {
	DetailControls &settings = controls();
	uint32_t available = settings.remaining.load(std::memory_order_relaxed);
	if (available == 0 || !TRACE_EVENT_CATEGORY_ENABLED("godot_execution_detail")) {
		return false;
	}
	if (!godot_execution_detail_enabled(p_kind)) {
		return false;
	}
	while (available > 0) {
		if (settings.remaining.compare_exchange_weak(available, available - 1, std::memory_order_relaxed)) {
			return true;
		}
	}
	return false;
}

GodotExecutionContextIds godot_execution_context_get() {
	return context_ids;
}

void godot_execution_context_set(GodotExecutionContextIds p_ids) {
	context_ids = p_ids;
}

GodotFrameSample godot_profile_get_frame_sample() {
	std::lock_guard<std::mutex> lock(frame_sample_mutex);
	return frame_sample;
}

void godot_profile_publish_frame_sample(const GodotFrameSample &p_sample) {
	{
		std::lock_guard<std::mutex> lock(frame_sample_mutex);
		frame_sample = p_sample;
	}
	TRACE_EVENT_INSTANT("godot_frames", "Main frame sample", "iteration_id", p_sample.iteration_id,
			"interval_ns", p_sample.interval_ns, "iteration_ns", p_sample.iteration_ns,
			"physics_steps_requested", p_sample.physics_steps_requested,
			"physics_steps_executed", p_sample.physics_steps_executed,
			"render_submission_id", p_sample.render_submission_id,
			"physics_ns", p_sample.physics_ns, "process_ns", p_sample.process_ns,
			"render_sync_ns", p_sample.render_sync_ns, "frame_delay_ns", p_sample.frame_delay_ns,
			"phase_timings_captured", p_sample.phase_timings_captured);
}

uint64_t godot_profile_next_operation_id() {
	return next_operation_id.fetch_add(1, std::memory_order_relaxed);
}

uint64_t godot_profile_render_submission() {
	return render_submission_id;
}

void godot_profile_set_render_submission(uint64_t p_id) {
	render_submission_id = p_id;
}

CharString godot_execution_detail_snapshot(const Object *p_owner, const Resource *p_script, const StringName &p_method, int p_notification) {
	// Snapshot existing native identity before the callback can dispose its owner.
	// No Object/Resource/GCHandle is retained and no managed getter is invoked.
	return vformat("owner=%s class=%s script=%s method=%s notification=%s",
			p_owner ? uint64_t(p_owner->get_instance_id()) : uint64_t(0),
			p_owner ? String(p_owner->get_class()).left(256) : String("<null>"),
			p_script ? p_script->get_path().left(2048) : String("<null>"),
			String(p_method).left(256), p_notification)
			.utf8();
}

thread_local GodotSceneProcessProfile *GodotSceneProcessProfile::active = nullptr;

GodotSceneProcessProfile::GodotSceneProcessProfile(bool p_physics) {
	if (TRACE_EVENT_CATEGORY_ENABLED("godot_scene_callbacks")) {
		group.emplace();
		group->physics = p_physics;
		group->capture_generation = godot_perfetto_capture_generation();
		previous = active;
		active = this;
	}
}

GodotSceneProcessProfile::~GodotSceneProcessProfile() {
	if (!group) {
		return;
	}
	active = previous;
	if (group->capture_generation != godot_perfetto_capture_generation()) {
		return;
	}
	const char *callback = group->physics ? "_physics_process" : "_process";
	auto publish = [&](uint64_t p_script_id, const CallbackStats &p_stats) {
		TRACE_EVENT_INSTANT("godot_scene_callbacks", "SceneTree managed process callback summary", "script_id", p_script_id,
				"script", p_script_id != 0 ? p_stats.script_path.get_data() : "[overflow]", "callback", callback,
				"calls", p_stats.calls, "total_usec", p_stats.total_usec, "max_usec", p_stats.max_usec);
	};
	for (const KeyValue<uint64_t, CallbackStats> &entry : group->callbacks) {
		publish(entry.key, entry.value);
	}
	if (group->overflow.calls != 0) {
		publish(0, group->overflow);
	}
}

GodotSceneProcessProfile::CallbackStats *GodotSceneProcessProfile::take_target(const Object *p_owner, const Resource &p_script, const StringName &p_method) {
	if (!group->target || group->target != p_owner || p_method != (group->physics ? SNAME("_physics_process") : SNAME("_process"))) {
		return nullptr;
	}
	// Consume this target so nested calls to either frame method cannot be counted again.
	group->target = nullptr;
	const uint64_t script_id = uint64_t(p_script.get_instance_id());
	if (CallbackStats *existing = group->callbacks.getptr(script_id)) {
		return existing;
	}
	constexpr int MAX_SCRIPT_BUCKETS = 128;
	if (group->callbacks.size() >= MAX_SCRIPT_BUCKETS) {
		return &group->overflow;
	}
	return &group->callbacks.insert(script_id, CallbackStats{ p_script.get_path().left(2048).utf8() })->value;
}

GodotManagedProcessProfile::GodotManagedProcessProfile(const Object *p_owner, const Resource &p_script, const StringName &p_method) {
	if (GodotSceneProcessProfile::active) {
		stats = GodotSceneProcessProfile::active->take_target(p_owner, p_script, p_method);
		if (stats) {
			started_usec = OS::get_singleton()->get_ticks_usec();
		}
	}
}

GodotManagedProcessProfile::~GodotManagedProcessProfile() {
	if (stats) {
		const uint64_t elapsed = OS::get_singleton()->get_ticks_usec() - started_usec;
		stats->calls++;
		stats->total_usec += elapsed;
		stats->max_usec = MAX(stats->max_usec, elapsed);
	}
}
#endif
