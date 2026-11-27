/**************************************************************************/
/*  perfetto_capture.cpp                                                  */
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

#include "perfetto_capture.h"

#include "core/profiling/profiling.gen.h"

#if defined(GODOT_USE_PERFETTO) && defined(WINDOWS_ENABLED)

#include "core/profiling/profiling.h"
#include "core/profiling/execution_detail_profile.h"

#include <windows.h>

#include <cerrno>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <memory>
#include <mutex>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace {

constexpr auto OPERATION_TIMEOUT = std::chrono::seconds(10);
constexpr uint32_t PRODUCER_SHMEM_HINT_KIB = 32 * 1024;

struct Capture {
	std::mutex mutex;
	std::condition_variable changed;
	GodotPerfettoStatus status;
	std::wstring output_path;
	std::wstring status_path;
	uint32_t execution_categories = GODOT_EXECUTION_DEFAULT_CATEGORIES;
	uint32_t base_categories = GODOT_CAPTURE_ALL_BASE_CATEGORIES;
	bool started = false;
	bool stopped = false;
	bool stop_requested = false;
	bool flush_done = false;
	bool stats_done = false;
	bool accept_sdk_callbacks = true;
};

// API calls are serialized; SDK callbacks only take Capture::mutex. Only the
// owner worker uses or destroys the session. In particular, no SDK callback
// calls a blocking SDK method, joins a thread, or destroys a tracing session.
std::mutex api_mutex;
std::shared_ptr<Capture> capture;
std::thread capture_thread;
bool initialized = false;
bool shut_down = false;
std::atomic<uint64_t> capture_generation{ 0 };
std::atomic<uint32_t> base_category_mask{ GODOT_CAPTURE_ALL_BASE_CATEGORIES };

std::wstring to_wide(const std::string &p_text) {
	if (p_text.empty()) {
		return {};
	}
	int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p_text.c_str(), -1, nullptr, 0);
	if (count == 0) {
		return {};
	}
	std::vector<wchar_t> wide(count);
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p_text.c_str(), -1, wide.data(), count)) {
		return {};
	}
	return wide.data();
}

std::string to_utf8(const std::wstring &p_text) {
	if (p_text.empty()) {
		return {};
	}
	int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p_text.c_str(), -1, nullptr, 0, nullptr, nullptr);
	if (count == 0) {
		return {};
	}
	std::vector<char> utf8(count);
	WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p_text.c_str(), -1, utf8.data(), count, nullptr, nullptr);
	return utf8.data();
}

std::string environment(const wchar_t *p_name) {
	DWORD count = GetEnvironmentVariableW(p_name, nullptr, 0);
	if (count == 0) {
		return {};
	}
	std::vector<wchar_t> value(count);
	DWORD written = GetEnvironmentVariableW(p_name, value.data(), count);
	if (written == 0 || written >= count) {
		return {};
	}
	return to_utf8(value.data());
}

bool environment_uint(const wchar_t *p_name, uint32_t p_default, uint32_t &r_value) {
	std::string value = environment(p_name);
	if (value.empty()) {
		r_value = p_default;
		return true;
	}
	uint64_t parsed = 0;
	for (char c : value) {
		if (c < '0' || c > '9' || parsed > UINT32_MAX / 10ULL) {
			return false;
		}
		parsed = parsed * 10 + uint32_t(c - '0');
		if (parsed > UINT32_MAX) {
			return false;
		}
	}
	r_value = uint32_t(parsed);
	return true;
}

bool environment_categories(const wchar_t *p_name, uint32_t p_count, const char *(*p_name_at)(uint32_t), uint32_t &r_mask) {
	const std::string value = environment(p_name);
	if (value.empty()) {
		return true;
	}
	r_mask = 0;
	if (value == "-") {
		return true;
	}
	std::istringstream fields(value);
	std::string category;
	while (std::getline(fields, category, ',')) {
		uint32_t index = 0;
		while (index < p_count && category != p_name_at(index)) {
			index++;
		}
		if (index == p_count || (r_mask & (1u << index)) != 0) {
			return false;
		}
		r_mask |= 1u << index;
	}
	return value.back() != ',';
}

