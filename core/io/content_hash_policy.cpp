/**************************************************************************/
/*  content_hash_policy.cpp                                               */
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

#include "content_hash_policy.h"

#include "core/config/project_settings.h"
#include "core/io/content_hash.h"

static HashingContext::HashType shader_hash_algorithm = HashingContext::HASH_SHA256;

ContentHashPolicy ContentHashPolicy::from_project_settings() {
	ContentHashPolicy policy;
	ProjectSettings *settings = ProjectSettings::get_singleton();
	if (settings == nullptr) {
		return policy;
	}
	const StringName content_key = "filesystem/content_hashing/algorithm";
	const StringName legacy_key = "filesystem/content_hashing/generate_legacy_md5";
	const StringName shader_key = "rendering/shader_compiler/shader_cache/hash_algorithm";
	HashingContext::HashType algorithm = settings->has_setting(content_key) ? static_cast<HashingContext::HashType>(int(settings->get_setting_with_override(content_key))) : HashingContext::HASH_MD5;
	if (ContentHash::is_content_algorithm(algorithm)) {
		policy.content_algorithm = algorithm;
	} else {
		ERR_PRINT("Unsupported content hashing algorithm; using MD5.");
	}
	policy.generate_legacy_md5 = settings->has_setting(legacy_key) ? bool(settings->get_setting_with_override(legacy_key)) : true;
	algorithm = settings->has_setting(shader_key) ? static_cast<HashingContext::HashType>(int(settings->get_setting_with_override(shader_key))) : HashingContext::HASH_SHA256;
	if (algorithm == HashingContext::HASH_SHA256 || algorithm == HashingContext::HASH_XXH128) {
		policy.shader_algorithm = algorithm;
	} else {
		ERR_PRINT("Unsupported shader hashing algorithm; using SHA-256.");
	}
	return policy;
}

void ContentHashPolicy::register_project_settings() {
	GLOBAL_DEF_RST(PropertyInfo(Variant::INT, "filesystem/content_hashing/algorithm", PROPERTY_HINT_ENUM, "MD5:0,SHA256:2,XXH128:3"), int(HashingContext::HASH_MD5));
	GLOBAL_DEF_RST("filesystem/content_hashing/generate_legacy_md5", true);
	GLOBAL_DEF_RST(PropertyInfo(Variant::INT, "rendering/shader_compiler/shader_cache/hash_algorithm", PROPERTY_HINT_ENUM, "SHA256:2,XXH128:3"), int(HashingContext::HASH_SHA256));
}

void ContentHashPolicy::initialize() {
	shader_hash_algorithm = from_project_settings().shader_algorithm;
}

void ContentHashPolicy::set_shader_override(HashingContext::HashType p_algorithm) {
	ERR_FAIL_COND_MSG(p_algorithm != HashingContext::HASH_SHA256 && p_algorithm != HashingContext::HASH_XXH128, "Shader caches require SHA-256 or XXH128.");
	shader_hash_algorithm = p_algorithm;
}

HashingContext::HashType ContentHashPolicy::get_shader_algorithm() {
	return shader_hash_algorithm;
}
