/**************************************************************************/
/*  test_import_hash_manifest.cpp                                         */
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

TEST_FORCE_LINK(test_import_hash_manifest)

#ifdef TOOLS_ENABLED

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"
#include "editor/file_system/import_hash_manifest.h"
#include "tests/test_utils.h"

namespace TestImportHashManifest {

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
		root = TestUtils::get_temp_path("import_hash_manifest_" + uitos(OS::get_singleton()->get_ticks_usec()));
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

	Error check(const ContentHashPolicy &p_policy, bool &r_up_to_date) const {
		return ImportHashManifest::is_up_to_date(source, destinations, base, p_policy, r_up_to_date);
	}

	Error write(const ContentHashPolicy &p_policy) const {
		return ImportHashManifest::write(source, destinations, base, p_policy, root);
	}
};

static ContentHashPolicy xxh128_policy(bool p_legacy_md5 = true) {
	ContentHashPolicy policy;
	policy.content_algorithm = HashingContext::HASH_XXH128;
	policy.generate_legacy_md5 = p_legacy_md5;
	return policy;
}

TEST_CASE("[Editor][ImportHashManifest] Legacy MD5 remains valid until the selected algorithm changes") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache10"), "existing filesystem cache") == OK);
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");

	ImportHashManifest::Record record;
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK(record.legacy);
	CHECK(record.algorithm == HashingContext::HASH_MD5);
	ContentHashPolicy md5_policy;
	bool up_to_date = false;
	REQUIRE(fixture.check(md5_policy, up_to_date) == OK);
	CHECK(up_to_date);

	up_to_date = true;
	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK_FALSE(up_to_date);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".hash"));
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
	CHECK(FileAccess::get_file_as_string(fixture.root.path_join("filesystem_cache10")) == "existing filesystem cache");
}

TEST_CASE("[Editor][ImportHashManifest] An ordinary import writes the selected primary and optional MD5") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write(xxh128_policy()) == OK);
	ImportHashManifest::Record record;
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK_FALSE(record.legacy);
	CHECK(record.algorithm == HashingContext::HASH_XXH128);
	CHECK(record.source_hash.length() == 32);
	CHECK(record.dest_hash.length() == 32);
	CHECK(record.import_hash.length() == 32);
	CHECK(FileAccess::exists(fixture.base + ".md5"));

	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
	bool up_to_date = false;
	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK(up_to_date);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
}

TEST_CASE("[Editor][ImportHashManifest] Changed contents invalidate the import without rewriting metadata") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write(xxh128_policy()) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
	SUBCASE("Source changed") {
		REQUIRE(write_text(fixture.source, "modified source content\n") == OK);
	}
	SUBCASE("First generated output changed") {
		REQUIRE(write_text(fixture.destinations[0], "modified generated content\n") == OK);
	}
	SUBCASE("Second generated output changed") {
		REQUIRE(write_text(fixture.destinations[1], "modified generated content\n") == OK);
	}
	SUBCASE("Destination order changed") {
		const String first_destination = fixture.destinations[0];
		fixture.destinations.write[0] = fixture.destinations[1];
		fixture.destinations.write[1] = first_destination;
	}
	SUBCASE("Import options changed") {
		REQUIRE(write_text(fixture.source + ".import", "[params]\ncompress/mode=0\n") == OK);
	}
	bool up_to_date = true;
	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK_FALSE(up_to_date);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
}

TEST_CASE("[Editor][ImportHashManifest] A changed algorithm requires an ordinary import") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	ContentHashPolicy sha256_policy;
	sha256_policy.content_algorithm = HashingContext::HASH_SHA256;
	sha256_policy.generate_legacy_md5 = false;
	REQUIRE(fixture.write(sha256_policy) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	bool up_to_date = false;
	REQUIRE(fixture.check(sha256_policy, up_to_date) == OK);
	CHECK(up_to_date);
	REQUIRE(fixture.check(xxh128_policy(false), up_to_date) == OK);
	CHECK_FALSE(up_to_date);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);

	REQUIRE(fixture.write(xxh128_policy(false)) == OK);
	REQUIRE(fixture.check(xxh128_policy(false), up_to_date) == OK);
	CHECK(up_to_date);
	ImportHashManifest::Record record;
	REQUIRE(ImportHashManifest::load(fixture.base, record) == OK);
	CHECK(record.algorithm == HashingContext::HASH_XXH128);
}

