/**************************************************************************/
/*  jolt_job_system.cpp                                                   */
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

#include "jolt_job_system.h"

#include "core/debugger/engine_debugger.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/profiling/execution_detail_profile.h"
#include "servers/physics_3d/physics_server_3d_manager.h"

#include <Jolt/Physics/PhysicsSettings.h>

#ifdef GODOT_USE_PERFETTO
#include <optional>

struct GodotJoltJobDetail {
	CharString name;
	GodotExecutionContextIds ids;
	uint64_t generation = 0;
};

struct GodotJoltJobContextScope {
	GodotExecutionContextIds previous = godot_execution_context_get();
	explicit GodotJoltJobContextScope(GodotExecutionContextIds p_ids) {
		godot_execution_context_set(p_ids);
	}
	~GodotJoltJobContextScope() {
		godot_execution_context_set(previous);
	}
};
#endif

void JoltJobSystem::Job::_execute(void *p_user_data) {
	Job *job = static_cast<Job *>(p_user_data);

#ifdef DEBUG_ENABLED
	const uint64_t time_start = Time::get_singleton()->get_ticks_usec();
#endif

	{
#ifdef GODOT_USE_PERFETTO
		TRACE_EVENT("godot_jolt_jobs", "JoltJobSystem::Job::Execute", "queue_age_us",
				job->profiling_enqueued_usec > 0 && job->profiling_generation == godot_perfetto_capture_generation()
						? Time::get_singleton()->get_ticks_usec() - job->profiling_enqueued_usec : 0);
		std::optional<GodotJoltJobContextScope> context;
		const bool detail_active = job->execution_detail && job->execution_detail->generation == godot_perfetto_capture_generation();
		if (detail_active) {
			context.emplace(job->execution_detail->ids);
		}
		GodotProfileReservedExecutionDetail("Jolt job", job->execution_detail->name, detail_active, job->execution_detail->ids);
#endif
		job->Execute();
	}

#ifdef DEBUG_ENABLED
	const uint64_t time_end = Time::get_singleton()->get_ticks_usec();
	const uint64_t time_elapsed = time_end - time_start;

	timings_lock.lock();
	timings_by_job[job->name] += time_elapsed;
	timings_lock.unlock();
#endif

	job->Release();
}

JoltJobSystem::Job::Job(const char *p_name, JPH::ColorArg p_color, JPH::JobSystem *p_job_system, const JPH::JobSystem::JobFunction &p_job_function, JPH::uint32 p_dependency_count) :
		JPH::JobSystem::Job(p_name, p_color, p_job_system, p_job_function, p_dependency_count)
#ifdef DEBUG_ENABLED
		,
		name(p_name)
#endif
{
#ifdef GODOT_USE_PERFETTO
	// Reserve before copying: queued/cancelled jobs cannot exceed the explicit detail budget.
	if (godot_execution_detail_acquire(GodotExecutionDetailKind::JOB)) {
		execution_detail = std::make_unique<GodotJoltJobDetail>();
		execution_detail->name = (p_name ? String::utf8(p_name) : String("<unnamed>")).left(256).utf8();
		execution_detail->ids = godot_execution_context_get();
		execution_detail->generation = godot_perfetto_capture_generation();
	}
#endif
}

JoltJobSystem::Job::~Job() {
	if (task_id != -1) {
		GodotProfileExecutionZone("godot_jolt_jobs", "JoltJobSystem::wait_for_job_retirement");
		WorkerThreadPool::get_singleton()->wait_for_task_completion(task_id);
	}
}

void JoltJobSystem::Job::push_completed(Job *p_job) {
	Job *prev_head = nullptr;

	do {
		prev_head = completed_head.load(std::memory_order_relaxed);
		p_job->completed_next = prev_head;
	} while (!completed_head.compare_exchange_weak(prev_head, p_job, std::memory_order_release, std::memory_order_relaxed));
}

JoltJobSystem::Job *JoltJobSystem::Job::pop_completed() {
	Job *prev_head = nullptr;

	do {
		prev_head = completed_head.load(std::memory_order_relaxed);
		if (prev_head == nullptr) {
			return nullptr;
		}
	} while (!completed_head.compare_exchange_weak(prev_head, prev_head->completed_next, std::memory_order_acquire, std::memory_order_relaxed));

	return prev_head;
}

// Reuse one description across all tasks without looking up Jolt's job name.
static const String &jolt_task_name() {
	static const String name(PhysicsServer3DManager::JOLT_PHYSICS_NAME);
	return name;
}

