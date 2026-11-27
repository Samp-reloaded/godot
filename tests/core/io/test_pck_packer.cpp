/**************************************************************************/
/*  test_pck_packer.cpp                                                   */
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

TEST_FORCE_LINK(test_pck_packer)

#include "core/config/engine.h"
#include "core/io/content_hash.h"
#include "core/io/delta_encoding.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/file_access_pack.h"
#include "core/io/pck_packer.h"
#include "core/os/os.h"
#include "core/variant/array.h"
#include "core/variant/dictionary.h"
#include "core/version.h"
#include "modules/modules_enabled.gen.h"
#include "tests/test_tools.h"
#include "tests/test_utils.h"

namespace TestPCKPacker {

struct MountedPathCleanup {
	Vector<String> paths;

	~MountedPathCleanup() {
		for (const String &path : paths) {
			PackedData::get_singleton()->remove_path(path);
		}
	}
};

// Keep these fixtures independent of PCKPacker so legacy readers are tested
// against their original directory layouts rather than the current writer.
static Error write_legacy_pack(const String &p_path, uint32_t p_version, const String &p_resource_path, const PackedByteArray &p_data) {
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE);
	ERR_FAIL_COND_V(file.is_null(), ERR_CANT_CREATE);
	file->store_32(PACK_HEADER_MAGIC);
	file->store_32(p_version);
	file->store_32(GODOT_VERSION_MAJOR);
	file->store_32(GODOT_VERSION_MINOR);
	file->store_32(GODOT_VERSION_PATCH);
	file->store_32(PACK_REL_FILEBASE);
	file->store_64(512);
	if (p_version >= PACK_FORMAT_VERSION_V3) {
		file->store_64(256);
	}
	for (int i = 0; i < 16; i++) {
		file->store_32(0);
	}
	if (p_version >= PACK_FORMAT_VERSION_V3) {
		while (file->get_position() < 256) {
			file->store_8(0);
		}
	}
	file->store_32(1);
	CharString path = p_resource_path.trim_prefix("res://").utf8();
	file->store_32(path.length());
	file->store_buffer((const uint8_t *)path.ptr(), path.length());
	file->store_64(0);
	file->store_64(p_data.size());
	file->store_buffer(HashingContext::hash_buffer(p_data, HashingContext::HASH_MD5));
	file->store_32(0);
	while (file->get_position() < 512) {
		file->store_8(0);
	}
	file->store_buffer(p_data);
	return file->get_error();
}

TEST_CASE("[PCKPacker] Pack an empty PCK file") {
	PCKPacker pck_packer;
	const String output_pck_path = TestUtils::get_temp_path("output_empty.pck");
	CHECK_MESSAGE(
			pck_packer.pck_start(output_pck_path) == OK,
			"Starting a PCK file should return an OK error code.");

	CHECK_MESSAGE(
			pck_packer.flush() == OK,
			"Flushing the PCK should return an OK error code.");

	Error err;
	Ref<FileAccess> f = FileAccess::open(output_pck_path, FileAccess::READ, &err);
	CHECK_MESSAGE(
			err == OK,
			"The generated empty PCK file should be opened successfully.");
	CHECK_MESSAGE(
			f->get_length() >= 100,
			"The generated empty PCK file shouldn't be too small (it should have the PCK header).");
	CHECK_MESSAGE(
			f->get_length() <= 500,
			"The generated empty PCK file shouldn't be too large.");
}

TEST_CASE("[PCKPacker] Pack empty with zero alignment invalid") {
	PCKPacker pck_packer;
	const String output_pck_path = TestUtils::get_temp_path("output_empty.pck");
	ERR_PRINT_OFF;
	CHECK_MESSAGE(pck_packer.pck_start(output_pck_path, 0) != OK, "PCK with zero alignment should fail.");
	ERR_PRINT_ON;
}

TEST_CASE("[PCKPacker] Pack empty with invalid key") {
	PCKPacker pck_packer;
	const String output_pck_path = TestUtils::get_temp_path("output_empty.pck");
	ERR_PRINT_OFF;
	CHECK_MESSAGE(pck_packer.pck_start(output_pck_path, 32, "") != OK, "PCK with invalid key should fail.");
	ERR_PRINT_ON;
}