std::wstring full_path(const std::string &p_path) {
	std::wstring wide = to_wide(p_path);
	if (wide.empty()) {
		return {};
	}
	DWORD count = GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
	if (count == 0) {
		return {};
	}
	std::vector<wchar_t> absolute(count);
	DWORD written = GetFullPathNameW(wide.c_str(), count, absolute.data(), nullptr);
	if (written == 0 || written >= count) {
		return {};
	}
	return absolute.data();
}

uint64_t qpc_now() {
	LARGE_INTEGER counter;
	QueryPerformanceCounter(&counter);
	return uint64_t(counter.QuadPart);
}

std::string json_string(const std::string &p_string) {
	std::ostringstream stream;
	stream << '"';
	for (unsigned char c : p_string) {
		switch (c) {
			case '"': stream << "\\\""; break;
			case '\\': stream << "\\\\"; break;
			case '\n': stream << "\\n"; break;
			case '\r': stream << "\\r"; break;
			case '\t': stream << "\\t"; break;
			default:
				if (c < 0x20) {
					char escaped[7];
					snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(c));
					stream << escaped;
				} else {
					stream << char(c);
				}
		}
	}
	stream << '"';
	return stream.str();
}

std::string status_json(const GodotPerfettoStatus &p_status) {
	std::ostringstream json;
	json << std::boolalpha << "{\n  \"schemaVersion\": 1,\n  \"backend\": \"perfetto\",\n  \"sdk_version\": \"59.1\"";
	json << ",\n  \"producer_shmem_hint_kib\": " << PRODUCER_SHMEM_HINT_KIB;
#define STATUS_FIELD(m_field) json << ",\n  \"" #m_field "\": " << p_status.m_field
#define STATUS_STRING(m_field) json << ",\n  \"" #m_field "\": " << json_string(p_status.m_field)
	STATUS_FIELD(available);
	STATUS_FIELD(running);
	STATUS_FIELD(finished);
	STATUS_STRING(state);
	STATUS_STRING(stop_reason);
	STATUS_STRING(error);
	STATUS_STRING(status_write_error);
	STATUS_STRING(output_path);
	STATUS_STRING(status_path);
	STATUS_FIELD(pid);
	STATUS_FIELD(duration_seconds);
	STATUS_FIELD(buffer_mib);
	STATUS_FIELD(max_file_bytes);
	STATUS_FIELD(file_bytes);
	STATUS_FIELD(flush_attempted);
	STATUS_FIELD(flush_succeeded);
	STATUS_FIELD(stats_available);
	STATUS_FIELD(duration_satisfied);
	STATUS_FIELD(data_loss);
	STATUS_FIELD(service_counts_are_cumulative);
	STATUS_FIELD(bytes_overwritten);
	STATUS_FIELD(chunks_overwritten);
	STATUS_FIELD(chunks_discarded);
	STATUS_FIELD(trace_writer_packet_loss);
	STATUS_FIELD(oversized_packets_dropped);
	STATUS_FIELD(service_chunks_discarded);
	STATUS_FIELD(invalid_packets);
	STATUS_FIELD(patches_discarded);
	STATUS_FIELD(flushes_failed);
	STATUS_FIELD(final_flush_outcome);
	STATUS_FIELD(start_trace_ns);
	STATUS_FIELD(end_trace_ns);
	STATUS_FIELD(start_qpc_ticks);
	STATUS_FIELD(end_qpc_ticks);
	STATUS_FIELD(qpc_frequency);
	STATUS_FIELD(trace_clock_id);
#undef STATUS_STRING
#undef STATUS_FIELD
	json << "\n}\n";
	return json.str();
}