void JoltJobSystem::Job::_retain_for_queue() {
#ifdef GODOT_USE_PERFETTO
	if (TRACE_EVENT_CATEGORY_ENABLED("godot_jolt_jobs")) {
		profiling_enqueued_usec = Time::get_singleton()->get_ticks_usec();
		profiling_generation = godot_perfetto_capture_generation();
	}
#endif
	AddRef();
}

void JoltJobSystem::Job::queue() {
	GodotProfileExecutionZone("godot_jolt_jobs", "JoltJobSystem::Job::queue");
	_retain_for_queue();
	task_id = WorkerThreadPool::get_singleton()->add_native_task(&_execute, this, true, jolt_task_name());
}

void JoltJobSystem::Job::queue_batch(JPH::JobSystem::Job **p_jobs, JPH::uint p_job_count) {
#ifdef GODOT_USE_PERFETTO
	TRACE_EVENT("godot_jolt_jobs", "JoltJobSystem::Job::queue_batch",
			"source file", __FILE__, "line number", __LINE__, "job_count", p_job_count);
#endif
	constexpr uint32_t inline_capacity = 32;
	WorkerThreadPool::NativeTaskSubmission inline_tasks[inline_capacity];
	LocalVector<WorkerThreadPool::NativeTaskSubmission> extra_tasks;
	WorkerThreadPool::NativeTaskSubmission *submissions = inline_tasks;
	if (p_job_count > inline_capacity) {
		extra_tasks.resize_uninitialized(p_job_count);
		submissions = extra_tasks.ptr();
	}
	for (JPH::uint i = 0; i < p_job_count; i++) {
		Job *job = static_cast<Job *>(p_jobs[i]);
		job->_retain_for_queue();
		submissions[i] = { job, &job->task_id };
	}
	WorkerThreadPool::get_singleton()->add_native_tasks(&_execute, { submissions, p_job_count }, true, jolt_task_name());
}

int JoltJobSystem::GetMaxConcurrency() const {
	return thread_count;
}

JPH::JobHandle JoltJobSystem::CreateJob(const char *p_name, JPH::ColorArg p_color, const JPH::JobSystem::JobFunction &p_job_function, JPH::uint32 p_dependency_count) {
	Job *job = nullptr;

	while (true) {
		JPH::uint32 job_index = jobs.ConstructObject(p_name, p_color, this, p_job_function, p_dependency_count);

		if (job_index != JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex) {
			job = &jobs.Get(job_index);
			break;
		}

		WARN_PRINT_ONCE("Jolt Physics job system exceeded the maximum number of jobs. This should not happen. Please report this. Waiting for jobs to become available...");

		OS::get_singleton()->delay_usec(100);

		_reclaim_jobs();
	}

	// This will increment the job's reference count, so must happen before we queue the job
	JPH::JobHandle job_handle(job);

	if (p_dependency_count == 0) {
		QueueJob(job);
	}

	return job_handle;
}

void JoltJobSystem::QueueJob(JPH::JobSystem::Job *p_job) {
	static_cast<Job *>(p_job)->queue();
}

void JoltJobSystem::QueueJobs(JPH::JobSystem::Job **p_jobs, JPH::uint p_job_count) {
	if (p_job_count == 1) {
		QueueJob(p_jobs[0]);
	} else if (p_job_count > 1) {
		Job::queue_batch(p_jobs, p_job_count);
	}
}

void JoltJobSystem::FreeJob(JPH::JobSystem::Job *p_job) {
	Job::push_completed(static_cast<Job *>(p_job));
}

void JoltJobSystem::_reclaim_jobs() {
	while (Job *job = Job::pop_completed()) {
		jobs.DestructObject(job);
	}
}

JoltJobSystem::JoltJobSystem() :
		JPH::JobSystemWithBarrier(JPH::cMaxPhysicsBarriers),
		thread_count(MAX(1, WorkerThreadPool::get_singleton()->get_thread_count())) {
	jobs.Init(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsJobs);
}

void JoltJobSystem::pre_step() {
	// Nothing to do.
}

void JoltJobSystem::post_step() {
	_reclaim_jobs();
}

#ifdef DEBUG_ENABLED

void JoltJobSystem::flush_timings() {
	const StringName profiler_name = SNAME("servers");

	EngineDebugger *engine_debugger = EngineDebugger::get_singleton();

	if (engine_debugger->is_profiling(profiler_name)) {
		Array timings;

		for (const KeyValue<const void *, uint64_t> &E : timings_by_job) {
			timings.push_back(static_cast<const char *>(E.key));
			timings.push_back(USEC_TO_SEC(E.value));
		}

		timings.push_front("physics_3d");

		engine_debugger->profiler_add_frame_data(profiler_name, timings);
	}

	for (KeyValue<const void *, uint64_t> &E : timings_by_job) {
		E.value = 0;
	}
}

#endif
