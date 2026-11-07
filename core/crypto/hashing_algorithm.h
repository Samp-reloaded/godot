/**************************************************************************/
/*  hashing_algorithm.h                                                   */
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

#pragma once

#include "core/crypto/hashing_context.h"

// Internal providers for HashingContext and content fingerprints. This registry
// does not enable an algorithm for authentication, signatures or encryption.
struct HashingAlgorithm {
	HashingContext::HashType type;
	const char *name;
	int digest_size;
	// Stable serialized identity, independent of the scripting enum. UINT32_MAX
	// excludes an algorithm from content manifests and pack directories.
	uint32_t content_format_id;

	void *(*create_context)();
	void (*delete_context)(void *p_context);
	Error (*start)(void *p_context);
	Error (*update)(void *p_context, const uint8_t *p_data, size_t p_size);
	Error (*finish)(void *p_context, uint8_t *r_digest);
	Error (*hash)(const uint8_t *p_data, size_t p_size, uint8_t *r_digest);

	bool supports_content() const { return content_format_id != UINT32_MAX; }

	static const HashingAlgorithm *get(HashingContext::HashType p_type);
	static const HashingAlgorithm *get_content_by_name(const String &p_name);
	static const HashingAlgorithm *get_content_by_format_id(uint32_t p_format_id);
};
