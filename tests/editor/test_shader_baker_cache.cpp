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

#include "editor/export/shader_baker/shader_baker_export_plugin.h"

namespace TestShaderBakerCache {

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

} // namespace TestShaderBakerCache

#endif // TOOLS_ENABLED && RD_ENABLED
