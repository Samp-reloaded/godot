/**************************************************************************/
/*  test_content_hash_policy.cpp                                          */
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

TEST_FORCE_LINK(test_content_hash_policy)

#include "core/config/project_settings.h"
#include "core/io/content_hash_policy.h"
#include "core/os/os.h"

namespace TestContentHashPolicy {

TEST_CASE("[ContentHashPolicy] Active platform overrides precede the session snapshot") {
	ProjectSettings *settings = ProjectSettings::get_singleton();
	REQUIRE(settings != nullptr);
	const String feature = OS::get_singleton()->get_name().to_lower();
	REQUIRE(OS::get_singleton()->has_feature(feature));
	const String keys[] = {
		"filesystem/content_hashing/algorithm",
		"filesystem/content_hashing/generate_legacy_md5",
		"rendering/shader_compiler/shader_cache/hash_algorithm",
	};
	Variant previous[3];
	Variant previous_overrides[3];
	const HashingContext::HashType previous_snapshot = ContentHashPolicy::get_shader_algorithm();
	for (int i = 0; i < 3; i++) {
		previous[i] = settings->get_setting(keys[i]);
		previous_overrides[i] = settings->get_setting(keys[i] + "." + feature, Variant());
	}
	settings->set_setting(keys[0], int(HashingContext::HASH_MD5));
	settings->set_setting(keys[1], true);
	settings->set_setting(keys[2], int(HashingContext::HASH_SHA256));
	settings->set_setting(keys[0] + "." + feature, int(HashingContext::HASH_XXH128));
	settings->set_setting(keys[1] + "." + feature, false);
	settings->set_setting(keys[2] + "." + feature, int(HashingContext::HASH_XXH128));
	const ContentHashPolicy policy = ContentHashPolicy::from_project_settings();
	CHECK(policy.content_algorithm == HashingContext::HASH_XXH128);
	CHECK_FALSE(policy.generate_legacy_md5);
	CHECK(policy.shader_algorithm == HashingContext::HASH_XXH128);
	ContentHashPolicy::initialize();
	CHECK(ContentHashPolicy::get_shader_algorithm() == HashingContext::HASH_XXH128);
	ContentHashPolicy::set_shader_override(HashingContext::HASH_SHA256);
	CHECK(ContentHashPolicy::get_shader_algorithm() == HashingContext::HASH_SHA256);
	for (int i = 0; i < 3; i++) {
		settings->set_setting(keys[i] + "." + feature, previous_overrides[i]);
		settings->set_setting(keys[i], previous[i]);
	}
	ContentHashPolicy::set_shader_override(previous_snapshot);
}

TEST_CASE("[ContentHashPolicy] Project settings and shader snapshot are independent") {
	ProjectSettings *settings = ProjectSettings::get_singleton();
	REQUIRE(settings != nullptr);
	const String content_key = "filesystem/content_hashing/algorithm";
	const String legacy_key = "filesystem/content_hashing/generate_legacy_md5";
	const String shader_key = "rendering/shader_compiler/shader_cache/hash_algorithm";
	Variant old_content = settings->get_setting(content_key, int(HashingContext::HASH_MD5));
	Variant old_legacy = settings->get_setting(legacy_key, true);
	Variant old_shader = settings->get_setting(shader_key, int(HashingContext::HASH_SHA256));
	HashingContext::HashType old_snapshot = ContentHashPolicy::get_shader_algorithm();

	settings->set_setting(content_key, int(HashingContext::HASH_XXH128));
	settings->set_setting(legacy_key, false);
	settings->set_setting(shader_key, int(HashingContext::HASH_SHA256));
	ContentHashPolicy policy = ContentHashPolicy::from_project_settings();
	CHECK(policy.content_algorithm == HashingContext::HASH_XXH128);
	CHECK_FALSE(policy.generate_legacy_md5);
	CHECK(policy.shader_algorithm == HashingContext::HASH_SHA256);

	ContentHashPolicy::initialize();
	settings->set_setting(shader_key, int(HashingContext::HASH_XXH128));
	CHECK(ContentHashPolicy::get_shader_algorithm() == HashingContext::HASH_SHA256);
	CHECK(ContentHashPolicy::from_project_settings().shader_algorithm == HashingContext::HASH_XXH128);
	ContentHashPolicy::set_shader_override(HashingContext::HASH_XXH128);
	CHECK(ContentHashPolicy::get_shader_algorithm() == HashingContext::HASH_XXH128);
	ERR_PRINT_OFF;
	ContentHashPolicy::set_shader_override(HashingContext::HASH_MD5);
	ERR_PRINT_ON;
	CHECK(ContentHashPolicy::get_shader_algorithm() == HashingContext::HASH_XXH128);

	settings->set_setting(content_key, old_content);
	settings->set_setting(legacy_key, old_legacy);
	settings->set_setting(shader_key, old_shader);
	ContentHashPolicy::set_shader_override(old_snapshot);
}

} // namespace TestContentHashPolicy
