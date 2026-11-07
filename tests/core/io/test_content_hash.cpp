/**************************************************************************/
/*  test_content_hash.cpp                                                 */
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

TEST_FORCE_LINK(test_content_hash)

#include "core/io/content_hash.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "tests/test_utils.h"

namespace TestContentHash {

struct TemporaryFiles {
	Vector<String> paths;

	String write(const String &p_name, const PackedByteArray &p_data) {
		const String path = TestUtils::get_temp_path("content_hash_" + p_name);
		paths.push_back(path);
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
		REQUIRE(file.is_valid());
		REQUIRE(file->store_buffer(p_data));
		file->close();
		return path;
	}

	~TemporaryFiles() {
		for (const String &path : paths) {
			if (FileAccess::exists(path)) {
				DirAccess::remove_file_or_error(path);
			}
		}
	}
};

TEST_CASE("[ContentHash] Algorithm names and stable format identifiers") {
	struct AlgorithmCase {
		HashingContext::HashType algorithm;
		uint32_t format_id;
		const char *name;
		int digest_size;
	};
	const AlgorithmCase test_cases[] = {
		{ HashingContext::HASH_MD5, 0, "md5", 16 },
		{ HashingContext::HASH_SHA256, 1, "sha256", 32 },
		{ HashingContext::HASH_XXH128, 2, "xxh128", 16 },
	};

	for (const AlgorithmCase &test_case : test_cases) {
		CHECK(ContentHash::is_content_algorithm(test_case.algorithm));
		CHECK(ContentHash::get_digest_size(test_case.algorithm) == test_case.digest_size);
		CHECK(ContentHash::get_algorithm_name(test_case.algorithm) == test_case.name);
		CHECK(ContentHash::to_format_id(test_case.algorithm) == test_case.format_id);
		HashingContext::HashType algorithm = HashingContext::HASH_SHA1;
		REQUIRE(ContentHash::parse_algorithm(test_case.name, algorithm) == OK);
		CHECK(algorithm == test_case.algorithm);
		REQUIRE(ContentHash::from_format_id(test_case.format_id, algorithm) == OK);
		CHECK(algorithm == test_case.algorithm);
	}

	CHECK(static_cast<int>(HashingContext::HASH_SHA256) == 2);
	CHECK(static_cast<int>(HashingContext::HASH_XXH128) == 3);
	CHECK_FALSE(ContentHash::is_content_algorithm(HashingContext::HASH_SHA1));

	const char *invalid_names[] = { "", "sha1", "SHA256", "sha-256", "xxh3", "xxh128 ", "unknown" };
	for (const char *name : invalid_names) {
		HashingContext::HashType algorithm = HashingContext::HASH_MD5;
		CHECK(ContentHash::parse_algorithm(name, algorithm) == ERR_INVALID_PARAMETER);
		CHECK(algorithm == HashingContext::HASH_MD5);
	}
	for (uint32_t format_id : { 3u, 4u, UINT32_MAX }) {
		HashingContext::HashType algorithm = HashingContext::HASH_MD5;
		CHECK(ContentHash::from_format_id(format_id, algorithm) == ERR_INVALID_DATA);
		CHECK(algorithm == HashingContext::HASH_MD5);
	}

	const HashingContext::HashType invalid_algorithm = static_cast<HashingContext::HashType>(99);
	CHECK_FALSE(ContentHash::is_content_algorithm(invalid_algorithm));
	CHECK(ContentHash::get_digest_size(invalid_algorithm) == 0);
	CHECK(ContentHash::get_algorithm_name(invalid_algorithm).is_empty());
	CHECK(ContentHash::to_format_id(invalid_algorithm) == UINT32_MAX);
	CHECK(ContentHash::to_format_id(HashingContext::HASH_SHA1) == UINT32_MAX);
}

TEST_CASE("[ContentHash] Empty and binary data with optional legacy digest") {
	struct BufferCase {
		HashingContext::HashType algorithm;
		const char *empty_hash;
		const char *binary_hash;
	};
	const BufferCase test_cases[] = {
		{ HashingContext::HASH_MD5, "d41d8cd98f00b204e9800998ecf8427e", "f4b7d698c8b61cf468622fc8934e16fb" },
		{ HashingContext::HASH_SHA256, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "8535bb55571144ef631a1479f888bafd08757be91ff38b8cf729a154fb67e033" },
		{ HashingContext::HASH_XXH128, "99aa06d3014798d86001c324468d497f", "fecb0ee81b5443b23c61cc94e2784318" },
	};
	const PackedByteArray binary = { 0, 1, 2, 0, 255, 128, 64, 0, 10, 13 };

	for (const BufferCase &test_case : test_cases) {
		ContentHash::Result result;
		REQUIRE(ContentHash::hash_buffer(nullptr, 0, test_case.algorithm, result, true) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.empty_hash);
		CHECK(ContentHash::hex(result.legacy_md5) == "d41d8cd98f00b204e9800998ecf8427e");

		REQUIRE(ContentHash::hash_buffer(binary, test_case.algorithm, result, true) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.binary_hash);
		CHECK(ContentHash::hex(result.legacy_md5) == "f4b7d698c8b61cf468622fc8934e16fb");

		REQUIRE(ContentHash::hash_buffer(binary, test_case.algorithm, result) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.binary_hash);
		CHECK(result.legacy_md5.is_empty());
	}
	CHECK(ContentHash::hex(PackedByteArray()).is_empty());
}

TEST_CASE("[ContentHash] Invalid buffer requests clear previous digests") {
	const PackedByteArray data = String("abc").to_utf8_buffer();
	ContentHash::Result result;
	REQUIRE(ContentHash::hash_buffer(data, HashingContext::HASH_XXH128, result, true) == OK);

	ERR_PRINT_OFF;
	Error error = ContentHash::hash_buffer(data, static_cast<HashingContext::HashType>(99), result, true);
	ERR_PRINT_ON;
	CHECK(error == ERR_INVALID_PARAMETER);
	CHECK(result.digest.is_empty());
	CHECK(result.legacy_md5.is_empty());

	REQUIRE(ContentHash::hash_buffer(data, HashingContext::HASH_XXH128, result, true) == OK);
	ERR_PRINT_OFF;
	error = ContentHash::hash_buffer(nullptr, 1, HashingContext::HASH_XXH128, result, true);
	ERR_PRINT_ON;
	CHECK(error == ERR_INVALID_PARAMETER);
	CHECK(result.digest.is_empty());
	CHECK(result.legacy_md5.is_empty());
}

TEST_CASE("[ContentHash] Buffer hashing preserves aliased input until completion") {
	const PackedByteArray data = String("abc").to_utf8_buffer();
	ContentHash::Result result;
	REQUIRE(ContentHash::hash_buffer(data, HashingContext::HASH_XXH128, result, true) == OK);
	REQUIRE(ContentHash::hash_buffer(result.digest, HashingContext::HASH_XXH128, result, true) == OK);
	CHECK(ContentHash::hex(result.digest) == "f758394eebabb2bb51ee911f78f31836");
	CHECK(ContentHash::hex(result.legacy_md5) == "d0717ffa5fdb1fffcae08c02d24db30a");

	REQUIRE(ContentHash::hash_buffer(data, HashingContext::HASH_XXH128, result, true) == OK);
	REQUIRE(ContentHash::hash_buffer(result.digest.ptr(), result.digest.size(), HashingContext::HASH_XXH128, result, true) == OK);
	CHECK(ContentHash::hex(result.digest) == "f758394eebabb2bb51ee911f78f31836");
	CHECK(ContentHash::hex(result.legacy_md5) == "d0717ffa5fdb1fffcae08c02d24db30a");
}

TEST_CASE("[ContentHash][FileAccess] File hashes preserve named algorithm APIs") {
	TemporaryFiles files;
	const String path = files.write("binary.bin", PackedByteArray({ 0, 1, 2, 0, 255, 128, 64, 0, 10, 13 }));
	const String empty_path = files.write("empty.bin", PackedByteArray());

	CHECK(FileAccess::get_md5(path) == "f4b7d698c8b61cf468622fc8934e16fb");
	CHECK(FileAccess::get_sha256(path) == "8535bb55571144ef631a1479f888bafd08757be91ff38b8cf729a154fb67e033");
	CHECK(FileAccess::get_xxh128(path) == "fecb0ee81b5443b23c61cc94e2784318");
	CHECK(FileAccess::get_hash(path, HashingContext::HASH_MD5) == FileAccess::get_md5(path));
	CHECK(FileAccess::get_hash(path, HashingContext::HASH_SHA256) == FileAccess::get_sha256(path));
	CHECK(FileAccess::get_hash(path, HashingContext::HASH_XXH128) == FileAccess::get_xxh128(path));
	CHECK(FileAccess::get_xxh128(empty_path) == "99aa06d3014798d86001c324468d497f");
	CHECK(FileAccess::get_md5(empty_path) == "d41d8cd98f00b204e9800998ecf8427e");
	CHECK(FileAccess::get_sha256(empty_path) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

	ContentHash::Result result;
	REQUIRE(ContentHash::hash_file(path, HashingContext::HASH_XXH128, result, true) == OK);
	CHECK(ContentHash::hex(result.digest) == "fecb0ee81b5443b23c61cc94e2784318");
	CHECK(ContentHash::hex(result.legacy_md5) == "f4b7d698c8b61cf468622fc8934e16fb");
}

TEST_CASE("[ContentHash] Aggregate hashes use ordered concatenated file contents") {
	TemporaryFiles files;
	const String first = files.write("aggregate_first.bin", String("ab").to_utf8_buffer());
	const String second = files.write("aggregate_second.bin", String("c").to_utf8_buffer());
	const String empty = files.write("aggregate_empty.bin", PackedByteArray());
	const Vector<String> paths = { first, empty, second };
	const Vector<String> reversed_paths = { second, first, empty };

	struct AggregateCase {
		HashingContext::HashType algorithm;
		const char *hash;
		const char *reversed_hash;
		const char *empty_hash;
	};
	const AggregateCase test_cases[] = {
		{ HashingContext::HASH_MD5, "900150983cd24fb0d6963f7d28e17f72", "16ecfd64586ec6c1ab212762c2c38a90", "d41d8cd98f00b204e9800998ecf8427e" },
		{ HashingContext::HASH_SHA256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "6548d955790a22925c1e23508ec4e2bffb8e45d80261b4b2c1f9d8c9b0d152b6", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
		{ HashingContext::HASH_XXH128, "06b05ab6733a618578af5f94892f3950", "ecf586a646efe565bf3ad3a9bd6818af", "99aa06d3014798d86001c324468d497f" },
	};

	for (const AggregateCase &test_case : test_cases) {
		ContentHash::Result result;
		REQUIRE(ContentHash::hash_files(paths, test_case.algorithm, result, true) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.hash);
		CHECK(ContentHash::hex(result.legacy_md5) == "900150983cd24fb0d6963f7d28e17f72");

		REQUIRE(ContentHash::hash_files(reversed_paths, test_case.algorithm, result) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.reversed_hash);
		CHECK(result.legacy_md5.is_empty());

		REQUIRE(ContentHash::hash_files(Vector<String>(), test_case.algorithm, result) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.empty_hash);
		CHECK(result.legacy_md5.is_empty());
	}
}

TEST_CASE("[ContentHash][FileAccess] Missing aggregate files cannot produce partial hashes") {
	TemporaryFiles files;
	const String existing = files.write("existing.bin", String("abc").to_utf8_buffer());
	const String missing = TestUtils::get_temp_path("content_hash_missing.bin");
	if (FileAccess::exists(missing)) {
		DirAccess::remove_file_or_error(missing);
	}
	const Vector<String> paths = { existing, missing, existing };
	const HashingContext::HashType algorithms[] = {
		HashingContext::HASH_MD5,
		HashingContext::HASH_SHA256,
		HashingContext::HASH_XXH128,
	};

	for (HashingContext::HashType algorithm : algorithms) {
		ContentHash::Result result;
		REQUIRE(ContentHash::hash_file(existing, algorithm, result, true) == OK);
		CHECK(ContentHash::hash_files(paths, algorithm, result, true) != OK);
		CHECK(result.digest.is_empty());
		CHECK(result.legacy_md5.is_empty());
		CHECK(FileAccess::get_hash(missing, algorithm).is_empty());
	}

	CHECK(FileAccess::get_md5(missing).is_empty());
	CHECK(FileAccess::get_sha256(missing).is_empty());
	CHECK(FileAccess::get_xxh128(missing).is_empty());

	ContentHash::Result result;
	ERR_PRINT_OFF;
	Error error = ContentHash::hash_file(existing, static_cast<HashingContext::HashType>(99), result);
	const String invalid_hash = FileAccess::get_hash(existing, static_cast<HashingContext::HashType>(99));
	ERR_PRINT_ON;
	CHECK(error == ERR_INVALID_PARAMETER);
	CHECK(result.digest.is_empty());
	CHECK(result.legacy_md5.is_empty());
	CHECK(invalid_hash.is_empty());
}

TEST_CASE("[ContentHash] Paired file hashes share an optional legacy digest") {
	TemporaryFiles files;
	const String path = files.write("pair.bin", String("abc").to_utf8_buffer());
	const String first_path = files.write("pair_first.bin", String("ab").to_utf8_buffer());
	const String second_path = files.write("pair_second.bin", String("c").to_utf8_buffer());
	const Vector<String> paths = { first_path, second_path };
	struct PairCase {
		HashingContext::HashType first_algorithm;
		HashingContext::HashType second_algorithm;
		const char *first_hash;
		const char *second_hash;
	};
	const PairCase test_cases[] = {
		{ HashingContext::HASH_SHA256, HashingContext::HASH_XXH128, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "06b05ab6733a618578af5f94892f3950" },
		{ HashingContext::HASH_XXH128, HashingContext::HASH_SHA256, "06b05ab6733a618578af5f94892f3950", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
		{ HashingContext::HASH_MD5, HashingContext::HASH_SHA256, "900150983cd24fb0d6963f7d28e17f72", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
		{ HashingContext::HASH_SHA256, HashingContext::HASH_MD5, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "900150983cd24fb0d6963f7d28e17f72" },
		{ HashingContext::HASH_XXH128, HashingContext::HASH_XXH128, "06b05ab6733a618578af5f94892f3950", "06b05ab6733a618578af5f94892f3950" },
		{ HashingContext::HASH_MD5, HashingContext::HASH_MD5, "900150983cd24fb0d6963f7d28e17f72", "900150983cd24fb0d6963f7d28e17f72" },
	};

	for (const PairCase &test_case : test_cases) {
		ContentHash::Result first_result;
		ContentHash::Result second_result;
		REQUIRE(ContentHash::hash_file_pair(path, test_case.first_algorithm, test_case.second_algorithm, first_result, second_result, true) == OK);
		CHECK(ContentHash::hex(first_result.digest) == test_case.first_hash);
		CHECK(ContentHash::hex(second_result.digest) == test_case.second_hash);
		CHECK(ContentHash::hex(first_result.legacy_md5) == "900150983cd24fb0d6963f7d28e17f72");
		CHECK(ContentHash::hex(second_result.legacy_md5) == "900150983cd24fb0d6963f7d28e17f72");

		REQUIRE(ContentHash::hash_files_pair(paths, test_case.first_algorithm, test_case.second_algorithm, first_result, second_result, true) == OK);
		CHECK(ContentHash::hex(first_result.digest) == test_case.first_hash);
		CHECK(ContentHash::hex(second_result.digest) == test_case.second_hash);
		CHECK(ContentHash::hex(first_result.legacy_md5) == "900150983cd24fb0d6963f7d28e17f72");
		CHECK(ContentHash::hex(second_result.legacy_md5) == "900150983cd24fb0d6963f7d28e17f72");

		REQUIRE(ContentHash::hash_file_pair(path, test_case.first_algorithm, test_case.second_algorithm, first_result, second_result) == OK);
		CHECK(ContentHash::hex(first_result.digest) == test_case.first_hash);
		CHECK(ContentHash::hex(second_result.digest) == test_case.second_hash);
		CHECK(first_result.legacy_md5.is_empty());
		CHECK(second_result.legacy_md5.is_empty());
	}
}

TEST_CASE("[ContentHash] A missing input clears both paired file hashes") {
	TemporaryFiles files;
	const String existing = files.write("pair_existing.bin", String("abc").to_utf8_buffer());
	const String missing = TestUtils::get_temp_path("content_hash_pair_missing.bin");
	if (FileAccess::exists(missing)) {
		DirAccess::remove_file_or_error(missing);
	}
	const Vector<String> paths = { existing, missing, existing };
	ContentHash::Result first_result;
	ContentHash::Result second_result;
	REQUIRE(ContentHash::hash_file_pair(existing, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128, first_result, second_result, true) == OK);
	CHECK(ContentHash::hash_file_pair(missing, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128, first_result, second_result, true) != OK);
	CHECK(first_result.digest.is_empty());
	CHECK(first_result.legacy_md5.is_empty());
	CHECK(second_result.digest.is_empty());
	CHECK(second_result.legacy_md5.is_empty());

	REQUIRE(ContentHash::hash_file_pair(existing, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128, first_result, second_result, true) == OK);
	CHECK(ContentHash::hash_files_pair(paths, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128, first_result, second_result, true) != OK);
	CHECK(first_result.digest.is_empty());
	CHECK(first_result.legacy_md5.is_empty());
	CHECK(second_result.digest.is_empty());
	CHECK(second_result.legacy_md5.is_empty());
}

TEST_CASE("[ContentHash] Every content algorithm can migrate to every other algorithm") {
	PackedByteArray data;
	data.resize(196625);
	uint8_t *bytes = data.ptrw();
	for (int i = 0; i < data.size(); i++) {
		bytes[i] = static_cast<uint8_t>(i % 251);
	}
	TemporaryFiles files;
	const String first = files.write("migration_first.bin", data.slice(0, 65537));
	const String second = files.write("migration_second.bin", data.slice(65537));
	const String empty = files.write("migration_empty.bin", PackedByteArray());
	const Vector<String> paths = { first, empty, second };
	const HashingContext::HashType algorithms[] = {
		HashingContext::HASH_MD5,
		HashingContext::HASH_SHA256,
		HashingContext::HASH_XXH128,
	};
	const PackedByteArray expected_md5 = HashingContext::hash_buffer(data, HashingContext::HASH_MD5);
	for (HashingContext::HashType previous_algorithm : algorithms) {
		const PackedByteArray previous_digest = HashingContext::hash_buffer(data, previous_algorithm);
		for (HashingContext::HashType target_algorithm : algorithms) {
			const PackedByteArray target_digest = HashingContext::hash_buffer(data, target_algorithm);
			for (bool legacy_md5 : { false, true }) {
				ContentHash::Result previous_result;
				ContentHash::Result target_result;
				REQUIRE(ContentHash::hash_files_pair(paths, previous_algorithm, target_algorithm, previous_result, target_result, legacy_md5) == OK);
				CHECK(previous_result.digest == previous_digest);
				CHECK(target_result.digest == target_digest);
				CHECK(previous_result.legacy_md5 == (legacy_md5 ? expected_md5 : PackedByteArray()));
				CHECK(target_result.legacy_md5 == previous_result.legacy_md5);
			}
		}
	}
}

TEST_CASE("[ContentHash] Large binary files stream across multiple chunks") {
	PackedByteArray data;
	data.resize(196625);
	uint8_t *bytes = data.ptrw();
	for (int i = 0; i < data.size(); i++) {
		bytes[i] = static_cast<uint8_t>(i % 251);
	}
	TemporaryFiles files;
	const String path = files.write("large.bin", data);
	struct LargeFileCase {
		HashingContext::HashType algorithm;
		const char *hash;
	};
	const LargeFileCase test_cases[] = {
		{ HashingContext::HASH_MD5, "f8ae484b9e16e115810337c16ff2e3e3" },
		{ HashingContext::HASH_SHA256, "4bb7439bc39bc2d0e3d6a915d7c81e38250a9c5bb320a94a19a95bba0d5fe40a" },
		{ HashingContext::HASH_XXH128, "2569386ae22da372a3a9370bdd7e7bed" },
	};

	for (const LargeFileCase &test_case : test_cases) {
		ContentHash::Result result;
		REQUIRE(ContentHash::hash_file(path, test_case.algorithm, result, true) == OK);
		CHECK(ContentHash::hex(result.digest) == test_case.hash);
		CHECK(ContentHash::hex(result.legacy_md5) == "f8ae484b9e16e115810337c16ff2e3e3");
		CHECK(FileAccess::get_hash(path, test_case.algorithm) == test_case.hash);
	}
}

} // namespace TestContentHash
