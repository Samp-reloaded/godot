/**************************************************************************/
/*  test_hashing_context.cpp                                              */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_hashing_context)

#include "core/crypto/hashing_algorithm.h"
#include "core/crypto/hashing_context.h"
#include "core/io/content_hash.h"

namespace TestHashingContext {

TEST_CASE("[HashingContext] Registered providers share canonical metadata and context factory") {
	struct ProviderCase {
		HashingContext::HashType type;
		const char *name;
		int digest_size;
		uint32_t format_id;
		const char *digest;
	};
	const ProviderCase cases[] = {
		{ HashingContext::HASH_MD5, "md5", 16, 0, "900150983cd24fb0d6963f7d28e17f72" },
		{ HashingContext::HASH_SHA1, "sha1", 20, UINT32_MAX, "a9993e364706816aba3e25717850c26c9cd0d89d" },
		{ HashingContext::HASH_SHA256, "sha256", 32, 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
		{ HashingContext::HASH_XXH128, "xxh128", 16, 2, "06b05ab6733a618578af5f94892f3950" },
	};
	HashingContext context;
	const PackedByteArray data = String("abc").to_utf8_buffer();
	for (const ProviderCase &test_case : cases) {
		const HashingAlgorithm *algorithm = HashingAlgorithm::get(test_case.type);
		REQUIRE(algorithm != nullptr);
		CHECK(String(algorithm->name) == test_case.name);
		CHECK(algorithm->digest_size == test_case.digest_size);
		CHECK(algorithm->content_format_id == test_case.format_id);
		CHECK(algorithm->supports_content() == (test_case.format_id != UINT32_MAX));
		if (algorithm->supports_content()) {
			CHECK(HashingAlgorithm::get_content_by_name(test_case.name) == algorithm);
			CHECK(HashingAlgorithm::get_content_by_format_id(test_case.format_id) == algorithm);
		}
		CHECK(ContentHash::hex(HashingContext::hash_buffer(data, test_case.type)) == test_case.digest);
		REQUIRE(context.start(test_case.type) == OK);
		REQUIRE(context.update(data.slice(0, 1)) == OK);
		REQUIRE(context.update(data.slice(1)) == OK);
		CHECK(ContentHash::hex(context.finish()) == test_case.digest);
	}
	CHECK(HashingAlgorithm::get(static_cast<HashingContext::HashType>(-1)) == nullptr);
	CHECK(HashingAlgorithm::get(static_cast<HashingContext::HashType>(99)) == nullptr);
	CHECK(HashingAlgorithm::get_content_by_name("sha1") == nullptr);
	CHECK(HashingAlgorithm::get_content_by_name("unregistered") == nullptr);
	CHECK(HashingAlgorithm::get_content_by_format_id(UINT32_MAX) == nullptr);
	CHECK(HashingAlgorithm::get_content_by_format_id(3) == nullptr);
}

TEST_CASE("[HashingContext] Default - MD5/SHA1/SHA256") {
	HashingContext ctx;

	static const uint8_t md5_expected[] = {
		0xd4, 0x1d, 0x8c, 0xd9, 0x8f, 0x00, 0xb2, 0x04, 0xe9, 0x80, 0x09, 0x98, 0xec, 0xf8, 0x42, 0x7e
	};
	static const uint8_t sha1_expected[] = {
		0xda, 0x39, 0xa3, 0xee, 0x5e, 0x6b, 0x4b, 0x0d, 0x32, 0x55, 0xbf, 0xef, 0x95, 0x60, 0x18, 0x90,
		0xaf, 0xd8, 0x07, 0x09
	};
	static const uint8_t sha256_expected[] = {
		0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
		0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55
	};

	CHECK(ctx.start(HashingContext::HASH_MD5) == OK);
	PackedByteArray result = ctx.finish();
	REQUIRE(result.size() == 16);
	CHECK(memcmp(result.ptr(), md5_expected, 16) == 0);

	CHECK(ctx.start(HashingContext::HASH_SHA1) == OK);
	result = ctx.finish();
	REQUIRE(result.size() == 20);
	CHECK(memcmp(result.ptr(), sha1_expected, 20) == 0);

	CHECK(ctx.start(HashingContext::HASH_SHA256) == OK);
	result = ctx.finish();
	REQUIRE(result.size() == 32);
	CHECK(memcmp(result.ptr(), sha256_expected, 32) == 0);
}

TEST_CASE("[HashingContext] Multiple updates - MD5/SHA1/SHA256") {
	HashingContext ctx;

	const PackedByteArray s_byte_parts[] = {
		String("x").to_ascii_buffer(),
		String("y").to_ascii_buffer(),
		String("z").to_ascii_buffer()
	};

	static const uint8_t md5_expected[] = {
		0xd1, 0x6f, 0xb3, 0x6f, 0x09, 0x11, 0xf8, 0x78, 0x99, 0x8c, 0x13, 0x61, 0x91, 0xaf, 0x70, 0x5e
	};
	static const uint8_t sha1_expected[] = {
		0x66, 0xb2, 0x74, 0x17, 0xd3, 0x7e, 0x02, 0x4c, 0x46, 0x52, 0x6c, 0x2f, 0x6d, 0x35, 0x8a, 0x75,
		0x4f, 0xc5, 0x52, 0xf3
	};
	static const uint8_t sha256_expected[] = {
		0x36, 0x08, 0xbc, 0xa1, 0xe4, 0x4e, 0xa6, 0xc4, 0xd2, 0x68, 0xeb, 0x6d, 0xb0, 0x22, 0x60, 0x26,
		0x98, 0x92, 0xc0, 0xb4, 0x2b, 0x86, 0xbb, 0xf1, 0xe7, 0x7a, 0x6f, 0xa1, 0x6c, 0x3c, 0x92, 0x82
	};

	CHECK(ctx.start(HashingContext::HASH_MD5) == OK);
	CHECK(ctx.update(s_byte_parts[0]) == OK);
	CHECK(ctx.update(s_byte_parts[1]) == OK);
	CHECK(ctx.update(s_byte_parts[2]) == OK);
	PackedByteArray result = ctx.finish();
	REQUIRE(result.size() == 16);
	CHECK(memcmp(result.ptr(), md5_expected, 16) == 0);

	CHECK(ctx.start(HashingContext::HASH_SHA1) == OK);
	CHECK(ctx.update(s_byte_parts[0]) == OK);
	CHECK(ctx.update(s_byte_parts[1]) == OK);
	CHECK(ctx.update(s_byte_parts[2]) == OK);
	result = ctx.finish();
	REQUIRE(result.size() == 20);
	CHECK(memcmp(result.ptr(), sha1_expected, 20) == 0);

	CHECK(ctx.start(HashingContext::HASH_SHA256) == OK);
	CHECK(ctx.update(s_byte_parts[0]) == OK);
	CHECK(ctx.update(s_byte_parts[1]) == OK);
	CHECK(ctx.update(s_byte_parts[2]) == OK);
	result = ctx.finish();
	REQUIRE(result.size() == 32);
	CHECK(memcmp(result.ptr(), sha256_expected, 32) == 0);
}

TEST_CASE("[HashingContext] Invalid use of start") {
	HashingContext ctx;

	ERR_PRINT_OFF;
	CHECK_MESSAGE(
			ctx.start(static_cast<HashingContext::HashType>(-1)) == ERR_UNAVAILABLE,
			"Using invalid hash types should fail.");
	ERR_PRINT_ON;

	REQUIRE(ctx.start(HashingContext::HASH_MD5) == OK);

	ERR_PRINT_OFF;
	CHECK_MESSAGE(
			ctx.start(HashingContext::HASH_MD5) == ERR_ALREADY_IN_USE,
			"Calling 'start' twice before 'finish' should fail.");
	ERR_PRINT_ON;
}

TEST_CASE("[HashingContext] Invalid use of update") {
	HashingContext ctx;

	ERR_PRINT_OFF;
	CHECK_MESSAGE(
			ctx.update(PackedByteArray()) == ERR_UNCONFIGURED,
			"Calling 'update' before 'start' should fail.");
	ERR_PRINT_ON;

	REQUIRE(ctx.start(HashingContext::HASH_MD5) == OK);

	ERR_PRINT_OFF;
	CHECK_MESSAGE(
			ctx.update(PackedByteArray()) == FAILED,
			"Calling 'update' with an empty byte array should fail.");
	ERR_PRINT_ON;
}

TEST_CASE("[HashingContext] Invalid use of finish") {
	HashingContext ctx;

	ERR_PRINT_OFF;
	CHECK_MESSAGE(
			ctx.finish() == PackedByteArray(),
			"Calling 'finish' before 'start' should return an empty byte array.");
	ERR_PRINT_ON;
}

TEST_CASE("[HashingContext] XXH128 canonical vectors and context reuse") {
	CHECK(int(HashingContext::HASH_MD5) == 0);
	CHECK(int(HashingContext::HASH_SHA1) == 1);
	CHECK(int(HashingContext::HASH_SHA256) == 2);
	CHECK(int(HashingContext::HASH_XXH128) == 3);

	CHECK(ContentHash::hex(HashingContext::hash_buffer(PackedByteArray(), HashingContext::HASH_XXH128)) == "99aa06d3014798d86001c324468d497f");
	CHECK(ContentHash::hex(HashingContext::hash_buffer(String("abc").to_utf8_buffer(), HashingContext::HASH_XXH128)) == "06b05ab6733a618578af5f94892f3950");

	HashingContext context;
	REQUIRE(context.start(HashingContext::HASH_XXH128) == OK);
	REQUIRE(context.update(String("a").to_utf8_buffer()) == OK);
	REQUIRE(context.update(String("bc").to_utf8_buffer()) == OK);
	CHECK(ContentHash::hex(context.finish()) == "06b05ab6733a618578af5f94892f3950");

	REQUIRE(context.start(HashingContext::HASH_XXH128) == OK);
	CHECK(ContentHash::hex(context.finish()) == "99aa06d3014798d86001c324468d497f");

	REQUIRE(context.start(HashingContext::HASH_SHA256) == OK);
	CHECK(ContentHash::hex(context.finish()) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	CHECK(ContentHash::hex(HashingContext::hash_buffer(PackedByteArray(), HashingContext::HASH_SHA1)) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
}

TEST_CASE("[HashingContext] XXH128 retains existing error semantics") {
	HashingContext context;
	REQUIRE(context.start(HashingContext::HASH_XXH128) == OK);
	ERR_PRINT_OFF;
	CHECK(context.start(HashingContext::HASH_MD5) == ERR_ALREADY_IN_USE);
	CHECK(context.update(PackedByteArray()) == FAILED);
	ERR_PRINT_ON;
	REQUIRE(context.update(String("abc").to_utf8_buffer()) == OK);
	CHECK(ContentHash::hex(context.finish()) == "06b05ab6733a618578af5f94892f3950");

	ERR_PRINT_OFF;
	CHECK(HashingContext::hash_buffer(String("abc").to_utf8_buffer(), static_cast<HashingContext::HashType>(99)).is_empty());
	CHECK(context.start(static_cast<HashingContext::HashType>(99)) == ERR_UNAVAILABLE);
	ERR_PRINT_ON;
	REQUIRE(context.start(HashingContext::HASH_XXH128) == OK);
	CHECK(ContentHash::hex(context.finish()) == "99aa06d3014798d86001c324468d497f");
}

TEST_CASE("[HashingContext] XXH128 streaming matches independent vectors across block sizes") {
	struct Golden {
		int size;
		const char *digest;
	};
	const Golden vectors[] = {
		{ 16, "72950631827607e2842812cc870dcae2" },
		{ 17, "685bc458b37d057fc06e233df7729217" },
		{ 128, "14792fc3af88dc6c05321a0b64d67b41" },
		{ 129, "dd5e74ac6b45f54ebc30b63382b09a3b" },
		{ 240, "65b5be86da5540e7c92b68e16f83bbb6" },
		{ 241, "1da1cb61bcb8a2a102e8cd95421c6d02" },
		{ 1024, "d0ac1f7b93bf57b9e5d78bafa45b2aa5" },
		{ 65536, "f5e7bc5d3d8675bfaaae63800707a868" },
		{ 65537, "0924e7a3a30e818770331d53d92bbc56" },
	};
	const int block_sizes[] = { 1, 17, 241, 4096, 65536 };
	for (const Golden &golden : vectors) {
		PackedByteArray data;
		data.resize(golden.size);
		for (int i = 0; i < golden.size; i++) {
			data.set(i, uint8_t(i % 251));
		}
		CHECK(ContentHash::hex(HashingContext::hash_buffer(data, HashingContext::HASH_XXH128)) == golden.digest);
		for (int block_size : block_sizes) {
			HashingContext context;
			REQUIRE(context.start(HashingContext::HASH_XXH128) == OK);
			for (int offset = 0; offset < data.size(); offset += block_size) {
				REQUIRE(context.update(data.slice(offset, MIN(offset + block_size, data.size()))) == OK);
			}
			CHECK(ContentHash::hex(context.finish()) == golden.digest);
		}
	}
}

} // namespace TestHashingContext
