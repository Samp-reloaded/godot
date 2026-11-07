/**************************************************************************/
/*  test_shader_container_hash.cpp                                        */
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

TEST_FORCE_LINK(test_shader_container_hash)

#ifdef RD_ENABLED

#include "servers/rendering/rendering_shader_container.h"

namespace TestShaderContainerHash {

class TestContainer : public RenderingShaderContainer {
	uint32_t maximum_version = 4;
	uint32_t write_version = 3;

protected:
	virtual uint32_t _format() const override { return 0x54534843; }
	virtual uint32_t _format_version() const override { return maximum_version; }
	virtual uint32_t _format_version_for_write() const override { return write_version; }
	virtual bool _set_code_from_spirv(const ReflectShader &p_shader) override { return false; }

	virtual uint32_t _to_bytes_shader_extra_data(uint8_t *p_bytes, uint32_t p_index) const override {
		const uint32_t marker = 0x12345678;
		if (p_bytes != nullptr) {
			memcpy(p_bytes, &marker, sizeof(marker));
		}
		return sizeof(marker);
	}

	virtual uint32_t _from_bytes_shader_extra_data(const uint8_t *p_bytes, uint32_t p_index) override {
		if (!_validate_read_size(sizeof(uint32_t))) {
			return 0;
		}
		uint32_t marker;
		memcpy(&marker, p_bytes, sizeof(marker));
		if (marker != 0x12345678) {
			_read_failed = true;
			return 0;
		}
		return sizeof(marker);
	}

public:
	void set_versions(uint32_t p_maximum, uint32_t p_write) {
		maximum_version = p_maximum;
		write_version = p_write;
	}

	void make_fixture() {
		reflection_data.stage_count = 1;
		reflection_shader_stages.push_back(RDC::SHADER_STAGE_COMPUTE);
		Shader shader;
		shader.shader_stage = RDC::SHADER_STAGE_COMPUTE;
		shader.code_compressed_bytes = String("code").to_utf8_buffer();
		shader.code_decompressed_size = shader.code_compressed_bytes.size();
		shaders.push_back(shader);
	}
};

TEST_CASE("[RenderingShaderContainer] Independent read and write format versions") {
	TestContainer writer;
	writer.make_fixture();
	CHECK(writer.get_container_format_version_for_write() == 3);
	PackedByteArray legacy = writer.to_bytes();
	REQUIRE(!legacy.is_empty());
	uint32_t version;
	memcpy(&version, legacy.ptr() + 12, sizeof(version));
	CHECK(version == 3);

	TestContainer legacy_reader;
	legacy_reader.set_versions(3, 3);
	CHECK(legacy_reader.from_bytes(legacy));

	writer.set_versions(4, 4);
	CHECK(writer.get_container_format_version_for_write() == 4);
	PackedByteArray current = writer.to_bytes();
	memcpy(&version, current.ptr() + 12, sizeof(version));
	CHECK(version == 4);
	TestContainer current_reader;
	CHECK(current_reader.from_bytes(current));
	ERR_PRINT_OFF;
	CHECK_FALSE(legacy_reader.from_bytes(current));
	ERR_PRINT_ON;
	CHECK(current_reader.shaders[0].code_compressed_bytes == writer.shaders[0].code_compressed_bytes);
}

TEST_CASE("[RenderingShaderContainer] Reject truncated and invalid extra metadata") {
	TestContainer writer;
	writer.make_fixture();
	PackedByteArray bytes = writer.to_bytes();
	ERR_PRINT_OFF;
	for (int64_t length = 0; length < bytes.size(); length++) {
		PackedByteArray truncated = bytes;
		truncated.resize(length);
		TestContainer reader;
		CHECK_FALSE(reader.from_bytes(truncated));
	}
	PackedByteArray invalid = bytes;
	invalid.write[invalid.size() - 1] ^= 0xff;
	TestContainer reader;
	CHECK_FALSE(reader.from_bytes(invalid));
	uint32_t invalid_count = UINT32_MAX;
	memcpy(invalid.ptrw() + 16, &invalid_count, sizeof(invalid_count));
	CHECK_FALSE(reader.from_bytes(invalid));
	ERR_PRINT_ON;
}

TEST_CASE("[RenderingShaderContainer] Generic rehash preserves non-Metal bytecode") {
	TestContainer container;
	container.make_fixture();
	CHECK_FALSE(container.has_content_hash());
	PackedByteArray before = container.to_bytes();
	CHECK(container.rehash_content(HashingContext::HASH_XXH128) == OK);
	CHECK(container.to_bytes() == before);
	CHECK(container.rehash_content(HashingContext::HASH_SHA256) == OK);
	CHECK(container.to_bytes() == before);
	ERR_PRINT_OFF;
	CHECK(container.rehash_content(HashingContext::HASH_MD5) == ERR_INVALID_PARAMETER);
	ERR_PRINT_ON;
}

} // namespace TestShaderContainerHash

#endif // RD_ENABLED