TEST_CASE("[Editor][ImportHashManifest] MD5 compatibility changes invalidate until the next ordinary import") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write(xxh128_policy()) == OK);
	const String manifest_bytes = FileAccess::get_file_as_string(fixture.base + ".hash");
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
	bool up_to_date = true;

	REQUIRE(fixture.check(xxh128_policy(false), up_to_date) == OK);
	CHECK_FALSE(up_to_date);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == manifest_bytes);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
	REQUIRE(fixture.write(xxh128_policy(false)) == OK);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
	REQUIRE(fixture.check(xxh128_policy(false), up_to_date) == OK);
	CHECK(up_to_date);

	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK_FALSE(up_to_date);
	CHECK_FALSE(FileAccess::exists(fixture.base + ".md5"));
	REQUIRE(fixture.write(xxh128_policy()) == OK);
	CHECK(FileAccess::exists(fixture.base + ".md5"));
	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK(up_to_date);
}

TEST_CASE("[Editor][ImportHashManifest] Only an ordinary compatible import invalidates cache10") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write(xxh128_policy()) == OK);
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache10"), "old metadata cache") == OK);
	REQUIRE(write_text(fixture.root.path_join("filesystem_cache11"), "current metadata cache") == OK);
	bool up_to_date = false;
	REQUIRE(fixture.check(xxh128_policy(), up_to_date) == OK);
	CHECK(up_to_date);
	CHECK(FileAccess::exists(fixture.root.path_join("filesystem_cache10")));

	REQUIRE(fixture.write(xxh128_policy()) == OK);
	CHECK_FALSE(FileAccess::exists(fixture.root.path_join("filesystem_cache10")));
	CHECK(FileAccess::get_file_as_string(fixture.root.path_join("filesystem_cache11")) == "current metadata cache");
}

TEST_CASE("[Editor][ImportHashManifest] Cached digests distinguish equal-length MD5 and XXH128") {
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

TEST_CASE("[Editor][ImportHashManifest] Compatibility policy only adds a second digest for non-MD5 algorithms") {
	ContentHashPolicy legacy_policy;
	legacy_policy.content_algorithm = HashingContext::HASH_MD5;
	legacy_policy.generate_legacy_md5 = true;
	const String primary_md5_policy = ImportHashManifest::policy_key(legacy_policy);
	legacy_policy.generate_legacy_md5 = false;
	CHECK(ImportHashManifest::policy_key(legacy_policy) == primary_md5_policy);
	CHECK(ImportHashManifest::policy_key(xxh128_policy()) != ImportHashManifest::policy_key(xxh128_policy(false)));
}

TEST_CASE("[Editor][ImportHashManifest] Invalid primary manifests never fall back to legacy metadata") {
	Fixture fixture;
	REQUIRE(fixture.ready);
	REQUIRE(fixture.write_legacy() == OK);
	const String legacy_bytes = FileAccess::get_file_as_string(fixture.base + ".md5");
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
	bool up_to_date = true;
	const Error check_error = fixture.check(xxh128_policy(), up_to_date);
	ERR_PRINT_ON;
	CHECK(load_error != OK);
	CHECK(check_error != OK);
	CHECK_FALSE(up_to_date);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".hash") == invalid_manifest);
	CHECK(FileAccess::get_file_as_string(fixture.base + ".md5") == legacy_bytes);
}

} // namespace TestImportHashManifest

#endif // TOOLS_ENABLED
