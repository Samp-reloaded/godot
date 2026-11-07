/**************************************************************************/
/*  content_hash.h                                                        */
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
#include "core/string/ustring.h"

class ContentHash {
public:
	struct Result {
		PackedByteArray digest;
		PackedByteArray legacy_md5;
	};

	static Error hash_file(const String &p_path, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5 = false);
	static Error hash_files(const Vector<String> &p_paths, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5 = false);
	static Error hash_file_pair(const String &p_path, HashingContext::HashType p_first_algorithm, HashingContext::HashType p_second_algorithm, Result &r_first_result, Result &r_second_result, bool p_legacy_md5 = false);
	static Error hash_files_pair(const Vector<String> &p_paths, HashingContext::HashType p_first_algorithm, HashingContext::HashType p_second_algorithm, Result &r_first_result, Result &r_second_result, bool p_legacy_md5 = false);
	static Error hash_buffer(const uint8_t *p_data, size_t p_size, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5 = false);
	static Error hash_buffer(const PackedByteArray &p_data, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5 = false);

	static bool is_content_algorithm(HashingContext::HashType p_algorithm);
	static int get_digest_size(HashingContext::HashType p_algorithm);
	static String get_algorithm_name(HashingContext::HashType p_algorithm);
	static Error parse_algorithm(const String &p_name, HashingContext::HashType &r_algorithm);
	static uint32_t to_format_id(HashingContext::HashType p_algorithm);
	static Error from_format_id(uint32_t p_id, HashingContext::HashType &r_algorithm);
	static String hex(const PackedByteArray &p_digest);
};
