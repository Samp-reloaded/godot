/**************************************************************************/
/*  perfetto_capture.h                                                    */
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

#include <cstdint>
#include <string>

// No Godot objects are used here: capture starts before Main::setup and finishes
// after OS teardown. Paths are UTF-8, including when supplied by the environment.
struct GodotPerfettoStatus {
	bool available = false;
	bool running = false;
	bool finished = true;
	bool flush_attempted = false;
	bool flush_succeeded = false;
	bool stats_available = false;
	bool duration_satisfied = false;
	bool data_loss = false;
	bool service_counts_are_cumulative = false;
	std::string state = "unavailable";
	std::string stop_reason;
	std::string error;
	std::string status_write_error;
	std::string output_path;
	std::string status_path;
	uint32_t pid = 0;
	uint32_t duration_seconds = 30;
	uint32_t buffer_mib = 256;
	uint64_t max_file_bytes = 512ULL * 1024 * 1024;
	uint64_t file_bytes = 0;
	uint64_t bytes_overwritten = 0;
	uint64_t chunks_overwritten = 0;
	uint64_t chunks_discarded = 0;
	uint64_t trace_writer_packet_loss = 0;
	uint64_t oversized_packets_dropped = 0;
	uint64_t service_chunks_discarded = 0;
	uint64_t invalid_packets = 0;
	uint64_t patches_discarded = 0;
	uint64_t flushes_failed = 0;
	int32_t final_flush_outcome = 0;
	uint64_t start_trace_ns = 0;
	uint64_t end_trace_ns = 0;
	uint64_t start_qpc_ticks = 0;
	uint64_t end_qpc_ticks = 0;
	uint64_t qpc_frequency = 0;
	uint32_t trace_clock_id = 0;
};

constexpr uint32_t GODOT_CAPTURE_BASE_CATEGORY_COUNT = 3;
constexpr uint32_t GODOT_CAPTURE_ALL_BASE_CATEGORIES = (1u << GODOT_CAPTURE_BASE_CATEGORY_COUNT) - 1;
const char *godot_capture_base_category_name(uint32_t p_index);
uint32_t godot_capture_base_category_mask();
void godot_capture_configure_base_categories(uint32_t p_mask);

void godot_perfetto_initialize();
void godot_perfetto_shutdown();
bool godot_perfetto_start_capture(const char *p_output_path, uint32_t p_duration_seconds = 30, uint32_t p_buffer_mib = 256, uint32_t p_max_file_mib = 512, const char *p_status_path = nullptr);
void godot_perfetto_stop_capture(const char *p_reason = "requested");
GodotPerfettoStatus godot_perfetto_get_status();
uint64_t godot_perfetto_capture_generation();
