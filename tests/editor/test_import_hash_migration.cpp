/**************************************************************************/
/*  test_import_hash_migration.cpp                                         */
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

TEST_FORCE_LINK(test_import_hash_migration)

#ifdef TOOLS_ENABLED

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"
#include "editor/file_system/import_hash_manifest.h"
#include "tests/test_utils.h"

namespace TestImportHashMigration {

static Error write_text(const String &p_path, const String &p_text) {
	Error err = OK;
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE, &err);
	if (file.is_null()) {
		return err;
	}
	if (!file->store_string(p_text)) {
		return ERR_FILE_CANT_WRITE;
	}
	file->flush();
	return file->get_error();
}

struct Fixture {
	String root;
	String source;
	String base;
	Vector<String> destinations;
	bool ready = false;

	Fixture() {
		root = TestUtils::get_temp_path("import_hash_migration_" + uitos(OS::get_singleton()->get_ticks_usec()));
		if (DirAccess::make_dir_recursive_absolute(root) != OK) {
			return;
		}
		source = root.path_join("asset.png");
		base = root.path_join("asset.png-stable-path-identity");
		destinations.push_back(root.path_join("asset.s3tc.ctex"));
		destinations.push_back(root.path_join("asset.etc2.ctex"));
		ready = write_text(source, "original source content\n") == OK &&
				write_text(source + ".import", "[remap]\nimporter=\"texture\"\nuid=\"uid://stable_asset_identity\"\n\n[params]\ncompress/mode=2\n") == OK &&
				write_text(destinations[0], "first imported representation\n") == OK &&
				write_text(destinations[1], "second imported representation\n") == OK;
	}

	~Fixture() {
		// The fixture owns this unique directory and every file created in it.
		Ref<DirAccess> directory = DirAccess::open(root);
		if (directory.is_valid()) {
			directory->erase_contents_recursive();
			directory.unref();
			DirAccess::remove_absolute(root);
		}
	}

	Error write_legacy() const {
		return write_text(base + ".md5", "source_md5=\"" + FileAccess::get_md5(source) + "\"\ndest_md5=\"" + FileAccess::get_multiple_md5(destinations) + "\"\n");
	}

	Error migrate(const ContentHashPolicy &p_policy, bool &r_changed) const {
		return ImportHashManifest::verify_and_migrate(source, destinations, base, p_policy, root, r_changed);
	}
};

static ContentHashPolicy xxh128_policy(bool p_legacy_md5 = true) {
	ContentHashPolicy policy;
	policy.content_algorithm = HashingContext::HASH_XXH128;
	policy.generate_legacy_md5 = p_legacy_md5;
	return policy;
}

TEST_CASE("[Editor][ImportHashMigration] Legacy hashes migrate without changing imported assets or UID metadata") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache10"), "stale import metadata hash") == OK);
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache11"), "current typed filesystem cache") == OK);
	const PackedByteArray source_bytes = FileAccess::get_file_as_bytes(fixture.source);
	const PackedByteArray import_bytes = FileAccess::get_file_as_bytes(fixture.source + ".import");
	const PackedByteArray first_output = FileAccess::get_file_as_bytes(fixture.destinations[0]);
	const PackedByteArray second_output = FileAccess::get_file_as_bytes(fixture.destinations[1]);
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");

	ImportHashManifest::Record record;
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK(record.legacy);
	CHECK(record.algorithm == HashingContext::HASH_MD5);

	bool changed = true;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK_FALSE(changed);
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK_FALSE(record.legacy);
	CHECK(record.algorithm == HashingContext::HASH_XXH128);
	CHECK(record.source_hash.length() == 32);
	CHECK(record.dest_hash.length() == 32);
	CHECK(record.import_hash.length() == 32);
	CHECK(FileAccess::get_file_as_bytes(fixture.source) == source_bytes);
	CHECK(FileAccess::get_file_as_bytes(fixture.source + ".import") == import_bytes);
	CHECK(FileAccess::get_file_as_bytes(fixture.destinations[0]) == first_output);
	CHECK(FileAccess::get_file_as_bytes(fixture.destinations[1]) == second_output);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
	CHECK_FALSE(FileAccess::exists(fixture.root.path_join("filesystem_cache10")));
	CHECK(FileAccess::get_file_as_string(fixture.root.path_join("filesystem_cache11")) == "current typed filesystem cache");

	const String promoted_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	changed = true;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK_FALSE(changed);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == promoted_bytes);
}

TEST_CASE("[Editor][ImportHashMigration] Changed legacy content is never accepted as a new baseline") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache10"), "valid old cache") == OK);

	SUBCASE("Source changed") {
		REQUIRE(write_text(fixture.source, "modified source content\n") == OK);
	}
	SUBCASE("First imported output changed") {
		REQUIRE(write_text(fixture.destinations[0], "modified generated content\n") == OK);
	}
	SUBCASE("Second imported output changed") {
		REQUIRE(write_text(fixture.destinations[1], "modified generated content\n") == OK);
	}
	SUBCASE("Destination order changed") {
		const String first_destination = fixture.destinations[0];
		fixture.destinations.write[0] = fixture.destinations[1];
		fixture.destinations.write[1] = first_destination;
	}

	bool changed = false;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK(changed);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".hash"));
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
	CHECK(FileAccess::exists(fixture.root.path_join("filesystem_cache10")));
}