TEST_CASE("[PCKPacker] Pack a PCK file with some files and directories") {
	PCKPacker pck_packer;
	const String output_pck_path = TestUtils::get_temp_path("output_with_files.pck");
	CHECK_MESSAGE(
			pck_packer.pck_start(output_pck_path) == OK,
			"Starting a PCK file should return an OK error code.");

	const String base_dir = OS::get_singleton()->get_executable_path().get_base_dir();

	CHECK_MESSAGE(
			pck_packer.add_file("version.py", base_dir.path_join("../version.py"), "version.py") == OK,
			"Adding a file to the PCK should return an OK error code.");
	CHECK_MESSAGE(
			pck_packer.add_file("some/directories with spaces/to/create/icon.png", base_dir.path_join("../misc/logo/icon.png")) == OK,
			"Adding a file to a new subdirectory in the PCK should return an OK error code.");
	CHECK_MESSAGE(
			pck_packer.add_file("some/directories with spaces/to/create/icon.svg", base_dir.path_join("../misc/logo/icon.svg")) == OK,
			"Adding a file to an existing subdirectory in the PCK should return an OK error code.");
	CHECK_MESSAGE(
			pck_packer.add_file("some/directories with spaces/to/create/icon.png", base_dir.path_join("../misc/logo/logo.png")) == OK,
			"Overriding a non-flushed file to an existing subdirectory in the PCK should return an OK error code.");
	CHECK_MESSAGE(
			pck_packer.add_file_from_buffer("buffer/new.txt", String("Hello world!").to_utf8_buffer()) == OK,
			"Adding a file from a buffer to the PCK in a new subdirectory should return an OK error code.");
	CHECK_MESSAGE(
			pck_packer.flush() == OK,
			"Flushing the PCK should return an OK error code.");

	Error err;
	Ref<FileAccess> f = FileAccess::open(output_pck_path, FileAccess::READ, &err);
	CHECK_MESSAGE(
			err == OK,
			"The generated non-empty PCK file should be opened successfully.");
	CHECK_MESSAGE(
			f->get_length() >= 18000,
			"The generated non-empty PCK file should be large enough to actually hold the contents specified above.");
	CHECK_MESSAGE(
			f->get_length() <= 27000,
			"The generated non-empty PCK file shouldn't be too large.");
}

TEST_CASE("[PCKPacker] Preplanned packs hash the finalized byte stream") {
	constexpr int direct_bytes = 16 * 1024;
	constexpr int small_member_count = 320;
	PackedByteArray first;
	REQUIRE(first.resize_uninitialized(7 + direct_bytes + 6) == OK);
	uint8_t *first_bytes = first.ptrw();
	for (int index = 0; index < first.size(); ++index) {
		first_bytes[index] = uint8_t(index);
	}
	const PackedByteArray second = String("second member").to_utf8_buffer();
	const Span<uint8_t> parts[] = {
		{ first.ptr(), 7 },
		{ first.ptr() + 7, direct_bytes },
		{ first.ptr() + 7 + direct_bytes, 6 },
	};
	const Span<uint8_t> whole[] = { { second.ptr(), uint64_t(second.size()) } };
	const uint64_t aligned_payload_size = direct_bytes + 32 + small_member_count * 32;

	for (const auto algorithm : { HashingContext::HASH_MD5, HashingContext::HASH_XXH128 }) {
		const String ordinary_path = TestUtils::get_temp_path("preplanned_reference.pck");
		const String preplanned_path = TestUtils::get_temp_path("preplanned_hashed.pck");
		PCKPacker writer;
		writer.set_hash_algorithm(algorithm);
		REQUIRE(writer.pck_start(ordinary_path) == OK);
		REQUIRE(writer.add_file_from_buffer("res://texture/sub/first.res", first) == OK);
		for (int index = 0; index < small_member_count; ++index) {
			REQUIRE(writer.add_file_from_buffer(vformat("res://texture/sub/small-member-%d.res", index), second) == OK);
		}
		REQUIRE(writer.flush() == OK);

		REQUIRE(writer.pck_start_preplanned(preplanned_path, aligned_payload_size) == OK);
		REQUIRE(writer.add_file_from_spans("res://texture/sub/first.res", parts) == OK);
		for (int index = 0; index < small_member_count; ++index) {
			REQUIRE(writer.add_file_from_spans(vformat("res://texture/sub/small-member-%d.res", index), whole) == OK);
		}
		REQUIRE(writer.flush() == OK);

		uint64_t size = 0;
		PackedByteArray digest;
		REQUIRE(writer.get_written_digest(size, digest));
		const PackedByteArray bytes = FileAccess::get_file_as_bytes(preplanned_path);
		CHECK(bytes == FileAccess::get_file_as_bytes(ordinary_path));
		CHECK(size == uint64_t(bytes.size()));
		ContentHash::Result exact;
		REQUIRE(ContentHash::hash_buffer(bytes, HashingContext::HASH_XXH128, exact) == OK);
		CHECK(digest == exact.digest);
	}
}