bool write_status_snapshot(const std::wstring &p_path, const GodotPerfettoStatus &p_status, std::string &r_error) {
	if (p_path.empty()) {
		return false;
	}
	std::string json = status_json(p_status);
	std::wstring temporary = p_path + L".tmp." + std::to_wstring(GetCurrentProcessId());
	HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	DWORD failure = file == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
	if (file != INVALID_HANDLE_VALUE) {
		DWORD written = 0;
		if (!WriteFile(file, json.data(), DWORD(json.size()), &written, nullptr) || written != json.size() || !FlushFileBuffers(file)) {
			failure = GetLastError();
			if (failure == ERROR_SUCCESS) {
				failure = ERROR_WRITE_FAULT;
			}
		}
		if (!CloseHandle(file) && failure == ERROR_SUCCESS) {
			failure = GetLastError();
		}
	}
	if (failure == ERROR_SUCCESS && !MoveFileExW(temporary.c_str(), p_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		failure = GetLastError();
	}
	if (failure != ERROR_SUCCESS) {
		DeleteFileW(temporary.c_str());
		r_error = "Writing status failed with Win32 error " + std::to_string(failure);
		fprintf(stderr, "SAMP Perfetto: %s\n", r_error.c_str());
		return false;
	}
	return true;
}

bool write_status(const std::shared_ptr<Capture> &p_capture) {
	GodotPerfettoStatus status;
	{
		std::lock_guard<std::mutex> lock(p_capture->mutex);
		status = p_capture->status;
	}
	std::string error;
	if (write_status_snapshot(p_capture->status_path, status, error)) {
		return true;
	}
	std::lock_guard<std::mutex> lock(p_capture->mutex);
	p_capture->status.status_write_error = std::move(error);
	return false;
}

void set_error(const std::shared_ptr<Capture> &p_capture, const std::string &p_error) {
	std::lock_guard<std::mutex> lock(p_capture->mutex);
	if (p_capture->status.error.empty()) {
		p_capture->status.error = p_error;
	}
	p_capture->changed.notify_all();
}

void update_file_size(const std::shared_ptr<Capture> &p_capture, int p_fd) {
	// Setup duplicates this descriptor. CRT _filelengthi64 seeks the shared
	// Windows file position and can rewind the SDK writer between packet writes.
	// Query the handle metadata without changing that position.
	LARGE_INTEGER length;
	if (!GetFileSizeEx(reinterpret_cast<HANDLE>(_get_osfhandle(p_fd)), &length)) {
		const DWORD error = GetLastError();
		set_error(p_capture, "Cannot read output size (Win32 error " + std::to_string(error) + ").");
		return;
	}
	std::lock_guard<std::mutex> lock(p_capture->mutex);
	p_capture->status.file_bytes = uint64_t(length.QuadPart);
}

void collect_stats(const std::shared_ptr<Capture> &p_capture, perfetto::TracingSession &p_session) {
	std::weak_ptr<Capture> weak = p_capture;
	p_session.GetTraceStats([weak](perfetto::TracingSession::GetTraceStatsCallbackArgs p_args) {
		if (std::shared_ptr<Capture> active = weak.lock()) {
			perfetto::protos::gen::TraceStats stats;
			bool available = p_args.success && stats.ParseFromArray(p_args.trace_stats_data.data(), p_args.trace_stats_data.size());
			std::lock_guard<std::mutex> lock(active->mutex);
			if (!active->accept_sdk_callbacks) {
				return;
			}
			active->status.stats_available = available;
			if (available) {
				for (const auto &buffer : stats.buffer_stats()) {
					active->status.bytes_overwritten += buffer.bytes_overwritten();
					active->status.chunks_overwritten += buffer.chunks_overwritten();
					active->status.chunks_discarded += buffer.chunks_discarded();
					active->status.trace_writer_packet_loss += buffer.trace_writer_packet_loss();
					active->status.oversized_packets_dropped += buffer.oversized_packets_dropped();
				}
				active->status.service_chunks_discarded = stats.chunks_discarded();
				active->status.invalid_packets = stats.invalid_packets();
				active->status.patches_discarded = stats.patches_discarded();
				active->status.flushes_failed = stats.flushes_failed();
				active->status.final_flush_outcome = int32_t(stats.final_flush_outcome());
			}
			active->stats_done = true;
			active->changed.notify_all();
		}
	});
	std::unique_lock<std::mutex> lock(p_capture->mutex);
	p_capture->changed.wait_for(lock, OPERATION_TIMEOUT, [&]() { return p_capture->stats_done; });
}

void run_capture(const std::shared_ptr<Capture> &p_capture) {
	int fd = _wopen(p_capture->output_path.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
	if (fd < 0) {
		set_error(p_capture, "Cannot create output file exclusively (errno " + std::to_string(errno) + ").");
	} else {
		GodotPerfettoStatus settings;
		{
			std::lock_guard<std::mutex> lock(p_capture->mutex);
			settings = p_capture->status;
		}
		perfetto::TraceConfig config;
		config.add_buffers()->set_size_kb(settings.buffer_mib * 1024);
		config.set_duration_ms(settings.duration_seconds * 1000);
		config.set_write_into_file(true);
		config.set_file_write_period_ms(1000);
		config.set_max_file_size_bytes(settings.max_file_bytes);
		config.set_flush_timeout_ms(5000);
		config.set_data_source_stop_timeout_ms(5000);
		perfetto::protos::gen::TrackEventConfig track_config;
		track_config.add_disabled_categories("*");
		for (uint32_t index = 0; index < GODOT_CAPTURE_BASE_CATEGORY_COUNT; index++) {
			if ((p_capture->base_categories & (1u << index)) != 0) {
				track_config.add_enabled_categories(godot_capture_base_category_name(index));
			}
		}
		for (uint32_t index = 0; index < GODOT_EXECUTION_CATEGORY_COUNT; index++) {
			if ((p_capture->execution_categories & (1u << index)) != 0) {
				track_config.add_enabled_categories(godot_execution_category_name(index));
			}
		}
		auto *source = config.add_data_sources()->mutable_config();
		source->set_name("track_event");
		source->set_track_event_config_raw(track_config.SerializeAsString());

		std::unique_ptr<perfetto::TracingSession> session = perfetto::Tracing::NewTrace(perfetto::kInProcessBackend);
		std::weak_ptr<Capture> weak = p_capture;
		session->SetOnStartCallback([weak]() {
			if (std::shared_ptr<Capture> active = weak.lock()) {
				std::lock_guard<std::mutex> lock(active->mutex);
				if (!active->accept_sdk_callbacks) {
					return;
				}
				active->started = true;
				active->status.start_qpc_ticks = qpc_now();
				active->status.start_trace_ns = perfetto::TrackEvent::GetTraceTimeNs();
				active->changed.notify_all();
			}
		});
		session->SetOnStopCallback([weak]() {
			if (std::shared_ptr<Capture> active = weak.lock()) {
				std::lock_guard<std::mutex> lock(active->mutex);
				if (!active->accept_sdk_callbacks) {
					return;
				}
				active->stopped = true;
				active->status.running = false;
				active->status.end_qpc_ticks = qpc_now();
				active->status.end_trace_ns = perfetto::TrackEvent::GetTraceTimeNs();
				active->changed.notify_all();
			}
		});
		session->SetOnErrorCallback([weak](perfetto::TracingError p_error) {
			if (std::shared_ptr<Capture> active = weak.lock()) {
				std::lock_guard<std::mutex> lock(active->mutex);
				if (active->accept_sdk_callbacks) {
					if (active->status.error.empty()) {
						active->status.error = p_error.message;
					}
					active->changed.notify_all();
				}
			}
		});
		session->Setup(config, fd); // SDK duplicates fd; we retain ours until final accounting.
		session->Start();
		{
			std::unique_lock<std::mutex> lock(p_capture->mutex);
			if (!p_capture->changed.wait_for(lock, OPERATION_TIMEOUT, [&]() { return p_capture->started || p_capture->stopped || !p_capture->status.error.empty(); })) {
				p_capture->status.error = "Timed out waiting for Perfetto to start.";
			}
			if (p_capture->started && !p_capture->stopped && p_capture->status.error.empty()) {
				p_capture->status.state = "running";
				p_capture->status.running = true;
			}
			p_capture->changed.notify_all();
		}
		write_status(p_capture);
		{
			std::unique_lock<std::mutex> lock(p_capture->mutex);
			while (p_capture->started && !p_capture->stopped && !p_capture->stop_requested && p_capture->status.error.empty()) {
				p_capture->changed.wait_for(lock, std::chrono::seconds(1));
				lock.unlock();
				update_file_size(p_capture, fd);
				if (!write_status(p_capture)) {
					set_error(p_capture, "Cannot publish capture status.");
				}
				lock.lock();
			}
		}
		bool needs_stop;
		bool can_flush;
		{
			std::lock_guard<std::mutex> lock(p_capture->mutex);
			needs_stop = !p_capture->stopped;
			can_flush = needs_stop && p_capture->started && p_capture->status.error.empty();
		}
		if (can_flush) {
			{
				std::lock_guard<std::mutex> lock(p_capture->mutex);
				p_capture->status.flush_attempted = true;
			}
			session->Flush([weak](bool p_success) {
				if (std::shared_ptr<Capture> active = weak.lock()) {
					std::lock_guard<std::mutex> lock(active->mutex);
					if (!active->accept_sdk_callbacks) {
						return;
					}
					active->status.flush_succeeded = p_success;
					active->flush_done = true;
					active->changed.notify_all();
				}
			}, 5000);
			std::unique_lock<std::mutex> lock(p_capture->mutex);
			p_capture->changed.wait_for(lock, OPERATION_TIMEOUT, [&]() { return p_capture->flush_done || p_capture->stopped; });
		}
		if (needs_stop) {
			session->Stop();
			std::unique_lock<std::mutex> lock(p_capture->mutex);
			if (!p_capture->changed.wait_for(lock, OPERATION_TIMEOUT, [&]() { return p_capture->stopped; }) && p_capture->status.error.empty()) {
				p_capture->status.error = "Timed out waiting for Perfetto to stop.";
			}
		}
		bool has_stats;
		{
			std::lock_guard<std::mutex> lock(p_capture->mutex);
			has_stats = p_capture->started && p_capture->stopped;
		}
		if (has_stats) {
			collect_stats(p_capture, *session);
		}
		{
			std::lock_guard<std::mutex> lock(p_capture->mutex);
			p_capture->accept_sdk_callbacks = false;
		}
		// SDK destruction disconnects the consumer and may notify its error
		// callback. That expected teardown is not a failed capture.
		session->SetOnErrorCallback({});
		session->SetOnStartCallback({});
		session->SetOnStopCallback({});
		session.reset();
		if (_commit(fd) != 0) {
			set_error(p_capture, "Committing the output file failed (errno " + std::to_string(errno) + ").");
		}
		update_file_size(p_capture, fd);
		if (_close(fd) != 0) {
			set_error(p_capture, "Closing the output file failed (errno " + std::to_string(errno) + ").");
		}
	}
	GodotPerfettoStatus status;
	{
		std::lock_guard<std::mutex> lock(p_capture->mutex);
		status = p_capture->status;
		if (status.stop_reason.empty()) {
			// The SDK callback reports stop completion, not its cause. Do not
			// infer duration vs file-size vs service I/O failure from file size.
			status.stop_reason = "automatic";
		}
		if (status.error.empty() && status.file_bytes == 0) {
			status.error = "Perfetto produced an empty output file.";
		}
		p_capture->status.running = false;
		p_capture->stopped = true;
		p_capture->status.state = "stopping";
		status.running = false;
		uint64_t elapsed_ns = status.end_trace_ns >= status.start_trace_ns ? status.end_trace_ns - status.start_trace_ns : 0;
		// The configured duration starts before the data-source start ack; allow
		// 100ms for that handshake when reporting whether the window was covered.
		status.duration_satisfied = elapsed_ns + 100000000ULL >= uint64_t(status.duration_seconds) * 1000000000ULL;
		// Perfetto 59.1 service-level discarded chunks/patches are cumulative,
		// including late traffic from retired sessions. Keep them as diagnostics.
		status.data_loss = status.bytes_overwritten || status.chunks_overwritten || status.chunks_discarded || status.trace_writer_packet_loss || status.oversized_packets_dropped || status.invalid_packets;
		if (!status.error.empty()) {
			status.state = "failed";
		} else if (status.data_loss || !status.stats_available || status.flushes_failed
				|| (status.flush_attempted ? !status.flush_succeeded : status.final_flush_outcome != int32_t(perfetto::protos::gen::TraceStats::FINAL_FLUSH_SUCCEEDED))) {
			status.state = "partial";
		} else if (status.stop_reason == "automatic" && !status.duration_satisfied) {
			status.state = "limited";
		} else {
			status.state = "completed";
		}
		status.finished = true;
	}
	capture_generation.fetch_add(1, std::memory_order_release);
	// Polling returns a terminal result only once its sidecar is finalized
	// or we have a concrete error publishing it.
	std::string write_error;
	if (!write_status_snapshot(p_capture->status_path, status, write_error)) {
		status.status_write_error = std::move(write_error);
		if (status.error.empty()) {
			status.error = "Cannot publish final capture status.";
			status.state = "failed";
		}
	}
	{
		std::lock_guard<std::mutex> lock(p_capture->mutex);
		p_capture->status = std::move(status);
		p_capture->changed.notify_all();
	}
}

void request_stop_locked(const char *p_reason) {
	if (!capture) {
		return;
	}
	std::lock_guard<std::mutex> lock(capture->mutex);
	if (!capture->stopped && !capture->status.finished && !capture->stop_requested) {
		capture->stop_requested = true;
		capture->status.state = "stopping";
		capture->status.stop_reason = p_reason;
		capture->changed.notify_all();
	}
}

} // namespace

const char *godot_capture_base_category_name(uint32_t p_index) {
	static constexpr const char *names[] = { "godot", "godot_scripting", "samp" };
	return p_index < GODOT_CAPTURE_BASE_CATEGORY_COUNT ? names[p_index] : nullptr;
}

uint32_t godot_capture_base_category_mask() {
	return base_category_mask.load(std::memory_order_relaxed);
}

void godot_capture_configure_base_categories(uint32_t p_mask) {
	base_category_mask.store(p_mask & GODOT_CAPTURE_ALL_BASE_CATEGORIES, std::memory_order_relaxed);
}

void godot_perfetto_initialize() {
	{
		std::lock_guard<std::mutex> lock(api_mutex);
		if (initialized || shut_down) {
			return;
		}
		perfetto::TracingInitArgs args;
		args.backends = perfetto::kInProcessBackend;
		// Absorb producer bursts without stalling gameplay; consumer storage is separate.
		args.shmem_size_hint_kb = PRODUCER_SHMEM_HINT_KIB;
		perfetto::Tracing::Initialize(args);
		perfetto::TrackEvent::Register();
		initialized = true;
	}
	std::string output = environment(L"SAMP_PERFETTO_OUTPUT");
	if (!output.empty()) {
		uint32_t duration = 30;
		uint32_t buffer = 256;
		uint32_t max_file = 512;
		bool valid = environment_uint(L"SAMP_PERFETTO_DURATION_SECONDS", 30, duration) && environment_uint(L"SAMP_PERFETTO_BUFFER_MIB", 256, buffer) && environment_uint(L"SAMP_PERFETTO_MAX_FILE_MIB", 512, max_file);
		uint32_t execution_categories = GODOT_EXECUTION_DEFAULT_CATEGORIES;
		uint32_t base_categories = GODOT_CAPTURE_ALL_BASE_CATEGORIES;
		const bool categories_valid = environment_categories(L"SAMP_PERFETTO_CATEGORIES", GODOT_EXECUTION_CATEGORY_COUNT, godot_execution_category_name, execution_categories)
				&& environment_categories(L"SAMP_PERFETTO_BASE_CATEGORIES", GODOT_CAPTURE_BASE_CATEGORY_COUNT, godot_capture_base_category_name, base_categories);
		if (categories_valid) {
			godot_execution_category_configure(execution_categories);
			godot_capture_configure_base_categories(base_categories);
		} else {
			fprintf(stderr, "SAMP Perfetto: invalid startup capture categories.\n");
		}
		std::string status = environment(L"SAMP_PERFETTO_STATUS_FILE");
		// Zero is rejected by the same validation as an out-of-range value.
		godot_perfetto_start_capture(output.c_str(), valid && categories_valid ? duration : 0, buffer, max_file, status.c_str());
	}
}

bool godot_perfetto_start_capture(const char *p_output_path, uint32_t p_duration_seconds, uint32_t p_buffer_mib, uint32_t p_max_file_mib, const char *p_status_path) {
	std::lock_guard<std::mutex> api_lock(api_mutex);
	if (capture) {
		std::lock_guard<std::mutex> lock(capture->mutex);
		if (!capture->status.finished) {
			return false; // Do not replace or stop a capture owned by another caller.
		}
	}
	if (capture_thread.joinable()) {
		capture_thread.join();
	}
	capture = std::make_shared<Capture>();
	capture->execution_categories = godot_execution_category_mask();
	capture->base_categories = godot_capture_base_category_mask();
	capture->status.service_counts_are_cumulative = true;
	capture->status.available = initialized && !shut_down;
	capture->status.state = "starting";
	capture->status.finished = false;
	capture->status.pid = GetCurrentProcessId();
	capture->status.duration_seconds = p_duration_seconds;
	capture->status.buffer_mib = p_buffer_mib;
	capture->status.max_file_bytes = uint64_t(p_max_file_mib) * 1024 * 1024;
	capture->status.trace_clock_id = uint32_t(perfetto::TrackEvent::GetTraceClockId());
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	capture->status.qpc_frequency = uint64_t(frequency.QuadPart);
	capture->output_path = full_path(p_output_path ? p_output_path : "");
	capture->status_path = full_path(p_status_path && *p_status_path ? p_status_path : (std::string(p_output_path ? p_output_path : "") + ".status.json"));
	capture->status.output_path = to_utf8(capture->output_path);
	capture->status.status_path = to_utf8(capture->status_path);
	if (!capture->status.available) {
		capture->status.error = "Windows in-process Perfetto has not been initialized or was shut down.";
	} else if (p_duration_seconds < 1 || p_duration_seconds > 600 || p_buffer_mib < 1 || p_buffer_mib > 1024 || p_max_file_mib < 1 || p_max_file_mib > 16384) {
		capture->status.error = "Invalid limits: duration must be 1..600 seconds, buffer 1..1024 MiB, file 1..16384 MiB.";
	} else if (capture->output_path.empty() || capture->status_path.empty() || _wcsicmp(capture->output_path.c_str(), capture->status_path.c_str()) == 0) {
		capture->status.error = "Output and status must be valid, distinct file paths.";
	}
	if (!capture->status.error.empty()) {
		capture->status.state = "failed";
		capture->status.finished = true;
		fprintf(stderr, "SAMP Perfetto: %s\n", capture->status.error.c_str());
		write_status(capture);
		return false;
	}
	if (!write_status(capture)) {
		capture->status.error = "Cannot publish initial capture status.";
		capture->status.state = "failed";
		capture->status.finished = true;
		return false;
	}
	capture_generation.fetch_add(1, std::memory_order_release);
	capture_thread = std::thread(run_capture, capture);
	std::unique_lock<std::mutex> lock(capture->mutex);
	capture->changed.wait(lock, []() { return capture->status.running || capture->status.finished; });
	return capture->status.running;
}

void godot_perfetto_stop_capture(const char *p_reason) {
	std::lock_guard<std::mutex> lock(api_mutex);
	request_stop_locked(p_reason ? p_reason : "requested");
}

GodotPerfettoStatus godot_perfetto_get_status() {
	std::lock_guard<std::mutex> api_lock(api_mutex);
	if (!capture) {
		GodotPerfettoStatus status;
		status.available = initialized && !shut_down;
		status.state = status.available ? "idle" : "unavailable";
		return status;
	}
	std::lock_guard<std::mutex> lock(capture->mutex);
	return capture->status;
}

uint64_t godot_perfetto_capture_generation() {
	return capture_generation.load(std::memory_order_acquire);
}

void godot_perfetto_shutdown() {
	std::lock_guard<std::mutex> lock(api_mutex);
	request_stop_locked("process_shutdown");
	if (capture_thread.joinable()) {
		capture_thread.join();
	}
	if (initialized && !shut_down) {
		// Called by the Windows entry-point scope after OS destruction, when
		// engine worker threads and all instrumentation have finished.
		perfetto::Tracing::Shutdown();
		shut_down = true;
		initialized = false;
	}
}

#else

void godot_perfetto_initialize() {
}

void godot_perfetto_shutdown() {
}

bool godot_perfetto_start_capture(const char *, uint32_t, uint32_t, uint32_t, const char *) {
	return false;
}

void godot_perfetto_stop_capture(const char *) {
}

GodotPerfettoStatus godot_perfetto_get_status() {
	GodotPerfettoStatus status;
	status.error = "In-process capture requires a Windows engine built with profiler=perfetto.";
	return status;
}

uint64_t godot_perfetto_capture_generation() {
	return 0;
}

#endif
