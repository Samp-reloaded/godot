/**************************************************************************/
/*  pck_packer.h                                                          */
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

#include "core/crypto/hashing_context.h"
#include "core/object/ref_counted.h"
#include "core/templates/span.h"

class FileAccess;

class PCKPacker : public RefCounted {
	GDCLASS(PCKPacker, RefCounted);

	Ref<FileAccess> file;
	int alignment = 0;

	Vector<uint8_t> key;
	bool enc_dir = false;
	HashingContext::HashType hash_algorithm = HashingContext::HASH_MD5;

	uint64_t file_base = 0;
	uint64_t planned_directory = 0;
	PackedByteArray planned_buffer;
	uint64_t planned_position = 0;
	uint32_t planned_pending_bytes = 0;
	bool planned_write_failed = false;
	Ref<HashingContext> artifact_hash;
	PackedByteArray artifact_digest;
	uint64_t artifact_size = 0;

	static void _bind_methods();
	struct PackOutput;

	struct File {
		String path;
		String src_path;
		uint64_t ofs = 0;
		uint64_t size = 0;
		bool encrypted = false;
		bool removal = false;
		Vector<uint8_t> digest;
	};
	Vector<File> files;

	Error _add_file(const String &p_target_path, const String &p_source_path, const Vector<uint8_t> &p_data, bool p_encrypt = false);
	Error _align_payload();
	Error _write_header();
	void _reset_artifact_digest();

public:
	void set_hash_algorithm(HashingContext::HashType p_algorithm);
	HashingContext::HashType get_hash_algorithm() const;
	Error pck_start(const String &p_pck_path, int p_alignment = 32, const String &p_key = "0000000000000000000000000000000000000000000000000000000000000000", bool p_encrypt_directory = false);
	Error pck_start_preplanned(const String &p_pck_path, uint64_t p_aligned_payload_bytes, int p_alignment = 32);
	Error add_file(const String &p_target_path, const String &p_source_path, bool p_encrypt = false);
	Error add_file_from_buffer(const String &p_target_path, const Vector<uint8_t> &p_data, bool p_encrypt = false);
	Error add_file_from_spans(const String &p_target_path, Span<Span<uint8_t>> p_chunks);
	Error add_file_removal(const String &p_target_path);
	Error flush(bool p_verbose = false);
	bool get_last_written_member(uint64_t &r_size, Vector<uint8_t> &r_digest) const;
	bool get_written_digest(uint64_t &r_size, PackedByteArray &r_digest) const;
	void abort();

	~PCKPacker();
};
