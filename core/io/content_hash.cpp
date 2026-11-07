/**************************************************************************/
/*  content_hash.cpp                                                      */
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

#include "content_hash.h"

#include "core/crypto/hashing_algorithm.h"
#include "core/io/file_access.h"

bool ContentHash::is_content_algorithm(HashingContext::HashType p_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_algorithm);
	return algorithm != nullptr && algorithm->supports_content();
}

int ContentHash::get_digest_size(HashingContext::HashType p_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_algorithm);
	return algorithm != nullptr ? algorithm->digest_size : 0;
}

String ContentHash::get_algorithm_name(HashingContext::HashType p_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_algorithm);
	return algorithm != nullptr ? String(algorithm->name) : String();
}

Error ContentHash::parse_algorithm(const String &p_name, HashingContext::HashType &r_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get_content_by_name(p_name);
	if (algorithm == nullptr) {
		return ERR_INVALID_PARAMETER;
	}
	r_algorithm = algorithm->type;
	return OK;
}

uint32_t ContentHash::to_format_id(HashingContext::HashType p_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_algorithm);
	return algorithm != nullptr ? algorithm->content_format_id : UINT32_MAX;
}

Error ContentHash::from_format_id(uint32_t p_id, HashingContext::HashType &r_algorithm) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get_content_by_format_id(p_id);
	if (algorithm == nullptr) {
		return ERR_INVALID_DATA;
	}
	r_algorithm = algorithm->type;
	return OK;
}

String ContentHash::hex(const PackedByteArray &p_digest) {
	return String::hex_encode_buffer(p_digest.ptr(), p_digest.size());
}

Error ContentHash::hash_buffer(const uint8_t *p_data, size_t p_size, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_algorithm);
	if (algorithm == nullptr || (p_data == nullptr && p_size != 0)) {
		r_result = Result();
		ERR_FAIL_V(ERR_INVALID_PARAMETER);
	}

	Result result;
	result.digest.resize(algorithm->digest_size);
	Error err = algorithm->hash(p_data, p_size, result.digest.ptrw());
	if (err != OK) {
		r_result = Result();
		return err;
	}
	if (p_legacy_md5) {
		if (p_algorithm == HashingContext::HASH_MD5) {
			result.legacy_md5 = result.digest;
		} else {
			const HashingAlgorithm *legacy_algorithm = HashingAlgorithm::get(HashingContext::HASH_MD5);
			result.legacy_md5.resize(legacy_algorithm->digest_size);
			err = legacy_algorithm->hash(p_data, p_size, result.legacy_md5.ptrw());
			if (err != OK) {
				r_result = Result();
				return err;
			}
		}
	}
	r_result = result;
	return OK;
}

Error ContentHash::hash_buffer(const PackedByteArray &p_data, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5) {
	return hash_buffer(p_data.ptr(), p_data.size(), p_algorithm, r_result, p_legacy_md5);
}

Error ContentHash::hash_file(const String &p_path, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5) {
	Vector<String> paths;
	paths.push_back(p_path);
	return hash_files(paths, p_algorithm, r_result, p_legacy_md5);
}

Error ContentHash::hash_files(const Vector<String> &p_paths, HashingContext::HashType p_algorithm, Result &r_result, bool p_legacy_md5) {
	Result second_result;
	return hash_files_pair(p_paths, p_algorithm, p_algorithm, r_result, second_result, p_legacy_md5);
}

Error ContentHash::hash_file_pair(const String &p_path, HashingContext::HashType p_first_algorithm, HashingContext::HashType p_second_algorithm, Result &r_first_result, Result &r_second_result, bool p_legacy_md5) {
	Vector<String> paths;
	paths.push_back(p_path);
	return hash_files_pair(paths, p_first_algorithm, p_second_algorithm, r_first_result, r_second_result, p_legacy_md5);
}

Error ContentHash::hash_files_pair(const Vector<String> &p_paths, HashingContext::HashType p_first_algorithm, HashingContext::HashType p_second_algorithm, Result &r_first_result, Result &r_second_result, bool p_legacy_md5) {
	r_first_result = Result();
	r_second_result = Result();
	ERR_FAIL_COND_V(&r_first_result == &r_second_result, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(get_digest_size(p_first_algorithm) == 0 || get_digest_size(p_second_algorithm) == 0, ERR_INVALID_PARAMETER);
	HashingContext first_context;
	Error err = first_context.start(p_first_algorithm);
	if (err != OK) {
		return err;
	}
	bool separate_second = p_first_algorithm != p_second_algorithm;
	HashingContext second_context;
	if (separate_second) {
		err = second_context.start(p_second_algorithm);
		if (err != OK) {
			return err;
		}
	}
	bool separate_md5 = p_legacy_md5 && p_first_algorithm != HashingContext::HASH_MD5 && p_second_algorithm != HashingContext::HASH_MD5;
	HashingContext legacy_context;
	if (separate_md5) {
		err = legacy_context.start(HashingContext::HASH_MD5);
		if (err != OK) {
			return err;
		}
	}

	PackedByteArray buffer;
	constexpr uint64_t buffer_size = 65536;
	for (const String &path : p_paths) {
		uint64_t modified_time = FileAccess::get_modified_time(path);
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::READ, &err);
		if (file.is_null()) {
			return err == OK ? ERR_FILE_CANT_OPEN : err;
		}
		uint64_t length = file->get_length();
		err = file->get_error();
		if (err != OK && err != ERR_FILE_EOF) {
			return err;
		}
		uint64_t remaining = length;
		while (remaining != 0) {
			uint64_t requested = MIN(remaining, buffer_size);
			buffer.resize(requested);
			uint64_t received = file->get_buffer(buffer.ptrw(), requested);
			Error read_error = file->get_error();
			if (read_error != OK && read_error != ERR_FILE_EOF) {
				return read_error;
			}
			if (received == 0 || received > requested) {
				return ERR_FILE_CANT_READ;
			}
			buffer.resize(received);
			err = first_context.update(buffer);
			if (err != OK) {
				return err;
			}
			if (separate_second) {
				err = second_context.update(buffer);
				if (err != OK) {
					return err;
				}
			}
			if (separate_md5) {
				err = legacy_context.update(buffer);
				if (err != OK) {
					return err;
				}
			}
			remaining -= received;
		}
		uint64_t final_length = file->get_length();
		err = file->get_error();
		if (err != OK && err != ERR_FILE_EOF) {
			return err;
		}
		// Modification times can have coarse resolution, so this is a best-effort mutation check.
		if (final_length != length || FileAccess::get_modified_time(path) != modified_time) {
			return ERR_BUSY;
		}
	}

	Result first_result;
	Result second_result;
	first_result.digest = first_context.finish();
	second_result.digest = separate_second ? second_context.finish() : first_result.digest;
	if (first_result.digest.size() != get_digest_size(p_first_algorithm) || second_result.digest.size() != get_digest_size(p_second_algorithm)) {
		return FAILED;
	}
	if (p_legacy_md5) {
		if (p_first_algorithm == HashingContext::HASH_MD5) {
			first_result.legacy_md5 = first_result.digest;
		} else if (p_second_algorithm == HashingContext::HASH_MD5) {
			first_result.legacy_md5 = second_result.digest;
		} else {
			first_result.legacy_md5 = legacy_context.finish();
		}
		if (first_result.legacy_md5.size() != 16) {
			return FAILED;
		}
		second_result.legacy_md5 = first_result.legacy_md5;
	}
	r_first_result = first_result;
	r_second_result = second_result;
	return OK;
}