#ifdef MODULE_SAMP_PROFILER_ENABLED
TEST_CASE("[PCKPacker] Native pack payload receipts match raw members in V4 and V5") {
	Object *profiler = Engine::get_singleton()->get_singleton_object(SNAME("SampProfiler"));
	REQUIRE(profiler != nullptr);
	const PackedByteArray source = String("abc").to_utf8_buffer();
	const Dictionary payload = profiler->call(SNAME("inspect_binary_pack_payload"), source);
	CHECK(int64_t(payload["size"]) == source.size());
	CHECK(String(payload["xxh128"]) == "06b05ab6733a618578af5f94892f3950");
	CHECK(PackedByteArray(payload["bytes"]) == source);
	Array members;
	members.push_back(Dictionary{ { "path", "res://pack-payload-fixture/raw.res" }, { "bytes", payload["bytes"] } });

	for (bool use_xxh128 : { false, true }) {
		const String path = TestUtils::get_temp_path(use_xxh128 ? "native_raw_v5.pck" : "native_raw_v4.pck");
		if (FileAccess::exists(path)) {
			REQUIRE(DirAccess::remove_absolute(path) == OK);
		}
		const Dictionary pack = profiler->call(SNAME("write_binary_texture_pack_members"), path, members, use_xxh128);
		REQUIRE(int(pack["error"]) == OK);
		CHECK(PackedInt64Array(pack["member_sizes"]) == PackedInt64Array{ source.size() });
		CHECK(ContentHash::hex(pack["member_digests"]) == (use_xxh128 ? String(payload["xxh128"]) : String("900150983cd24fb0d6963f7d28e17f72")));

		const PackedByteArray image = FileAccess::get_file_as_bytes(path);
		CHECK(int64_t(pack["pack_size"]) == image.size());
		ContentHash::Result digest;
		REQUIRE(ContentHash::hash_buffer(image, HashingContext::HASH_XXH128, digest) == OK);
		CHECK(PackedByteArray(pack["pack_digest"]) == digest.digest);

		Ref<FileAccess> file = FileAccess::open(path, FileAccess::READ);
		REQUIRE(file.is_valid());
		file->seek(4);
		CHECK(file->get_32() == (use_xxh128 ? PACK_FORMAT_VERSION_V5 : PACK_FORMAT_VERSION_V4));
		file->seek(24);
		const uint64_t file_base = file->get_64();
		file->seek(file_base);
		CHECK(file->get_buffer(source.size()) == source);
		file.unref();
		REQUIRE(DirAccess::remove_absolute(path) == OK);
	}
}
#endif

TEST_CASE("[PCKPacker] Content hash algorithms survive pack round trips") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const HashingContext::HashType algorithms[] = { HashingContext::HASH_MD5, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128 };
	const char *expected_hashes[] = {
		"900150983cd24fb0d6963f7d28e17f72",
		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
		"06b05ab6733a618578af5f94892f3950",
	};
	const PackedByteArray data = String("abc").to_utf8_buffer();
	const String resource_path = "res://__pck_hash_test/round_trip.txt";
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(resource_path);
	for (int i = 0; i < 3; i++) {
		for (bool encrypted : { false, true }) {
			PCKPacker packer;
			packer.set_hash_algorithm(algorithms[i]);
			const String output_path = TestUtils::get_temp_path(vformat("hash_%d_%d.pck", i, int(encrypted)));
			REQUIRE(packer.pck_start(output_path, 32, String("0").repeat(64), encrypted) == OK);
			REQUIRE(packer.add_file_from_buffer(resource_path, data, encrypted) == OK);
			REQUIRE(packer.flush() == OK);

			Ref<FileAccess> raw_pack = FileAccess::open(output_path, FileAccess::READ);
			REQUIRE(raw_pack.is_valid());
			raw_pack->seek(4);
			CHECK(raw_pack->get_32() == (i == 0 ? PACK_FORMAT_VERSION_V4 : PACK_FORMAT_VERSION_V5));
			if (i != 0) {
				raw_pack->seek(72);
				CHECK(raw_pack->get_32() == (uint32_t)i);
			}
			raw_pack.unref();

			REQUIRE(packed_data->add_pack(output_path, true, 0) == OK);
			HashingContext::HashType stored_algorithm = HashingContext::HASH_MD5;
			CHECK(ContentHash::hex(packed_data->get_file_content_hash(resource_path, stored_algorithm)) == expected_hashes[i]);
			CHECK(stored_algorithm == algorithms[i]);
			CHECK(packed_data->get_file_hash(resource_path).is_empty() == (i != 0));
			Ref<FileAccess> restored = packed_data->try_open_path(resource_path);
			REQUIRE(restored.is_valid());
			CHECK(restored->get_buffer(restored->get_length()) == data);
		}
	}
}