TEST_CASE("[Editor][ImportHashMigration] Primary metadata binds import options to generated contents") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(ImportHashManifest::write(fixture.source, fixture.destinations, fixture.base, xxh128_policy(), fixture.root) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
	REQUIRE(write_text(fixture.source + ".import", "[remap]\nuid=\"uid://stable_asset_identity\"\n\n[params]\ncompress/mode=0\n") == OK);

	bool changed = false;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK(changed);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
}

TEST_CASE("[Editor][ImportHashMigration] A primary mismatch cannot be bypassed through a newer legacy sidecar") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(ImportHashManifest::write(fixture.source, fixture.destinations, fixture.base, xxh128_policy(), fixture.root) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	REQUIRE(write_text(fixture.source, "source changed after primary metadata was written") == OK);
	REQUIRE(fixture.write_legacy() == OK);
	bool changed = false;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK(changed);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
}

TEST_CASE("[Editor][ImportHashMigration] SHA256 records migrate through their recorded algorithm") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	ContentHashPolicy sha256_policy;
	sha256_policy.content_algorithm = HashingContext::HASH_SHA256;
	sha256_policy.generate_legacy_md5 = false;
	REQUIRE(ImportHashManifest::write(fixture.source, fixture.destinations, fixture.base, sha256_policy, fixture.root) == OK);
	ImportHashManifest::Record record;
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK(record.algorithm == HashingContext::HASH_SHA256);
	CHECK(record.source_hash.length() == 64);
	const PackedByteArray import_bytes = FileAccess::get_file_as_bytes(fixture.source + ".import");
	bool changed = true;
	REQUIRE(fixture.migrate(xxh128_policy(false), changed) == OK);
	CHECK_FALSE(changed);
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK(record.algorithm == HashingContext::HASH_XXH128);
	CHECK(record.source_hash.length() == 32);
	CHECK(FileAccess::get_file_as_bytes(fixture.source + ".import") == import_bytes);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
}

TEST_CASE("[Editor][ImportHashMigration] Cached digests distinguish equal-length MD5 and XXH128") {
	ImportHashManifest::Digest md5;
	md5.algorithm = HashingContext::HASH_MD5;
	md5.value = "0123456789abcdef0123456789abcdef";
	ImportHashManifest::Digest xxh128;
	xxh128.algorithm = HashingContext::HASH_XXH128;
	xxh128.value = md5.value;
	CHECK(md5.encode() != xxh128.encode());

	ImportHashManifest::Digest decoded;
	REQUIRE(ImportHashManifest::Digest::decode(md5.encode(), decoded) == OK);
	CHECK(decoded.algorithm == HashingContext::HASH_MD5);
	CHECK(decoded.value == md5.value);
	REQUIRE(ImportHashManifest::Digest::decode(xxh128.encode(), decoded) == OK);
	CHECK(decoded.algorithm == HashingContext::HASH_XXH128);
	CHECK(decoded.value == xxh128.value);
	CHECK(ImportHashManifest::Digest::decode(md5.value, decoded) != OK);
	REQUIRE(ImportHashManifest::Digest::decode(md5.value, decoded, true) == OK);
	CHECK(decoded.algorithm == HashingContext::HASH_MD5);
	CHECK(ImportHashManifest::Digest::decode("unknown:" + md5.value, decoded) != OK);
	CHECK(ImportHashManifest::Digest::decode("xxh128:abcd", decoded) != OK);
	CHECK(ImportHashManifest::Digest::decode("xxh128:+" + xxh128.value.substr(1), decoded) != OK);
	CHECK(ImportHashManifest::Digest::decode("xxh128:-" + xxh128.value.substr(1), decoded) != OK);
	CHECK(ImportHashManifest::Digest::decode("+" + md5.value.substr(1), decoded, true) != OK);
	CHECK(ImportHashManifest::Digest::decode("-" + md5.value.substr(1), decoded, true) != OK);
	CHECK(ImportHashManifest::Digest::decode(xxh128.encode() + ":unexpected", decoded) != OK);
}

TEST_CASE("[Editor][ImportHashMigration] Compatibility policy only adds a second digest for non-MD5 algorithms") {
	ContentHashPolicy legacy_policy;
	legacy_policy.content_algorithm = HashingContext::HASH_MD5;
	legacy_policy.generate_legacy_md5 = true;
	const String primary_md5_policy = ImportHashManifest::policy_key(legacy_policy);
	legacy_policy.generate_legacy_md5 = false;
	CHECK(ImportHashManifest::policy_key(legacy_policy) == primary_md5_policy);
	CHECK(ImportHashManifest::policy_key(xxh128_policy()) != ImportHashManifest::policy_key(xxh128_policy(false)));
}

