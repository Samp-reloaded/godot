/**************************************************************************/
/*  test_export_content_hash.cpp                                          */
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

TEST_FORCE_LINK(test_export_content_hash)

#ifdef TOOLS_ENABLED

#include "core/config/project_settings.h"
#include "core/io/config_file.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/file_access_pack.h"
#include "core/io/marshalls.h"
#include "editor/export/editor_export_platform.h"
#include "editor/export/export_content_hash_cache.h"
#include "tests/test_utils.h"

namespace TestExportContentHash {

struct Fixture {
	String directory;
	String source;
	String converted;

	explicit Fixture(const String &p_name) {
		directory = TestUtils::get_temp_path(p_name);
		DirAccess::make_dir_recursive_absolute(directory);
		source = directory.path_join("source.tres");
		converted = directory.path_join("converted.res");
	}

	~Fixture() {
		const char *files[] = { "source.tres", "source.tres.import", "converted.res", "file_cache", "file_cache_v2", "project.binary" };
		for (const char *name : files) {
			const String path = directory.path_join(name);
			if (FileAccess::exists(path)) {
				DirAccess::remove_absolute(path);
			}
		}
		DirAccess::remove_absolute(directory);
	}
};

static Error write_text(const String &p_path, const String &p_text) {
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE);
	ERR_FAIL_COND_V(file.is_null(), ERR_CANT_CREATE);
	file->store_string(p_text);
	return file->get_error();
}

struct SettingSnapshot {
	String key;
	Variant value;

	explicit SettingSnapshot(const String &p_key) :
			key(p_key) {
		ProjectSettings *settings = ProjectSettings::get_singleton();
		if (settings->has_setting(key)) {
			value = settings->get_setting(key);
		}
	}

	~SettingSnapshot() {
		ProjectSettings::get_singleton()->set_setting(key, value);
	}
};

static Error read_binary_settings(const String &p_path, HashMap<String, Variant> &r_settings) {
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ);
	ERR_FAIL_COND_V(file.is_null(), ERR_CANT_OPEN);
	const PackedByteArray header = file->get_buffer(4);
	ERR_FAIL_COND_V(header.size() != 4 || memcmp(header.ptr(), "ECFG", 4) != 0, ERR_FILE_CORRUPT);
	const uint32_t count = file->get_32();
	for (uint32_t i = 0; i < count; i++) {
		const String key = file->get_pascal_string();
		const uint32_t size = file->get_32();
		const PackedByteArray bytes = file->get_buffer(size);
		ERR_FAIL_COND_V(uint32_t(bytes.size()) != size, ERR_FILE_CORRUPT);
		Variant value;
		RETURN_IF_ERROR(decode_variant(value, bytes.ptr(), bytes.size(), nullptr, true));
		r_settings[key] = value;
	}
	return OK;
}

TEST_CASE("[Editor][ExportContentHash] Exported shader hash policy matches baked data without changing project settings") {
	Fixture fixture("export_shader_hash_policy");
	const String key = "rendering/shader_compiler/shader_cache/hash_algorithm";
	const String feature_key = key + ".hash_test";
	SettingSnapshot restore_hash(key);
	SettingSnapshot restore_feature(feature_key);
	SettingSnapshot restore_project_features("application/config/features");
	ProjectSettings *settings = ProjectSettings::get_singleton();
	settings->set_setting(key, int(HashingContext::HASH_SHA256));
	settings->set_setting(feature_key, int(HashingContext::HASH_SHA256));
	HashMap<String, Variant> exported;
	exported[key + ".custom_platform"] = int(HashingContext::HASH_SHA256);
	exported["test/export_only"] = "preserved";
	EditorExportPlatform::apply_shader_cache_hash_override(exported, HashingContext::HASH_XXH128);
	CHECK(int(settings->get_setting(key)) == HashingContext::HASH_SHA256);
	CHECK(int(settings->get_setting(feature_key)) == HashingContext::HASH_SHA256);
	CHECK(int(exported[key]) == HashingContext::HASH_XXH128);
	CHECK(int(exported[feature_key]) == HashingContext::HASH_XXH128);
	CHECK(int(exported[key + ".custom_platform"]) == HashingContext::HASH_XXH128);
	const String binary_path = fixture.directory.path_join("project.binary");
	REQUIRE(settings->save_custom(binary_path, exported, Vector<String>(), false) == OK);
	HashMap<String, Variant> decoded;
	REQUIRE(read_binary_settings(binary_path, decoded) == OK);
	CHECK(int(decoded[key]) == HashingContext::HASH_XXH128);
	CHECK(int(decoded[feature_key]) == HashingContext::HASH_XXH128);
	CHECK(int(decoded[key + ".custom_platform"]) == HashingContext::HASH_XXH128);
	CHECK(String(decoded["test/export_only"]) == "preserved");
	CHECK(int(settings->get_setting(key)) == HashingContext::HASH_SHA256);
	CHECK(int(settings->get_setting(feature_key)) == HashingContext::HASH_SHA256);
}

