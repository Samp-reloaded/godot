/**************************************************************************/
/*  shader_cache_key.h                                                    */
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
#include "core/io/atomic_file_writer.h"
#include "core/io/dir_access.h"
#include "core/string/string_builder.h"
#include "core/string/ustring.h"
#include "core/templates/pair.h"

// The legacy shader key hashes a preimage containing another hash. Both layers must
// use the same algorithm; hashing a new base hash with SHA-256 is not a legacy key.
class ShaderCacheKey {
public:
	static String hash_text(const String &p_input, HashingContext::HashType p_algorithm) {
		ERR_FAIL_COND_V(p_algorithm != HashingContext::HASH_SHA256 && p_algorithm != HashingContext::HASH_XXH128, String());
		return p_algorithm == HashingContext::HASH_XXH128 ? p_input.xxh128_text() : p_input.sha256_text();
	}

	static String rd_group_input(const String &p_base_hash, const CharString &p_general_defines, int p_group, const Vector<Pair<int, CharString>> &p_variants, const Vector<uint64_t> &p_dynamic_buffers) {
		StringBuilder input;
		input.append("[base_hash]");
		input.append(p_base_hash);
		input.append("[general_defines]");
		input.append(p_general_defines.get_data());
		input.append("[group_id]");
		input.append(itos(p_group));
		for (const Pair<int, CharString> &variant : p_variants) {
			input.append("[variant_defines:" + itos(variant.first) + "]");
			input.append(variant.second.get_data());
		}
		for (const uint64_t dynamic_buffer : p_dynamic_buffers) {
			input.append("[dynamic_buffer]");
			input.append(uitos(dynamic_buffer));
		}
		return input.as_string();
	}

	static String gles_group_input(const String &p_base_hash, const CharString &p_general_defines, const Vector<CharString> &p_variants) {
		StringBuilder input;
		input.append("[base_hash]");
		input.append(p_base_hash);
		input.append("[general_defines]");
		input.append(p_general_defines.get_data());
		for (int i = 0; i < p_variants.size(); i++) {
			input.append("[variant_defines:" + itos(i) + "]");
			input.append(p_variants[i].get_data());
		}
		return input.as_string();
	}

	static String relative_path(const String &p_name, const String &p_hash, const String &p_leaf, const String &p_extension, HashingContext::HashType p_algorithm) {
		ERR_FAIL_COND_V(p_algorithm != HashingContext::HASH_SHA256 && p_algorithm != HashingContext::HASH_XXH128, String());
		String path = p_name;
		if (p_algorithm == HashingContext::HASH_XXH128) {
			path = path.path_join("xxh128");
		}
		return path.path_join(p_hash).path_join(p_leaf) + p_extension;
	}

	static Error write_file(const String &p_path, const PackedByteArray &p_bytes) {
		const Error err = DirAccess::make_dir_recursive_absolute(p_path.get_base_dir());
		if (err != OK && err != ERR_ALREADY_EXISTS) {
			return err;
		}
		return AtomicFileWriter::write(p_path, p_bytes);
	}
};

// Export work outlives the originating shader version. Retain its key inputs,
// rather than the version pointer or an eagerly computed legacy SHA-256 key.
struct ShaderCacheKeySnapshot {
	String name;
	String base_input;
	String group_suffix;
	String leaf;
	String extension;

	String get_relative_path(HashingContext::HashType p_algorithm) const {
		if (name.is_empty()) {
			return String();
		}
		const String base_hash = ShaderCacheKey::hash_text(base_input, p_algorithm);
		const String group_hash = ShaderCacheKey::hash_text("[base_hash]" + base_hash + group_suffix, p_algorithm);
		return ShaderCacheKey::relative_path(name, group_hash, leaf, extension, p_algorithm);
	}
};