TEST_CASE("[PCKPacker] Original v2 v3 and v4 layouts remain readable") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const String resource_path = "res://__pck_hash_test/legacy.txt";
	const PackedByteArray data = String("legacy pack content").to_utf8_buffer();
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(resource_path);
	for (uint32_t version = PACK_FORMAT_VERSION_V2; version <= PACK_FORMAT_VERSION_V4; version++) {
		const String output_path = TestUtils::get_temp_path(vformat("legacy_v%d.pck", version));
		REQUIRE(write_legacy_pack(output_path, version, resource_path, data) == OK);
		REQUIRE(packed_data->add_pack(output_path, true, 0) == OK);
		HashingContext::HashType algorithm = HashingContext::HASH_XXH128;
		CHECK(packed_data->get_file_content_hash(resource_path, algorithm) == HashingContext::hash_buffer(data, HashingContext::HASH_MD5));
		CHECK(algorithm == HashingContext::HASH_MD5);
		CHECK_FALSE(packed_data->get_file_hash(resource_path).is_empty());
		Ref<FileAccess> restored = packed_data->try_open_path(resource_path);
		REQUIRE(restored.is_valid());
		CHECK(restored->get_buffer(restored->get_length()) == data);
	}
}

TEST_CASE("[PCKPacker] Zero padded directory paths decode without replacement characters") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const PackedByteArray data = String("padding regression").to_utf8_buffer();
	MountedPathCleanup cleanup;
	for (int i = 0; i < 4; i++) {
		cleanup.paths.push_back("res://__pck_hash_test/padding/" + String("a").repeat(i + 1) + ".bin");
	}
	const HashingContext::HashType algorithms[] = { HashingContext::HASH_MD5, HashingContext::HASH_XXH128 };
	for (HashingContext::HashType algorithm : algorithms) {
		PCKPacker packer;
		packer.set_hash_algorithm(algorithm);
		const String pack_path = TestUtils::get_temp_path(vformat("hash_padding_%d.pck", int(algorithm)));
		REQUIRE(packer.pck_start(pack_path) == OK);
		for (const String &path : cleanup.paths) {
			REQUIRE(packer.add_file_from_buffer(path, data) == OK);
		}
		REQUIRE(packer.flush() == OK);
		ErrorDetector errors;
		REQUIRE(packed_data->add_pack(pack_path, true, 0) == OK);
		CHECK_FALSE(errors.has_error);
		const HashSet<String> mounted_paths = packed_data->get_file_paths();
		for (const String &path : cleanup.paths) {
			CHECK(packed_data->has_path(path));
			CHECK(mounted_paths.has(path.trim_prefix("res://")));
			Ref<FileAccess> restored = packed_data->try_open_path(path);
			REQUIRE(restored.is_valid());
			CHECK(restored->get_buffer(restored->get_length()) == data);
		}
		for (const String &path : mounted_paths) {
			if (path.begins_with("__pck_hash_test/padding/")) {
				CHECK(path.find_char(0xfffd) == -1);
			}
		}
	}
}