TEST_CASE("[Editor][ExportContentHash] Legacy cache migrates without regenerating converted content") {
	Fixture fixture("export_hash_legacy_migration");
	REQUIRE(write_text(fixture.source, "source bytes") == OK);
	REQUIRE(write_text(fixture.source + ".import", "import settings") == OK);
	REQUIRE(write_text(fixture.converted, "already converted") == OK);
	const String original_output = FileAccess::get_sha256(fixture.converted);
	const String md5 = FileAccess::get_md5(fixture.source) + FileAccess::get_md5(fixture.source + ".import");
	REQUIRE(write_text(fixture.directory.path_join("file_cache"), fixture.source + "::" + md5 + "::0::" + fixture.converted + "\n") == OK);

	HashMap<String, ExportContentHashCache::Entry> entries;
	REQUIRE(ExportContentHashCache::load(fixture.directory, entries) == OK);
	REQUIRE(entries.has(fixture.source));
	CHECK(entries[fixture.source].legacy);
	bool matches = false;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entries[fixture.source], matches) == OK);
	REQUIRE(matches);
	CHECK(entries[fixture.source].algorithm == HashingContext::HASH_XXH128);
	CHECK(entries[fixture.source].saved_path == fixture.converted);
	CHECK(FileAccess::get_sha256(fixture.converted) == original_output);
	REQUIRE(ExportContentHashCache::save(fixture.directory, entries, false) == OK);
	CHECK_FALSE(FileAccess::exists(fixture.directory.path_join("file_cache")));

	entries.clear();
	REQUIRE(ExportContentHashCache::load(fixture.directory, entries) == OK);
	REQUIRE(entries.has(fixture.source));
	CHECK_FALSE(entries[fixture.source].legacy);
	CHECK(entries[fixture.source].source_hash == FileAccess::get_xxh128(fixture.source));
	CHECK(entries[fixture.source].legacy_md5.is_empty());
}

TEST_CASE("[Editor][ExportContentHash] Changed source cannot become a trusted migrated baseline") {
	Fixture fixture("export_hash_mismatch");
	REQUIRE(write_text(fixture.source, "old source") == OK);
	ExportContentHashCache::Entry entry;
	REQUIRE(ExportContentHashCache::capture(fixture.source, HashingContext::HASH_MD5, false, entry) == OK);
	const String old_hash = entry.source_hash;
	REQUIRE(write_text(fixture.source, "new source") == OK);
	bool matches = true;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entry, matches) == OK);
	CHECK_FALSE(matches);
	CHECK(entry.algorithm == HashingContext::HASH_MD5);
	CHECK(entry.source_hash == old_hash);
}

TEST_CASE("[Editor][ExportContentHash] Compatibility MD5 can be disabled and restored after verification") {
	Fixture fixture("export_hash_compatibility");
	REQUIRE(write_text(fixture.source, "source") == OK);
	REQUIRE(write_text(fixture.source + ".import", "settings") == OK);
	ExportContentHashCache::Entry entry;
	REQUIRE(ExportContentHashCache::capture(fixture.source, HashingContext::HASH_XXH128, false, entry) == OK);
	CHECK(entry.legacy_md5.is_empty());
	bool matches = false;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, true, entry, matches) == OK);
	REQUIRE(matches);
	CHECK(entry.legacy_md5 == FileAccess::get_md5(fixture.source) + FileAccess::get_md5(fixture.source + ".import"));
	HashMap<String, ExportContentHashCache::Entry> entries;
	entries[fixture.source] = entry;
	REQUIRE(ExportContentHashCache::save(fixture.directory, entries, true) == OK);
	CHECK(FileAccess::exists(fixture.directory.path_join("file_cache")));
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entries[fixture.source], matches) == OK);
	CHECK(matches);
	CHECK(entries[fixture.source].legacy_md5.is_empty());
	REQUIRE(ExportContentHashCache::save(fixture.directory, entries, false) == OK);
	CHECK_FALSE(FileAccess::exists(fixture.directory.path_join("file_cache")));
}

TEST_CASE("[Editor][ExportContentHash] Disabling compatibility validates content even when timestamps match") {
	Fixture fixture("export_hash_disable_validation");
	REQUIRE(write_text(fixture.source, "old source") == OK);
	ExportContentHashCache::Entry entry;
	REQUIRE(ExportContentHashCache::capture(fixture.source, HashingContext::HASH_XXH128, true, entry) == OK);
	REQUIRE(write_text(fixture.source, "new source") == OK);
	entry.source_modified_time = FileAccess::get_modified_time(fixture.source);
	bool matches = true;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entry, matches) == OK);
	CHECK_FALSE(matches);
}

TEST_CASE("[Editor][ExportContentHash] Damaged primary metadata does not use a legacy mirror") {
	Fixture fixture("export_hash_corrupt_primary");
	REQUIRE(write_text(fixture.source, "source") == OK);
	const String md5 = FileAccess::get_md5(fixture.source);
	REQUIRE(write_text(fixture.directory.path_join("file_cache"), fixture.source + "::" + md5 + "::0::\n") == OK);
	REQUIRE(write_text(fixture.directory.path_join("file_cache_v2"), "[_cache]\nversion=99\n") == OK);
	HashMap<String, ExportContentHashCache::Entry> entries;
	ERR_PRINT_OFF;
	const Error error = ExportContentHashCache::load(fixture.directory, entries);
	ERR_PRINT_ON;
	CHECK(error == ERR_FILE_UNRECOGNIZED);
	CHECK(entries.is_empty());
}

