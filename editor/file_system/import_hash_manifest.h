/**************************************************************************/
/*  import_hash_manifest.h                                                */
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

#include "core/io/content_hash.h"
#include "core/io/content_hash_policy.h"

class ImportHashManifest {
public:
	struct Digest {
		HashingContext::HashType algorithm = HashingContext::HASH_MD5;
		String value;

		bool is_empty() const { return value.is_empty(); }
		String encode() const;
		static Error decode(const String &p_text, Digest &r_digest, bool p_legacy = false);
	};

	struct Record {
		HashingContext::HashType algorithm = HashingContext::HASH_MD5;
		String source_hash;
		String dest_hash;
		String import_hash;
		bool legacy = false;
	};

	static String policy_key(const ContentHashPolicy &p_policy);
	static Error hash_import_file(const String &p_source, HashingContext::HashType p_algorithm, Digest &r_digest);
	static Error load(const String &p_base_path, Record &r_record);
	// Only call after the importer has successfully generated the current outputs.
	static Error write(const String &p_source, const Vector<String> &p_dest_paths, const String &p_base_path, const ContentHashPolicy &p_policy, const String &p_editor_cache_dir);
	// A mismatch sets r_changed, without publishing a new trusted baseline.
	static Error verify_and_migrate(const String &p_source, const Vector<String> &p_dest_paths, const String &p_base_path, const ContentHashPolicy &p_policy, const String &p_editor_cache_dir, bool &r_changed);
	static Error invalidate_legacy_filesystem_cache(const String &p_editor_cache_dir);
};
