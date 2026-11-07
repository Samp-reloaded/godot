/**************************************************************************/
/*  test_shader_baker_cache.cpp                                            */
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

TEST_FORCE_LINK(test_shader_baker_cache)

#if defined(TOOLS_ENABLED) && defined(RD_ENABLED)

#include "core/io/marshalls.h"
#include "editor/export/shader_baker/shader_baker_export_plugin.h"
#include "servers/rendering/renderer_rd/shader_rd.h"
#include "servers/rendering/rendering_shader_container.h"

namespace TestShaderBakerCache {

static int compilation_count = 0;
static int rehash_count = 0;

class TestContainer : public RenderingShaderContainer {
protected:
	virtual uint32_t _format() const override { return 0x54455354; }
	virtual uint32_t _format_version() const override { return 1; }
	virtual bool _set_code_from_spirv(const ReflectShader &p_shader) override {
		compilation_count++;
		return false;
	}

public:
	TestContainer() {
		reflection_data.stage_count = 1;
		reflection_shader_stages.push_back(RenderingDeviceCommons::SHADER_STAGE_COMPUTE);
		Shader shader;
		shader.shader_stage = RenderingDeviceCommons::SHADER_STAGE_COMPUTE;
		shader.code_compressed_bytes.resize(1);
		shader.code_compressed_bytes.write[0] = 42;
		shader.code_decompressed_size = 1;
		shaders.push_back(shader);
	}
	virtual Error rehash_content(HashingContext::HashType p_algorithm) override {
		rehash_count++;
		return p_algorithm == HashingContext::HASH_XXH128 ? OK : ERR_INVALID_PARAMETER;
	}
};

class TestFormat : public RenderingShaderContainerFormat {
public:
	virtual Ref<RenderingShaderContainer> create_container() const override { return memnew(TestContainer); }
	virtual ShaderLanguageVersion get_shader_language_version() const override { return SHADER_LANGUAGE_VULKAN_VERSION_1_1; }
	virtual ShaderSpirvVersion get_shader_spirv_version(ShaderStage p_stage) const override { return SHADER_SPIRV_VERSION_1_0; }
};

class TestPlatform : public ShaderBakerExportPluginPlatform {
public:
	bool compatible = true;
	virtual RenderingShaderContainerFormat *create_shader_container_format(const Ref<EditorExportPlatform> &p_platform, const Ref<EditorExportPreset> &p_preset) override { return memnew(TestFormat); }
	virtual bool matches_driver(const String &p_driver) override { return true; }
	virtual bool is_compatible_container(RenderingShaderContainerFormat *p_format, const Ref<RenderingShaderContainer> &p_container) const override { return compatible; }
};

class TestBaker : public ShaderBakerExportPlugin {
	Ref<TestPlatform> platform;

public:
	TestBaker() {
		platform.instantiate();
		shader_container_platform = platform;
		shader_container_format = memnew(TestFormat);
		shader_hash_algorithm = HashingContext::HASH_XXH128;
	}
	~TestBaker() { _cleanup_container_format(); }
	void set_compatible(bool p_compatible) { platform->compatible = p_compatible; }
	bool decode(const PackedByteArray &p_bytes) {
		ShaderGroupItem group;
		group.variants.push_back(0);
		WorkItem item;
		item.variant = 0;
		group.work_items.push_back(item);
		WorkResult result;
		result.variant_data.resize(1);
		return _decode_cached_group(p_bytes, group, result);
	}
};

TEST_CASE("[Editor][ShaderBaker] Explicit export hash overrides the editor algorithm") {
	CHECK(ShaderBakerExportPlugin::resolve_hash_algorithm(0, HashingContext::HASH_SHA256) == HashingContext::HASH_SHA256);
	CHECK(ShaderBakerExportPlugin::resolve_hash_algorithm(0, HashingContext::HASH_XXH128) == HashingContext::HASH_XXH128);
	CHECK(ShaderBakerExportPlugin::resolve_hash_algorithm(1, HashingContext::HASH_XXH128) == HashingContext::HASH_SHA256);
	CHECK(ShaderBakerExportPlugin::resolve_hash_algorithm(2, HashingContext::HASH_SHA256) == HashingContext::HASH_XXH128);
}

TEST_CASE("[Editor][ShaderBaker] Algorithm and container changes invalidate customization") {
	uint64_t legacy = ShaderBakerExportPlugin::get_cache_configuration_hash("forward_plus", "metal", HashingContext::HASH_SHA256, 3);
	CHECK(legacy != ShaderBakerExportPlugin::get_cache_configuration_hash("forward_plus", "metal", HashingContext::HASH_XXH128, 4));
	CHECK(legacy != ShaderBakerExportPlugin::get_cache_configuration_hash("forward_plus", "metal", HashingContext::HASH_SHA256, 4));
	CHECK(legacy != ShaderBakerExportPlugin::get_cache_configuration_hash("forward_plus", "vulkan", HashingContext::HASH_SHA256, 3));
}

TEST_CASE("[Editor][ShaderBaker] Reuse validates and rehashes native data without compilation") {
	Ref<RenderingShaderContainer> container = memnew(TestContainer);
	LocalVector<int> variants;
	variants.push_back(0);
	Vector<PackedByteArray> data;
	data.push_back(container->to_bytes());
	PackedByteArray bytes = ShaderRD::save_shader_cache_bytes(variants, data);
	TestBaker baker;
	compilation_count = 0;
	rehash_count = 0;
	CHECK(baker.decode(bytes));
	CHECK(compilation_count == 0);
	CHECK(rehash_count == 1);

	baker.set_compatible(false);
	CHECK_FALSE(baker.decode(bytes));
	CHECK(rehash_count == 1);
	baker.set_compatible(true);

	PackedByteArray truncated = bytes;
	truncated.resize(truncated.size() - 1);
	CHECK_FALSE(baker.decode(truncated));
	PackedByteArray unsupported = bytes;
	encode_uint32(5, unsupported.ptrw() + 4);
	CHECK_FALSE(baker.decode(unsupported));
	PackedByteArray wrong_count = bytes;
	encode_uint32(2, wrong_count.ptrw() + 8);
	CHECK_FALSE(baker.decode(wrong_count));

	data.write[0].clear();
	CHECK_FALSE(baker.decode(ShaderRD::save_shader_cache_bytes(variants, data)));
}

} // namespace TestShaderBakerCache

#endif // TOOLS_ENABLED && RD_ENABLED