TEST_CASE("[Editor][ExportContentHash] Import metadata participates in cache validity") {
	Fixture fixture("export_hash_import_changes");
	REQUIRE(write_text(fixture.source, "source") == OK);
	REQUIRE(write_text(fixture.source + ".import", "old settings") == OK);
	ExportContentHashCache::Entry entry;
	REQUIRE(ExportContentHashCache::capture(fixture.source, HashingContext::HASH_XXH128, false, entry) == OK);
	REQUIRE(write_text(fixture.source + ".import", "new settings") == OK);
	// Force a full validation independently of the filesystem timestamp resolution.
	entry.import_modified_time = 0;
	bool matches = true;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entry, matches) == OK);
	CHECK_FALSE(matches);
}

TEST_CASE("[Editor][ExportContentHash] SHA256 cache can migrate to XXH128 after validating the old fingerprint") {
	Fixture fixture("export_hash_sha256_migration");
	REQUIRE(write_text(fixture.source, "source bytes") == OK);
	ExportContentHashCache::Entry entry;
	REQUIRE(ExportContentHashCache::capture(fixture.source, HashingContext::HASH_SHA256, false, entry) == OK);
	bool matches = false;
	REQUIRE(ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entry, matches) == OK);
	CHECK(matches);
	CHECK(entry.algorithm == HashingContext::HASH_XXH128);
	CHECK(entry.source_hash == FileAccess::get_xxh128(fixture.source));
	REQUIRE(DirAccess::remove_absolute(fixture.source) == OK);
	ERR_PRINT_OFF;
	const Error missing_error = ExportContentHashCache::refresh(fixture.source, HashingContext::HASH_XXH128, false, entry, matches);
	ERR_PRINT_ON;
	CHECK(missing_error != OK);
	CHECK_FALSE(matches);
}

TEST_CASE("[Editor][ExportContentHash] Export headers and directories roundtrip with the selected content digest") {
	Fixture fixture("export_hash_pack_roundtrip");
	const HashingContext::HashType algorithms[] = { HashingContext::HASH_MD5, HashingContext::HASH_SHA256, HashingContext::HASH_XXH128 };
	for (HashingContext::HashType algorithm : algorithms) {
		const String path = fixture.directory.path_join(vformat("pack_%d.pck", int(algorithm)));
		const String resource_path = vformat("res://export_hash_pack_%d.bin", int(algorithm));
		const PackedByteArray payload = String("exported original content").to_utf8_buffer();
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
		REQUIRE(file.is_valid());
		uint64_t file_base_offset = 0;
		uint64_t directory_offset = 0;
		REQUIRE(EditorExportPlatform::_store_header(file, false, false, file_base_offset, directory_offset, String(), algorithm));
		REQUIRE(file->get_position() == 104);
		const uint64_t file_base = file->get_position();
		file->store_buffer(payload);
		const uint64_t directory_base = file->get_position();
		file->seek(file_base_offset);
		file->store_64(file_base);
		file->seek(directory_offset);
		file->store_64(directory_base);
		file->seek(directory_base);
		EditorExportPlatform::PackData data;
		data.hash_algorithm = algorithm;
		EditorExportPlatform::SavedData saved;
		saved.path_utf8 = resource_path.trim_prefix("res://").utf8();
		saved.ofs = file_base;
		saved.size = payload.size();
		saved.digest = HashingContext::hash_buffer(payload, algorithm);
		data.file_ofs.push_back(saved);
		REQUIRE(EditorExportPlatform::_encrypt_and_store_directory(file, data, Vector<uint8_t>(), 0, file_base));
		file.unref();

		file = FileAccess::open(path, FileAccess::READ);
		REQUIRE(file.is_valid());
		file->seek(4);
		CHECK(file->get_32() == (algorithm == HashingContext::HASH_MD5 ? 4 : 5));
		file->seek(72);
		const uint32_t expected_id = algorithm == HashingContext::HASH_SHA256 ? 1 : 2;
		CHECK(file->get_32() == (algorithm == HashingContext::HASH_MD5 ? 0 : expected_id));
		file.unref();
		REQUIRE(PackedData::get_singleton()->add_pack(path, true, 0) == OK);
		CHECK(FileAccess::get_file_as_bytes(resource_path) == payload);
		CHECK(FileAccess::get_hash(resource_path, algorithm) == String::hex_encode_buffer(saved.digest.ptr(), saved.digest.size()));
		HashingContext::HashType stored_algorithm = HashingContext::HASH_MD5;
		CHECK(PackedData::get_singleton()->get_file_content_hash(resource_path, stored_algorithm) == saved.digest);
		CHECK(stored_algorithm == algorithm);
		PackedData::get_singleton()->remove_path(resource_path);
		REQUIRE(DirAccess::remove_absolute(path) == OK);
	}
}

} // namespace TestExportContentHash

#endif // TOOLS_ENABLED
