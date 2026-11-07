/**************************************************************************/
/*  export_content_hash_cache.h                                           */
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
#include "core/templates/hash_map.h"
#include "core/variant/variant.h"

class ExportContentHashCache {
public:
	struct Entry {
		HashingContext::HashType algorithm = HashingContext::HASH_MD5;
		String source_hash;
		String import_hash;
		String legacy_md5;
		uint64_t source_modified_time = 0;
		uint64_t import_modified_time = 0;
		String saved_path;
		bool used = false;
		bool legacy = false;
	};

	static Error capture(const String &p_path, HashingContext::HashType p_algorithm, bool p_legacy_md5, Entry &r_entry);
	static Error refresh(const String &p_path, HashingContext::HashType p_algorithm, bool p_legacy_md5, Entry &r_entry, bool &r_matches);
	static Error load(const String &p_base_path, HashMap<String, Entry> &r_entries);
	static Error save(const String &p_base_path, const HashMap<String, Entry> &p_entries, bool p_legacy_md5);
};