TEST_CASE("[PCKPacker] New hash patches replace and remove legacy pack files") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const String replaced_path = "res://__pck_hash_test/replaced.txt";
	const String removed_path = "res://__pck_hash_test/removed.txt";
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(replaced_path);
	cleanup.paths.push_back(removed_path);
	const PackedByteArray old_data = String("before").to_utf8_buffer();
	const PackedByteArray new_data = String("after").to_utf8_buffer();
	PCKPacker base;
	const String base_path = TestUtils::get_temp_path("hash_patch_base.pck");
	REQUIRE(base.pck_start(base_path) == OK);
	REQUIRE(base.add_file_from_buffer(replaced_path, old_data) == OK);
	REQUIRE(base.add_file_from_buffer(removed_path, old_data) == OK);
	REQUIRE(base.flush() == OK);
	REQUIRE(packed_data->add_pack(base_path, true, 0) == OK);

	PCKPacker patch;
	patch.set_hash_algorithm(HashingContext::HASH_XXH128);
	const String patch_path = TestUtils::get_temp_path("hash_patch.pck");
	REQUIRE(patch.pck_start(patch_path) == OK);
	REQUIRE(patch.add_file_from_buffer(replaced_path, new_data) == OK);
	REQUIRE(patch.add_file_removal(removed_path) == OK);
	REQUIRE(patch.flush() == OK);
	REQUIRE(packed_data->add_pack(patch_path, true, 0) == OK);
	CHECK_FALSE(packed_data->has_path(removed_path));
	CHECK(packed_data->get_file_hash(replaced_path).is_empty());
	Ref<FileAccess> restored = packed_data->try_open_path(replaced_path);
	REQUIRE(restored.is_valid());
	CHECK(restored->get_buffer(restored->get_length()) == new_data);
}

TEST_CASE("[PCKPacker] Mixed hash delta chains retain payload hashes and restore final bytes") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const String resource_path = "res://__pck_hash_test/delta.txt";
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(resource_path);
	PackedByteArray data = String("generated geometry data").repeat(64).to_utf8_buffer();
	PCKPacker base;
	const String base_path = TestUtils::get_temp_path("hash_delta_base.pck");
	REQUIRE(base.pck_start(base_path) == OK);
	REQUIRE(base.add_file_from_buffer(resource_path, data) == OK);
	REQUIRE(base.flush() == OK);
	REQUIRE(packed_data->add_pack(base_path, true, 0) == OK);
	const HashingContext::HashType algorithms[] = { HashingContext::HASH_XXH128, HashingContext::HASH_SHA256 };
	for (int i = 0; i < 2; i++) {
		PackedByteArray next_data = data;
		next_data.set(i * 128, 'A' + i);
		PackedByteArray delta;
		REQUIRE(DeltaEncoding::encode_delta(data, next_data, delta, 1) == OK);
		PCKPacker patch;
		patch.set_hash_algorithm(algorithms[i]);
		const String patch_path = TestUtils::get_temp_path(vformat("hash_delta_%d.pck", i));
		REQUIRE(patch.pck_start(patch_path) == OK);
		REQUIRE(patch.add_file_from_buffer(resource_path, delta) == OK);
		REQUIRE(patch.flush() == OK);
		// PCKPacker has no delta API; the export writer sets this same flag.
		Ref<FileAccess> patch_file = FileAccess::open(patch_path, FileAccess::READ_WRITE);
		REQUIRE(patch_file.is_valid());
		patch_file->seek_end(-4);
		patch_file->store_32(PACK_FILE_DELTA);
		patch_file.unref();
		REQUIRE(packed_data->add_pack(patch_path, true, 0) == OK);
		const Vector<PackedData::PackedFile> patches = packed_data->get_delta_patches(resource_path);
		REQUIRE(patches.size() == i + 1);
		CHECK(patches[i].hash_algorithm == algorithms[i]);
		CHECK(patches[i].digest == HashingContext::hash_buffer(delta, algorithms[i]));
		Ref<FileAccess> restored = packed_data->try_open_path(resource_path);
		REQUIRE(restored.is_valid());
		CHECK(restored->get_buffer(restored->get_length()) == next_data);
		data = next_data;
	}
}

