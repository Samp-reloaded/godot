/**************************************************************************/
/*  execution_detail_profile.h                                            */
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

#include "core/profiling/profiling.h"

#ifdef GODOT_USE_PERFETTO
#include "core/profiling/perfetto_capture.h"
#include "core/string/ustring.h"

class Object;
class Resource;

enum class GodotExecutionDetailKind { MANAGED, NODE, QUERY, JOB, IO };
constexpr uint32_t GODOT_EXECUTION_CATEGORY_COUNT = 17;
constexpr uint32_t GODOT_EXECUTION_ALL_CATEGORIES = (1u << GODOT_EXECUTION_CATEGORY_COUNT) - 1;
// GPU timestamps add dependencies to the RD command graph. Keep them opt-in.
constexpr uint32_t GODOT_EXECUTION_DEFAULT_CATEGORIES = GODOT_EXECUTION_ALL_CATEGORIES & ~((1u << 15) | (1u << 16));
const char *godot_execution_category_name(uint32_t p_index);
uint32_t godot_execution_category_mask();
void godot_execution_category_configure(uint32_t p_mask);
struct GodotExecutionContextIds {
	uint64_t marker_id = 0;
	uint64_t stage_id = 0;
	uint64_t source_id = 0;
	uint64_t task_id = 0;
	uint64_t operation_id = 0;
};

uint32_t godot_execution_detail_limit();
uint32_t godot_execution_detail_remaining();
bool godot_execution_detail_enabled(GodotExecutionDetailKind p_kind);
bool godot_execution_detail_configure(uint32_t p_limit, bool p_managed, bool p_nodes, bool p_queries, bool p_jobs, bool p_io);
bool godot_execution_detail_acquire(GodotExecutionDetailKind p_kind);
GodotExecutionContextIds godot_execution_context_get();
void godot_execution_context_set(GodotExecutionContextIds p_ids);
CharString godot_execution_detail_snapshot(const Object *p_owner, const Resource *p_script, const StringName &p_method, int p_notification);

struct GodotFrameSample {
	uint64_t iteration_id = 0;
	uint64_t interval_ns = 0;
	uint64_t iteration_ns = 0;
	uint64_t physics_steps_requested = 0;
	uint64_t physics_steps_executed = 0;
	uint64_t render_submission_id = 0;

	// Inclusive main-thread elapsed time in selected phases. These do not
	// cover the full iteration and can include waits or time off CPU.
	uint64_t physics_ns = 0;
	uint64_t process_ns = 0;
	uint64_t render_sync_ns = 0;
	uint64_t frame_delay_ns = 0;
	bool phase_timings_captured = false;
};

GodotFrameSample godot_profile_get_frame_sample();
void godot_profile_publish_frame_sample(const GodotFrameSample &p_sample);
uint64_t godot_profile_next_operation_id();
uint64_t godot_profile_render_submission();
void godot_profile_set_render_submission(uint64_t p_id);

class GodotProfileRenderSubmission {
	uint64_t previous;

public:
	explicit GodotProfileRenderSubmission(uint64_t p_id) :
			previous(godot_profile_render_submission()) {
		godot_profile_set_render_submission(p_id);
	}
	~GodotProfileRenderSubmission() { godot_profile_set_render_submission(previous); }
};

#define GodotProfileExecutionZone(m_category, m_name) TRACE_EVENT(m_category, m_name, "source file", __FILE__, "line number", __LINE__)
#define GodotProfileExecutionBytes(m_category, m_name, m_bytes) TRACE_EVENT(m_category, m_name, "bytes", m_bytes, "source file", __FILE__, "line number", __LINE__)

struct GodotExecutionDetailEnder {
	bool started;
	uint64_t generation;
	~GodotExecutionDetailEnder() {
		if (started && generation == godot_perfetto_capture_generation()) {
			TRACE_EVENT_END("godot_execution_detail");
		}
	}
};

struct GodotLargeIOEnder {
	bool started;
	uint64_t generation;
	~GodotLargeIOEnder() {
		if (started && generation == godot_perfetto_capture_generation()) {
			TRACE_EVENT_END("godot_io");
		}
	}
};

// Small scalar/variant reads stay uninstrumented. No strings or counters are built per small call.
#define GodotProfileLargeIO(m_name, m_length) \
	const bool __godot_large_io_active = (m_length) >= 64 * 1024 && TRACE_EVENT_CATEGORY_ENABLED("godot_io"); \
	const uint64_t __godot_large_io_generation = __godot_large_io_active ? godot_perfetto_capture_generation() : 0; \
	if (__godot_large_io_active) { \
		TRACE_EVENT_BEGIN("godot_io", m_name, "requested_bytes", m_length, "source file", __FILE__, "line number", __LINE__); \
	} \
	GodotLargeIOEnder __godot_large_io_ender{ __godot_large_io_active, __godot_large_io_generation }

// Text expressions run only after a budget slot is reserved. Keep one detail per scope.
// Perfetto copies annotation text synchronously; owned text also survives until the matching end.
#define GodotProfileReservedExecutionDetail(m_name, m_text, m_reserved, m_ids) \
	const bool __godot_execution_detail_active = m_reserved; \
	const uint64_t __godot_execution_detail_generation = __godot_execution_detail_active ? godot_perfetto_capture_generation() : 0; \
	CharString __godot_execution_detail_text; \
	if (__godot_execution_detail_active) { \
		__godot_execution_detail_text = m_text; \
		const GodotExecutionContextIds __godot_execution_detail_ids = m_ids; \
		TRACE_EVENT_BEGIN("godot_execution_detail", m_name, "detail", __godot_execution_detail_text.get_data(), \
				"marker_id", __godot_execution_detail_ids.marker_id, "stage_id", __godot_execution_detail_ids.stage_id, \
				"source_id", __godot_execution_detail_ids.source_id, "task_id", __godot_execution_detail_ids.task_id, \
				"operation_id", __godot_execution_detail_ids.operation_id, "source file", __FILE__, "line number", __LINE__); \
	} \
	GodotExecutionDetailEnder __godot_execution_detail_ender{ __godot_execution_detail_active, __godot_execution_detail_generation }

#define GodotProfileExecutionDetail(m_kind, m_name, m_text) \
	GodotProfileReservedExecutionDetail(m_name, m_text, godot_execution_detail_acquire(m_kind), godot_execution_context_get())

#define GodotProfileManagedDetail(m_owner, m_script, m_method, m_notification) \
	GodotProfileExecutionDetail(GodotExecutionDetailKind::MANAGED, "Managed callback", godot_execution_detail_snapshot(m_owner, m_script, m_method, m_notification))
#else
// Profiler=none and the legacy Tracy backend do not evaluate new detail/aggregate arguments.
#define GodotProfileExecutionZone(m_category, m_name)
#define GodotProfileExecutionBytes(m_category, m_name, m_bytes)
#define GodotProfileExecutionDetail(m_kind, m_name, m_text)
#define GodotProfileReservedExecutionDetail(m_name, m_text, m_reserved, m_ids)
#define GodotProfileManagedDetail(m_owner, m_script, m_method, m_notification)
#define GodotProfileLargeIO(m_name, m_length)
#endif