TEST_CASE("[Editor][ImportHashMigration] Invalid primary manifests never fall back to a legacy MD5 baseline") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	String invalid_manifest;
	SUBCASE("Malformed syntax") {
		invalid_manifest = "version=1\nalgorithm=\"xxh128\n";
	}
	SUBCASE("Unsupported version") {
		invalid_manifest = "version=999\nalgorithm=\"xxh128\"\n";
	}
	SUBCASE("Unknown algorithm") {
		invalid_manifest = "version=1\nalgorithm=\"unknown\"\n";
	}
	SUBCASE("Invalid digest length") {
		invalid_manifest = "version=1\nalgorithm=\"xxh128\"\nsource_hash=\"abcd\"\n";
	}
	SUBCASE("Signed digest with the expected length") {
		const String valid_digest = "0123456789abcdef0123456789abcdef";
		invalid_manifest = "version=1\nalgorithm=\"xxh128\"\nsource_hash=\"+" + valid_digest.substr(1) + "\"\n";
		invalid_manifest += "dest_hash=\"" + valid_digest + "\"\nimport_hash=\"" + valid_digest + "\"\n";
	}
	REQUIRE(write_text(fixture.base + ".hash", invalid_manifest) == OK);
	ImportHashManifest::Record record;
	ERR_PRINT_OFF;
	const Error load_error = ImportHashManifest::load(fixture.base, record);
	bool changed = false;
	const Error migration_error = fixture.migrate(xxh128_policy(), changed);
	ERR_PRINT_ON;
	CHECK(load_error != OK);
	CHECK(migration_error != OK);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == invalid_manifest);
	CHECK(FileAccess::exists(fixture.base + ".md5"));
}

TEST_CASE("[Editor][ImportHashMigration] MD5 compatibility can be disabled and safely enabled again") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	bool changed = true;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK_FALSE(changed);
	const PackedByteArray import_bytes = FileAccess::get_file_as_bytes(fixture.source + ".import");
	ImportHashManifest::Record before;
	REQUIRE(ImportHashManifest::load(fixture.base, before) == OK);

	REQUIRE(fixture.migrate(xxh128_policy(false), changed) == OK);
	CHECK_FALSE(changed);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
	CHECK(FileAccess::exists(fixture.base + ".hash"));
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache10"), "cache from an intervening old editor") == OK);
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK_FALSE(changed);
	CHECK(FileAccess::exists(fixture.base + ".md5"));
	CHECK_FALSE(FileAccess::exists(fixture.root.path_join("filesystem_cache10")));
	CHECK(FileAccess::get_file_as_bytes(fixture.source + ".import") == import_bytes);
	ImportHashManifest::Record after;
	REQUIRE(ImportHashManifest::load(fixture.base, after) == OK);
	CHECK(after.algorithm == before.algorithm);
	CHECK(after.source_hash == before.source_hash);
	CHECK(after.dest_hash == before.dest_hash);
	CHECK(after.import_hash == before.import_hash);

	// Read the compatibility file as an old editor would, without consulting .hash.
	REQUIRE(DirAccess::remove_absolute(fixture.base + ".hash") == OK);
	REQUIRE(ImportHashManifest::load(fixture.base, after) == OK);
	CHECK(after.legacy);
	CHECK(after.source_hash == FileAccess::get_md5(fixture.source));
	CHECK(after.dest_hash == FileAccess::get_multiple_md5(fixture.destinations));
}

TEST_CASE("[Editor][ImportHashMigration] Re-enabling compatibility verifies the existing primary before writing MD5") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(ImportHashManifest::write(fixture.source, fixture.destinations, fixture.base, xxh128_policy(false), fixture.root) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	SUBCASE("Source changed") {
		REQUIRE(write_text(fixture.source, "changed while compatibility was disabled") == OK);
	}
	SUBCASE("Output changed") {
		REQUIRE(write_text(fixture.destinations[1], "changed while compatibility was disabled") == OK);
	}
	SUBCASE("Import options changed") {
		REQUIRE(write_text(fixture.source + ".import", "[params]\ncompress/mode=0\n") == OK);
	}
	bool changed = false;
	REQUIRE(fixture.migrate(xxh128_policy(), changed) == OK);
	CHECK(changed);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
}

TEST_CASE("[Editor][ImportHashMigration] Missing inputs never publish a partial import baseline") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	SUBCASE("Missing source") {
		REQUIRE(DirAccess::remove_absolute(fixture.source) == OK);
	}
	SUBCASE("Missing generated output") {
		REQUIRE(DirAccess::remove_absolute(fixture.destinations[1]) == OK);
	}
	SUBCASE("Missing import metadata") {
		REQUIRE(DirAccess::remove_absolute(fixture.source + ".import") == OK);
	}
	ERR_PRINT_OFF;
	const Error err = ImportHashManifest::write(fixture.source, fixture.destinations, fixture.base, xxh128_policy(), fixture.root);
	ERR_PRINT_ON;
	CHECK(err != OK);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".hash"));
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
}

} // namespace TestImportHashMigration

#endif // TOOLS_ENABLED