TEST_CASE("[PCKPacker] V5 offsets remain relative when a pack is embedded") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const String resource_path = "res://__pck_hash_test/embedded.txt";
	const PackedByteArray data = String("embedded generated content").to_utf8_buffer();
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(resource_path);
	PCKPacker packer;
	packer.set_hash_algorithm(HashingContext::HASH_XXH128);
	const String pack_path = TestUtils::get_temp_path("hash_embedded_source.pck");
	REQUIRE(packer.pck_start(pack_path) == OK);
	REQUIRE(packer.add_file_from_buffer(resource_path, data) == OK);
	REQUIRE(packer.flush() == OK);
	const String embedded_path = TestUtils::get_temp_path("hash_embedded.bin");
	Ref<FileAccess> embedded = FileAccess::open(embedded_path, FileAccess::WRITE);
	REQUIRE(embedded.is_valid());
	for (int i = 0; i < 64; i++) {
		embedded->store_8(0);
	}
	embedded->store_buffer(FileAccess::get_file_as_bytes(pack_path));
	embedded.unref();
	REQUIRE(packed_data->add_pack(embedded_path, true, 64) == OK);
	Ref<FileAccess> restored = packed_data->try_open_path(resource_path);
	REQUIRE(restored.is_valid());
	CHECK(restored->get_buffer(restored->get_length()) == data);
}

TEST_CASE("[PCKPacker] Reject malformed content hash metadata without mounting files") {
	PackedData *packed_data = PackedData::get_singleton();
	REQUIRE(packed_data != nullptr);
	const String first_path = "res://__pck_hash_test/truncated_first.txt";
	const String second_path = "res://__pck_hash_test/truncated_second.txt";
	MountedPathCleanup cleanup;
	cleanup.paths.push_back(first_path);
	cleanup.paths.push_back(second_path);
	PCKPacker packer;
	packer.set_hash_algorithm(HashingContext::HASH_XXH128);
	const String valid_path = TestUtils::get_temp_path("hash_valid.pck");
	REQUIRE(packer.pck_start(valid_path) == OK);
	REQUIRE(packer.add_file_from_buffer(first_path, String("one").to_utf8_buffer()) == OK);
	REQUIRE(packer.add_file_from_buffer(second_path, String("two").to_utf8_buffer()) == OK);
	REQUIRE(packer.flush() == OK);
	const PackedByteArray valid_data = FileAccess::get_file_as_bytes(valid_path);
	REQUIRE(valid_data.size() > 104);
	for (int corruption = 0; corruption < 3; corruption++) {
		PackedByteArray malformed_data = valid_data;
		if (corruption == 0) {
			malformed_data.set(72, 99); // Unknown v5 algorithm.
		} else if (corruption == 1) {
			malformed_data.resize(74); // Incomplete v5 hash header.
		} else {
			malformed_data.resize(valid_data.size() - 1); // Missing final directory byte.
		}
		const String malformed_path = TestUtils::get_temp_path(vformat("hash_malformed_%d.pck", corruption));
		Ref<FileAccess> output = FileAccess::open(malformed_path, FileAccess::WRITE);
		REQUIRE(output.is_valid());
		output->store_buffer(malformed_data);
		output.unref();
		ERR_PRINT_OFF;
		CHECK(packed_data->add_pack(malformed_path, true, 0) != OK);
		ERR_PRINT_ON;
		CHECK_FALSE(packed_data->has_path(first_path));
		CHECK_FALSE(packed_data->has_path(second_path));
	}
}

TEST_CASE("[PCKPacker] Hash selection is validated and fixed while a pack is open") {
	PCKPacker packer;
	CHECK(packer.get_hash_algorithm() == HashingContext::HASH_MD5);
	ERR_PRINT_OFF;
	packer.set_hash_algorithm(HashingContext::HASH_SHA1);
	ERR_PRINT_ON;
	CHECK(packer.get_hash_algorithm() == HashingContext::HASH_MD5);
	packer.set_hash_algorithm(HashingContext::HASH_XXH128);
	REQUIRE(packer.pck_start(TestUtils::get_temp_path("hash_selection.pck")) == OK);
	ERR_PRINT_OFF;
	packer.set_hash_algorithm(HashingContext::HASH_SHA256);
	ERR_PRINT_ON;
	CHECK(packer.get_hash_algorithm() == HashingContext::HASH_XXH128);
	REQUIRE(packer.flush() == OK);
	packer.set_hash_algorithm(HashingContext::HASH_SHA256);
	CHECK(packer.get_hash_algorithm() == HashingContext::HASH_SHA256);
}

} // namespace TestPCKPacker
