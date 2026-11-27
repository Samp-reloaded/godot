/**************************************************************************/
/*  hashing_context.cpp                                                   */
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

#include "hashing_context.h"

#include "core/crypto/hashing_algorithm.h"
#include "core/object/class_db.h"

PackedByteArray HashingContext::hash_buffer(const PackedByteArray &p_data, HashType p_type) {
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(p_type);
	ERR_FAIL_NULL_V(algorithm, PackedByteArray());
	PackedByteArray digest;
	digest.resize(algorithm->digest_size);
	Error err = algorithm->hash(p_data.ptr(), p_data.size(), digest.ptrw());
	ERR_FAIL_COND_V(err != OK, PackedByteArray());
	return digest;
}

Error HashingContext::start(HashType p_type) {
	ERR_FAIL_COND_V(ctx != nullptr, ERR_ALREADY_IN_USE);
	_create_ctx(p_type);
	ERR_FAIL_NULL_V(ctx, ERR_UNAVAILABLE);
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(type);
	Error err = algorithm->start(ctx);
	if (err != OK) {
		_delete_ctx();
	}
	return err;
}

Error HashingContext::update(const PackedByteArray &p_chunk) {
	return update_bytes(p_chunk.ptr(), p_chunk.size());
}

Error HashingContext::update_bytes(const uint8_t *p_bytes, size_t p_size) {
	ERR_FAIL_NULL_V(ctx, ERR_UNCONFIGURED);
	ERR_FAIL_COND_V(p_size == 0 || p_bytes == nullptr, FAILED);
	return HashingAlgorithm::get(type)->update(ctx, p_bytes, p_size);
}

PackedByteArray HashingContext::finish() {
	ERR_FAIL_NULL_V(ctx, PackedByteArray());
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(type);
	PackedByteArray out;
	out.resize(algorithm->digest_size);
	Error err = algorithm->finish(ctx, out.ptrw());
	_delete_ctx();
	ERR_FAIL_COND_V(err != OK, PackedByteArray());
	return out;
}

void HashingContext::_create_ctx(HashType p_type) {
	type = p_type;
	const HashingAlgorithm *algorithm = HashingAlgorithm::get(type);
	ctx = algorithm != nullptr ? algorithm->create_context() : nullptr;
}

void HashingContext::_delete_ctx() {
	if (ctx != nullptr) {
		HashingAlgorithm::get(type)->delete_context(ctx);
	}
	ctx = nullptr;
}

void HashingContext::_bind_methods() {
	ClassDB::bind_static_method("HashingContext", D_METHOD("hash_buffer", "data", "type"), &HashingContext::hash_buffer);
	ClassDB::bind_method(D_METHOD("start", "type"), &HashingContext::start);
	ClassDB::bind_method(D_METHOD("update", "chunk"), &HashingContext::update);
	ClassDB::bind_method(D_METHOD("finish"), &HashingContext::finish);
	BIND_ENUM_CONSTANT(HASH_MD5);
	BIND_ENUM_CONSTANT(HASH_SHA1);
	BIND_ENUM_CONSTANT(HASH_SHA256);
	BIND_ENUM_CONSTANT(HASH_XXH128);
}

HashingContext::~HashingContext() {
	if (ctx != nullptr) {
		_delete_ctx();
	}
}
