/**************************************************************************/
/*  hashing_algorithm.cpp                                                 */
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

#include "hashing_algorithm.h"

#include "core/crypto/crypto_core.h"
#include "core/crypto/xxhash.h"

namespace {

template <typename T>
struct HashContextProvider {
	static void *create() { return memnew(T); }
	static void destroy(void *p_context) { memdelete(static_cast<T *>(p_context)); }
	static Error start(void *p_context) { return static_cast<T *>(p_context)->start(); }
	static Error update(void *p_context, const uint8_t *p_data, size_t p_size) { return static_cast<T *>(p_context)->update(p_data, p_size); }
	static Error finish(void *p_context, uint8_t *r_digest) { return static_cast<T *>(p_context)->finish(r_digest); }
};

template <typename T>
constexpr HashingAlgorithm make_algorithm(HashingContext::HashType p_type, const char *p_name, int p_digest_size, uint32_t p_content_format_id, Error (*p_hash)(const uint8_t *, size_t, uint8_t *)) {
	return { p_type, p_name, p_digest_size, p_content_format_id, HashContextProvider<T>::create, HashContextProvider<T>::destroy, HashContextProvider<T>::start, HashContextProvider<T>::update, HashContextProvider<T>::finish, p_hash };
}

// Add a provider and a new scripting enum value here when introducing an
// algorithm. Existing content IDs and canonical digest encodings never change.
// A new content ID also needs an explicit compatibility review of its readers.
constexpr HashingAlgorithm algorithms[] = {
	make_algorithm<CryptoCore::MD5Context>(HashingContext::HASH_MD5, "md5", 16, 0, CryptoCore::md5),
	make_algorithm<CryptoCore::SHA1Context>(HashingContext::HASH_SHA1, "sha1", 20, UINT32_MAX, CryptoCore::sha1),
	make_algorithm<CryptoCore::SHA256Context>(HashingContext::HASH_SHA256, "sha256", 32, 1, CryptoCore::sha256),
	make_algorithm<XXHash128>(HashingContext::HASH_XXH128, "xxh128", 16, 2, XXHash128::hash),
};

} // namespace

const HashingAlgorithm *HashingAlgorithm::get(HashingContext::HashType p_type) {
	for (const HashingAlgorithm &algorithm : algorithms) {
		if (algorithm.type == p_type) {
			return &algorithm;
		}
	}
	return nullptr;
}

const HashingAlgorithm *HashingAlgorithm::get_content_by_name(const String &p_name) {
	for (const HashingAlgorithm &algorithm : algorithms) {
		if (algorithm.supports_content() && p_name == algorithm.name) {
			return &algorithm;
		}
	}
	return nullptr;
}

const HashingAlgorithm *HashingAlgorithm::get_content_by_format_id(uint32_t p_format_id) {
	for (const HashingAlgorithm &algorithm : algorithms) {
		if (algorithm.supports_content() && algorithm.content_format_id == p_format_id) {
			return &algorithm;
		}
	}
	return nullptr;
}
