/**************************************************************************/
/*  shader_content_digest.h                                               */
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

#include "core/io/content_hash.h"
#include "core/io/marshalls.h"
#include "core/templates/hashfuncs.h"

// This codec has no Metal SDK dependency, so legacy and current cache records can
// be validated on every platform, including the machines used for cross-export.
struct ShaderContentDigest {
	HashingContext::HashType algorithm = HashingContext::HASH_SHA256;
	uint8_t data[32] = {};

	static bool is_supported(HashingContext::HashType p_algorithm) {
		return p_algorithm == HashingContext::HASH_SHA256 || p_algorithm == HashingContext::HASH_XXH128;
	}

	uint32_t get_size() const {
		return algorithm == HashingContext::HASH_SHA256 ? 32 : (algorithm == HashingContext::HASH_XXH128 ? 16 : 0);
	}

	Error set_digest(HashingContext::HashType p_algorithm, const uint8_t *p_data, uint32_t p_size) {
		ERR_FAIL_COND_V(!is_supported(p_algorithm), ERR_INVALID_PARAMETER);
		ERR_FAIL_COND_V(p_size != uint32_t(ContentHash::get_digest_size(p_algorithm)) || p_data == nullptr, ERR_INVALID_PARAMETER);
		algorithm = p_algorithm;
		memset(data, 0, sizeof(data));
		memcpy(data, p_data, p_size);
		return OK;
	}

	Error compute(const uint8_t *p_data, size_t p_size, HashingContext::HashType p_algorithm) {
		ERR_FAIL_COND_V(!is_supported(p_algorithm), ERR_INVALID_PARAMETER);
		ContentHash::Result result;
		Error err = ContentHash::hash_buffer(p_data, p_size, p_algorithm, result);
		if (err != OK) {
			return err;
		}
		return set_digest(p_algorithm, result.digest.ptr(), uint32_t(result.digest.size()));
	}

	bool operator==(const ShaderContentDigest &p_other) const {
		return algorithm == p_other.algorithm && memcmp(data, p_other.data, get_size()) == 0;
	}

	uint32_t hash() const {
		return hash_murmur3_buffer(data, get_size(), hash_murmur3_one_32(uint32_t(algorithm)));
	}

	uint32_t short_hash() const {
		return (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) | (uint32_t(data[2]) << 8) | uint32_t(data[3]);
	}

	uint32_t serialize(uint8_t *p_bytes) const {
		if (p_bytes != nullptr) {
			encode_uint32(ContentHash::to_format_id(algorithm), p_bytes);
			memcpy(p_bytes + 4, data, get_size());
		}
		return 4 + get_size();
	}

	static Error deserialize(const uint8_t *p_bytes, uint64_t p_size, ShaderContentDigest &r_digest, uint32_t &r_consumed) {
		r_consumed = 0;
		if (p_size < 4) {
			return ERR_FILE_CORRUPT;
		}
		HashingContext::HashType algorithm;
		if (ContentHash::from_format_id(decode_uint32(p_bytes), algorithm) != OK || !is_supported(algorithm)) {
			return ERR_FILE_CORRUPT;
		}
		uint32_t digest_size = ContentHash::get_digest_size(algorithm);
		if (p_size < 4 + digest_size) {
			return ERR_FILE_CORRUPT;
		}
		Error err = r_digest.set_digest(algorithm, p_bytes + 4, digest_size);
		if (err == OK) {
			r_consumed = 4 + digest_size;
		}
		return err;
	}
};

struct ShaderContentStageData {
	uint32_t vertex_input_binding_mask = 0;
	uint32_t is_position_invariant = 0;
	uint32_t supports_fast_math = 0;
	ShaderContentDigest hash;
	uint32_t source_size = 0;
	uint32_t library_size = 0;

	uint32_t serialize(uint8_t *p_bytes, bool p_legacy) const {
		ERR_FAIL_COND_V(p_legacy && hash.algorithm != HashingContext::HASH_SHA256, 0);
		uint32_t digest_size = p_legacy ? 32 : hash.serialize(nullptr);
		if (p_bytes != nullptr) {
			encode_uint32(vertex_input_binding_mask, p_bytes);
			encode_uint32(is_position_invariant, p_bytes + 4);
			encode_uint32(supports_fast_math, p_bytes + 8);
			if (p_legacy) {
				memcpy(p_bytes + 12, hash.data, 32);
			} else {
				hash.serialize(p_bytes + 12);
			}
			encode_uint32(source_size, p_bytes + 12 + digest_size);
			encode_uint32(library_size, p_bytes + 16 + digest_size);
		}
		return 20 + digest_size;
	}

	static Error deserialize(const uint8_t *p_bytes, uint64_t p_size, uint32_t p_version, ShaderContentStageData &r_stage, uint32_t &r_consumed) {
		r_consumed = 0;
		if (p_version < 2 || p_version > 4 || p_size < 20) {
			return ERR_FILE_CORRUPT;
		}
		ShaderContentStageData stage;
		uint32_t digest_size = 32;
		if (p_version < 4) {
			if (p_size < 52 || stage.hash.set_digest(HashingContext::HASH_SHA256, p_bytes + 12, 32) != OK) {
				return ERR_FILE_CORRUPT;
			}
		} else {
			if (ShaderContentDigest::deserialize(p_bytes + 12, p_size - 12, stage.hash, digest_size) != OK || p_size < 20 + digest_size) {
				return ERR_FILE_CORRUPT;
			}
		}
		stage.vertex_input_binding_mask = decode_uint32(p_bytes);
		stage.is_position_invariant = decode_uint32(p_bytes + 4);
		stage.supports_fast_math = decode_uint32(p_bytes + 8);
		stage.source_size = decode_uint32(p_bytes + 12 + digest_size);
		stage.library_size = decode_uint32(p_bytes + 16 + digest_size);
		r_stage = stage;
		r_consumed = 20 + digest_size;
		return OK;
	}
};
