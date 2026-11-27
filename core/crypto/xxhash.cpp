/**************************************************************************/
/*  xxhash.cpp                                                            */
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

#include "xxhash.h"

#include "core/error/error_macros.h"

#define XXH_NAMESPACE GODOT_
#include <thirdparty/xxhash/xxhash.h>

Error XXHash128::start() {
	if (state == nullptr) {
		state = XXH3_createState();
		ERR_FAIL_NULL_V(state, ERR_OUT_OF_MEMORY);
	}
	return XXH3_128bits_reset(static_cast<XXH3_state_t *>(state)) == XXH_OK ? OK : FAILED;
}

Error XXHash128::update(const uint8_t *p_data, size_t p_size) {
	ERR_FAIL_NULL_V(state, ERR_UNCONFIGURED);
	ERR_FAIL_COND_V(p_data == nullptr && p_size != 0, ERR_INVALID_PARAMETER);
	return XXH3_128bits_update(static_cast<XXH3_state_t *>(state), p_data, p_size) == XXH_OK ? OK : FAILED;
}

Error XXHash128::finish(unsigned char r_hash[16]) {
	ERR_FAIL_NULL_V(state, ERR_UNCONFIGURED);
	XXH128_canonical_t canonical;
	XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(static_cast<XXH3_state_t *>(state)));
	memcpy(r_hash, canonical.digest, sizeof(canonical.digest));
	return OK;
}

Error XXHash128::hash(const uint8_t *p_data, size_t p_size, unsigned char r_hash[16]) {
	ERR_FAIL_COND_V(p_data == nullptr && p_size != 0, ERR_INVALID_PARAMETER);
	XXH128_canonical_t canonical;
	XXH128_canonicalFromHash(&canonical, XXH3_128bits(p_data, p_size));
	memcpy(r_hash, canonical.digest, sizeof(canonical.digest));
	return OK;
}

XXHash128::~XXHash128() {
	XXH3_freeState(static_cast<XXH3_state_t *>(state));
}
