/**************************************************************************/
/*  test_shader_content_digest.cpp                                        */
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

TEST_FORCE_LINK(test_shader_content_digest)

#include "core/templates/hash_map.h"
#include "drivers/metal/shader_content_digest.h"

#ifdef METAL_ENABLED
#include "drivers/metal/rendering_shader_container_metal.h"
#endif

namespace TestShaderContentDigest {

TEST_CASE("[Metal][ShaderContentDigest] Canonical XXH128 and algorithm domains") {
	ShaderContentDigest digest;
	REQUIRE(digest.compute(nullptr, 0, HashingContext::HASH_XXH128) == OK);
	CHECK(String::hex_encode_buffer(digest.data, digest.get_size()) == "99aa06d3014798d86001c324468d497f");
	CHECK(digest.get_size() == 16);
	CHECK(digest.short_hash() == 0x99aa06d3);

	uint8_t bytes[32] = {};
	ShaderContentDigest sha256;
	ShaderContentDigest xxh128;
	REQUIRE(sha256.set_digest(HashingContext::HASH_SHA256, bytes, 32) == OK);
	REQUIRE(xxh128.set_digest(HashingContext::HASH_XXH128, bytes, 16) == OK);
	CHECK_FALSE(sha256 == xxh128);
	HashMap<ShaderContentDigest, int> map;
	map[sha256] = 1;
	map[xxh128] = 2;
	CHECK(map.size() == 2);
	CHECK(map[sha256] == 1);
	CHECK(map[xxh128] == 2);
}

TEST_CASE("[Metal][ShaderContentDigest] Tagged digest rejects malformed records") {
	ShaderContentDigest digest;
	const uint8_t source[] = { 0, 1, 2, 3, 0xff };
	REQUIRE(digest.compute(source, sizeof(source), HashingContext::HASH_XXH128) == OK);
	PackedByteArray bytes;
	bytes.resize(digest.serialize(nullptr));
	digest.serialize(bytes.ptrw());
	CHECK(decode_uint32(bytes.ptr()) == 2);
	ShaderContentDigest decoded;
	uint32_t consumed = 0;
	REQUIRE(ShaderContentDigest::deserialize(bytes.ptr(), bytes.size(), decoded, consumed) == OK);
	CHECK(decoded == digest);
	CHECK(consumed == 20);
	for (int length = 0; length < bytes.size(); length++) {
		CHECK(ShaderContentDigest::deserialize(bytes.ptr(), length, decoded, consumed) == ERR_FILE_CORRUPT);
		CHECK(consumed == 0);
	}
	encode_uint32(0, bytes.ptrw()); // MD5 is not a Metal shader-cache algorithm.
	CHECK(ShaderContentDigest::deserialize(bytes.ptr(), bytes.size(), decoded, consumed) == ERR_FILE_CORRUPT);
	encode_uint32(UINT32_MAX, bytes.ptrw());
	ERR_PRINT_OFF;
	CHECK(ShaderContentDigest::deserialize(bytes.ptr(), bytes.size(), decoded, consumed) == ERR_FILE_CORRUPT);
	ERR_PRINT_ON;
}

TEST_CASE("[Metal][ShaderContentDigest] Legacy stage layout and current codec") {
	uint8_t legacy[52] = {};
	encode_uint32(0x12345678, legacy);
	encode_uint32(1, legacy + 4);
	encode_uint32(1, legacy + 8);
	for (uint32_t i = 0; i < 32; i++) {
		legacy[12 + i] = uint8_t(i);
	}
	encode_uint32(19, legacy + 44);
	encode_uint32(257, legacy + 48);
	for (uint32_t version = 2; version <= 3; version++) {
		ShaderContentStageData stage;
		uint32_t consumed = 0;
		REQUIRE(ShaderContentStageData::deserialize(legacy, sizeof(legacy), version, stage, consumed) == OK);
		CHECK(consumed == 52);
		CHECK(stage.hash.algorithm == HashingContext::HASH_SHA256);
		CHECK(stage.vertex_input_binding_mask == 0x12345678);
		CHECK(stage.source_size == 19);
		CHECK(stage.library_size == 257);
		uint8_t roundtrip[52];
		REQUIRE(stage.serialize(roundtrip, true) == 52);
		CHECK(memcmp(legacy, roundtrip, sizeof(legacy)) == 0);

		const uint8_t source[] = { 9, 8, 7 };
		REQUIRE(stage.hash.compute(source, sizeof(source), HashingContext::HASH_XXH128) == OK);
		PackedByteArray current;
		current.resize(stage.serialize(nullptr, false));
		REQUIRE(current.size() == 40);
		stage.serialize(current.ptrw(), false);
		ShaderContentStageData decoded;
		REQUIRE(ShaderContentStageData::deserialize(current.ptr(), current.size(), 4, decoded, consumed) == OK);
		CHECK(decoded.hash == stage.hash);
		CHECK(decoded.source_size == stage.source_size);
		CHECK(decoded.library_size == stage.library_size);
		for (int length = 0; length < current.size(); length++) {
			CHECK(ShaderContentStageData::deserialize(current.ptr(), length, 4, decoded, consumed) == ERR_FILE_CORRUPT);
		}
	}
}

#ifdef METAL_ENABLED

class TestMetalContainer : public RenderingShaderContainerMetal {
public:
	void set_fixture(HashingContext::HashType p_algorithm) {
		set_hash_algorithm(p_algorithm);
		reflection_data.stage_count = 1;
		reflection_data.pipeline_type = RenderingDeviceCommons::PIPELINE_TYPE_COMPUTE;
		reflection_shader_stages.push_back(RenderingDeviceCommons::SHADER_STAGE_COMPUTE);
		Shader shader;
		shader.shader_stage = RenderingDeviceCommons::SHADER_STAGE_COMPUTE;
		shader.code_compressed_bytes = String("kernel source|compiled metallib").to_utf8_buffer();
		shader.code_decompressed_size = uint32_t(shader.code_compressed_bytes.size());
		shaders.push_back(shader);
		StageData stage;
		stage.source_size = 14;
		stage.library_size = uint32_t(shader.code_compressed_bytes.size()) - stage.source_size;
		REQUIRE(stage.hash.compute(shader.code_compressed_bytes.ptr(), stage.source_size, p_algorithm) == OK);
		mtl_shaders.push_back(stage);
	}
};

TEST_CASE("[Metal][ShaderContentDigest] Container versions and payload round-trip") {
	const HashingContext::HashType algorithms[] = { HashingContext::HASH_SHA256, HashingContext::HASH_XXH128 };
	for (HashingContext::HashType algorithm : algorithms) {
		Ref<TestMetalContainer> original;
		original.instantiate();
		original->set_fixture(algorithm);
		PackedByteArray bytes = original->to_bytes();
		uint32_t version = algorithm == HashingContext::HASH_SHA256 ? 3 : 4;
		CHECK(decode_uint32(bytes.ptr() + 12) == version);
		Ref<TestMetalContainer> decoded;
		decoded.instantiate();
		decoded->set_hash_algorithm(algorithm == HashingContext::HASH_SHA256 ? HashingContext::HASH_XXH128 : HashingContext::HASH_SHA256);
		REQUIRE(decoded->from_bytes(bytes));
		CHECK(decoded->mtl_shaders[0].hash == original->mtl_shaders[0].hash);
		CHECK(decoded->mtl_shaders[0].hash.algorithm == algorithm);
		CHECK(decoded->shaders[0].code_compressed_bytes == original->shaders[0].code_compressed_bytes);
		CHECK(decoded->mtl_shaders[0].library_size == original->mtl_shaders[0].library_size);
		CHECK(decode_uint32(decoded->to_bytes().ptr() + 12) == version);
		if (version == 3) {
			encode_uint32(2, bytes.ptrw() + 12);
			REQUIRE(decoded->from_bytes(bytes));
			CHECK(decoded->mtl_shaders[0].hash.algorithm == HashingContext::HASH_SHA256);
		}
		encode_uint32(UINT32_MAX, bytes.ptrw() + bytes.size() - 4);
		ERR_PRINT_OFF;
		CHECK_FALSE(decoded->from_bytes(bytes));
		ERR_PRINT_ON;
	}
}

#endif

} // namespace TestShaderContentDigest
