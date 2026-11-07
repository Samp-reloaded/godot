/**************************************************************************/
/*  test_shader_cache_keys.cpp                                            */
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

TEST_FORCE_LINK(test_shader_cache_keys)

#include "servers/rendering/shader_cache_key.h"

namespace TestShaderCacheKeys {

TEST_CASE("[ShaderCacheKey] RenderingDevice legacy keys preserve the complete preimage") {
	const String base_input = "[GodotVersionNumber]40800[GodotVersionHash]fixture[Vertex]vertex[Fragment]fragment[Compute][DebugInfo]0";
	const String base_hash = ShaderCacheKey::hash_text(base_input, HashingContext::HASH_SHA256);
	CHECK(base_hash == "27e040dff4020f27e1964a1f5a1aadd9d575f6569a4e58c10e698d60db364dd7");
	Vector<Pair<int, CharString>> variants;
	variants.push_back(Pair<int, CharString>(3, "#define VARIANT 3\n"));
	variants.push_back(Pair<int, CharString>(7, "#define VARIANT 7\n"));
	Vector<uint64_t> dynamic_buffers;
	dynamic_buffers.push_back(5);
	dynamic_buffers.push_back(4294967297);
	const String group_input = ShaderCacheKey::rd_group_input(base_hash, "#define GENERAL 1\n", 2, variants, dynamic_buffers);
	const String group_hash = ShaderCacheKey::hash_text(group_input, HashingContext::HASH_SHA256);
	// Golden values were independently generated with Python hashlib.
	CHECK(group_hash == "709d65e07266dcc03ff6243068ce3915e1288a7e677741574ebae1c98df25f3e");
	CHECK(ShaderCacheKey::relative_path("fixture", group_hash, "leaf", ".vulkan.cache", HashingContext::HASH_SHA256) == "fixture/709d65e07266dcc03ff6243068ce3915e1288a7e677741574ebae1c98df25f3e/leaf.vulkan.cache");
	ShaderCacheKeySnapshot snapshot;
	snapshot.name = "fixture";
	snapshot.base_input = base_input;
	snapshot.group_suffix = group_input.trim_prefix("[base_hash]" + base_hash);
	snapshot.leaf = "leaf";
	snapshot.extension = ".vulkan.cache";
	CHECK(snapshot.get_relative_path(HashingContext::HASH_SHA256) == "fixture/709d65e07266dcc03ff6243068ce3915e1288a7e677741574ebae1c98df25f3e/leaf.vulkan.cache");

	CHECK(ShaderCacheKey::hash_text(ShaderCacheKey::rd_group_input(base_hash, "#define GENERAL 1\n", 3, variants, dynamic_buffers), HashingContext::HASH_SHA256) != group_hash);
	dynamic_buffers.write[1] = 4294967298;
	CHECK(ShaderCacheKey::hash_text(ShaderCacheKey::rd_group_input(base_hash, "#define GENERAL 1\n", 2, variants, dynamic_buffers), HashingContext::HASH_SHA256) != group_hash);
}

TEST_CASE("[ShaderCacheKey] GLES legacy keys preserve source and variant identities") {
	const String base_input = "[Vertex]vertex[Fragment]fragment[gl_implementation]VendorRendererVersion";
	const String base_hash = ShaderCacheKey::hash_text(base_input, HashingContext::HASH_SHA256);
	CHECK(base_hash == "17c644539aae06d9167d268a554ab7519d60ce88ec95caa9e67aae4533b35bff");
	Vector<CharString> variants;
	variants.push_back("#define ZERO\n");
	variants.push_back("#define ONE\n");
	const String group_input = ShaderCacheKey::gles_group_input(base_hash, "#define GENERAL 1\n", variants);
	const String group_hash = ShaderCacheKey::hash_text(group_input, HashingContext::HASH_SHA256);
	CHECK(group_hash == "04a580230068cc37743d81736e483635821375aa6c7246595490531b1f13e0a2");
	CHECK(ShaderCacheKey::relative_path("fixture", group_hash, "leaf", ".cache", HashingContext::HASH_SHA256) == "fixture/04a580230068cc37743d81736e483635821375aa6c7246595490531b1f13e0a2/leaf.cache");

	variants.reverse();
	CHECK(ShaderCacheKey::hash_text(ShaderCacheKey::gles_group_input(base_hash, "#define GENERAL 1\n", variants), HashingContext::HASH_SHA256) != group_hash);
	CHECK(ShaderCacheKey::hash_text(base_input + "different device", HashingContext::HASH_SHA256) != base_hash);
}

TEST_CASE("[ShaderCacheKey] XXH128 uses a separate namespace and both nested hash layers") {
	const String base_input = "shader source";
	Vector<CharString> variants;
	variants.push_back("#define VARIANT\n");
	const String selected_base = ShaderCacheKey::hash_text(base_input, HashingContext::HASH_XXH128);
	const String selected_group = ShaderCacheKey::hash_text(ShaderCacheKey::gles_group_input(selected_base, "#define GENERAL\n", variants), HashingContext::HASH_XXH128);
	const String legacy_base = ShaderCacheKey::hash_text(base_input, HashingContext::HASH_SHA256);
	const String legacy_group = ShaderCacheKey::hash_text(ShaderCacheKey::gles_group_input(legacy_base, "#define GENERAL\n", variants), HashingContext::HASH_SHA256);
	const String incorrectly_mixed_group = ShaderCacheKey::hash_text(ShaderCacheKey::gles_group_input(selected_base, "#define GENERAL\n", variants), HashingContext::HASH_SHA256);
	CHECK(selected_base.length() == 32);
	CHECK(selected_group.length() == 32);
	CHECK(legacy_group != incorrectly_mixed_group);
	CHECK(selected_group != legacy_group);
	CHECK(ShaderCacheKey::relative_path("fixture", selected_group, "unchanged-sha1-leaf", ".metal.cache", HashingContext::HASH_XXH128) == "fixture/xxh128/" + selected_group + "/unchanged-sha1-leaf.metal.cache");
}

} // namespace TestShaderCacheKeys
