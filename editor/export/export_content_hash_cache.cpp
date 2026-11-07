/**************************************************************************/
/*  export_content_hash_cache.cpp                                         */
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

#include "export_content_hash_cache.h"

#include "core/io/atomic_file_writer.h"
#include "core/io/config_file.h"
#include "core/io/content_hash.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"

namespace {

bool is_digest(const String &p_digest, HashingContext::HashType p_algorithm) {
	if (p_digest.length() != ContentHash::get_digest_size(p_algorithm) * 2) {
		return false;
	}
	for (int i = 0; i < p_digest.length(); i++) {
		if (!((p_digest[i] >= '0' && p_digest[i] <= '9') || (p_digest[i] >= 'a' && p_digest[i] <= 'f'))) {
			return false;
		}
	}
	return true;
}

Error write_atomic(const String &p_path, const String &p_text) {
	const CharString text = p_text.utf8();
	Vector<uint8_t> bytes;
	bytes.resize(text.length());
	if (!bytes.is_empty()) {
		memcpy(bytes.ptrw(), text.ptr(), text.length());
	}
	return AtomicFileWriter::write(p_path, bytes);
}

Error capture_pair(const String &p_path, HashingContext::HashType p_algorithm, HashingContext::HashType p_previous_algorithm, bool p_legacy_md5, ExportContentHashCache::Entry &r_entry, ExportContentHashCache::Entry &r_previous_entry) {
	ExportContentHashCache::Entry entry;
	ExportContentHashCache::Entry previous;
	entry.algorithm = p_algorithm;
	previous.algorithm = p_previous_algorithm;
	entry.source_modified_time = FileAccess::get_modified_time(p_path);
	previous.source_modified_time = entry.source_modified_time;
	ContentHash::Result source;
	ContentHash::Result previous_source;
	RETURN_IF_ERROR(ContentHash::hash_file_pair(p_path, p_algorithm, p_previous_algorithm, source, previous_source, p_legacy_md5));
	entry.source_hash = ContentHash::hex(source.digest);
	previous.source_hash = ContentHash::hex(previous_source.digest);
	if (p_algorithm == HashingContext::HASH_MD5) {
		entry.legacy_md5 = entry.source_hash;
	} else if (p_legacy_md5) {
		entry.legacy_md5 = ContentHash::hex(source.legacy_md5);
	}
	const String import_path = p_path + ".import";
	if (FileAccess::exists(import_path)) {
		entry.import_modified_time = FileAccess::get_modified_time(import_path);
		previous.import_modified_time = entry.import_modified_time;
		ContentHash::Result import;
		ContentHash::Result previous_import;
		RETURN_IF_ERROR(ContentHash::hash_file_pair(import_path, p_algorithm, p_previous_algorithm, import, previous_import, p_legacy_md5));
		entry.import_hash = ContentHash::hex(import.digest);
		previous.import_hash = ContentHash::hex(previous_import.digest);
		if (p_algorithm == HashingContext::HASH_MD5) {
			entry.legacy_md5 += entry.import_hash;
		} else if (p_legacy_md5) {
			entry.legacy_md5 += ContentHash::hex(import.legacy_md5);
		}
		if (FileAccess::get_modified_time(import_path) != entry.import_modified_time) {
			return ERR_BUSY;
		}
	}
	if (FileAccess::get_modified_time(p_path) != entry.source_modified_time) {
		return ERR_BUSY;
	}
	r_entry = entry;
	r_previous_entry = previous;
	return OK;
}

} // namespace

Error ExportContentHashCache::capture(const String &p_path, HashingContext::HashType p_algorithm, bool p_legacy_md5, Entry &r_entry) {
	Entry entry;
	entry.algorithm = p_algorithm;
	entry.source_modified_time = FileAccess::get_modified_time(p_path);
	ContentHash::Result source;
	RETURN_IF_ERROR(ContentHash::hash_file(p_path, p_algorithm, source, p_legacy_md5));
	entry.source_hash = ContentHash::hex(source.digest);
	if (p_algorithm == HashingContext::HASH_MD5) {
		entry.legacy_md5 = entry.source_hash;
	} else if (p_legacy_md5) {
		entry.legacy_md5 = ContentHash::hex(source.legacy_md5);
	}
	const String import_path = p_path + ".import";
	if (FileAccess::exists(import_path)) {
		entry.import_modified_time = FileAccess::get_modified_time(import_path);
		ContentHash::Result import;
		RETURN_IF_ERROR(ContentHash::hash_file(import_path, p_algorithm, import, p_legacy_md5));
		entry.import_hash = ContentHash::hex(import.digest);
		if (p_algorithm == HashingContext::HASH_MD5) {
			entry.legacy_md5 += entry.import_hash;
		} else if (p_legacy_md5) {
			entry.legacy_md5 += ContentHash::hex(import.legacy_md5);
		}
		if (FileAccess::get_modified_time(import_path) != entry.import_modified_time) {
			return ERR_BUSY;
		}
	}
	if (FileAccess::get_modified_time(p_path) != entry.source_modified_time) {
		return ERR_BUSY;
	}
	r_entry = entry;
	return OK;
}

Error ExportContentHashCache::refresh(const String &p_path, HashingContext::HashType p_algorithm, bool p_legacy_md5, Entry &r_entry, bool &r_matches) {
	r_matches = false;
	const String import_path = p_path + ".import";
	const uint64_t import_time = FileAccess::exists(import_path) ? FileAccess::get_modified_time(import_path) : 0;
	const bool legacy_state_matches = p_algorithm == HashingContext::HASH_MD5 || p_legacy_md5 == !r_entry.legacy_md5.is_empty();
	if (!r_entry.legacy && r_entry.algorithm == p_algorithm && FileAccess::exists(p_path) &&
			r_entry.source_modified_time == FileAccess::get_modified_time(p_path) &&
			r_entry.import_modified_time == import_time &&
			FileAccess::exists(import_path) == !r_entry.import_hash.is_empty() &&
			legacy_state_matches) {
		r_entry.used = true;
		r_matches = true;
		return OK;
	}

	// Validate the recorded algorithm before trusting the current bytes as a new baseline.
	Entry current;
	if (r_entry.algorithm != p_algorithm && r_entry.algorithm != HashingContext::HASH_MD5) {
		Entry previous;
		RETURN_IF_ERROR(capture_pair(p_path, p_algorithm, r_entry.algorithm, p_legacy_md5, current, previous));
		r_matches = previous.source_hash == r_entry.source_hash && previous.import_hash == r_entry.import_hash;
	} else {
		RETURN_IF_ERROR(capture(p_path, p_algorithm, p_legacy_md5 || r_entry.algorithm == HashingContext::HASH_MD5, current));
		if (r_entry.algorithm == p_algorithm) {
			r_matches = current.source_hash == r_entry.source_hash && current.import_hash == r_entry.import_hash;
		} else {
			r_matches = current.legacy_md5 == r_entry.source_hash + r_entry.import_hash;
		}
	}
	if (r_matches) {
		current.saved_path = r_entry.saved_path;
		current.used = true;
		if (!p_legacy_md5 && p_algorithm != HashingContext::HASH_MD5) {
			current.legacy_md5 = String();
		}
		r_entry = current;
	}
	return OK;
}

Error ExportContentHashCache::load(const String &p_base_path, HashMap<String, Entry> &r_entries) {
	r_entries.clear();
	const String path = p_base_path.path_join("file_cache_v2");
	if (FileAccess::exists(path)) {
		Ref<ConfigFile> config;
		config.instantiate();
		RETURN_IF_ERROR(config->load(path));
		ERR_FAIL_COND_V(int(config->get_value("_cache", "version", 0)) != 2, ERR_FILE_UNRECOGNIZED);
		HashMap<String, Entry> entries;
		for (const String &section : config->get_sections()) {
			if (section == "_cache") {
				continue;
			}
			const String source_path = config->get_value(section, "path", "");
			ERR_FAIL_COND_V(source_path.is_empty() || entries.has(source_path), ERR_FILE_CORRUPT);
			Entry entry;
			RETURN_IF_ERROR(ContentHash::parse_algorithm(config->get_value(section, "algorithm", ""), entry.algorithm));
			ERR_FAIL_COND_V(!ContentHash::is_content_algorithm(entry.algorithm), ERR_FILE_CORRUPT);
			entry.source_hash = config->get_value(section, "source_hash", "");
			entry.import_hash = config->get_value(section, "import_hash", "");
			entry.legacy_md5 = config->get_value(section, "legacy_md5", "");
			entry.source_modified_time = config->get_value(section, "source_modified_time", 0);
			entry.import_modified_time = config->get_value(section, "import_modified_time", 0);
			entry.saved_path = config->get_value(section, "saved_path", "");
			ERR_FAIL_COND_V(!is_digest(entry.source_hash, entry.algorithm) ||
							(!entry.import_hash.is_empty() && !is_digest(entry.import_hash, entry.algorithm)),
					ERR_FILE_CORRUPT);
			const int legacy_size = entry.import_hash.is_empty() ? 32 : 64;
			ERR_FAIL_COND_V(!entry.legacy_md5.is_empty() &&
							(entry.legacy_md5.length() != legacy_size ||
									!is_digest(entry.legacy_md5.left(32), HashingContext::HASH_MD5) ||
									(legacy_size == 64 && !is_digest(entry.legacy_md5.substr(32), HashingContext::HASH_MD5))),
					ERR_FILE_CORRUPT);
			entries[source_path] = entry;
		}
		r_entries = entries;
		return OK;
	}

	Ref<FileAccess> file = FileAccess::open(p_base_path.path_join("file_cache"), FileAccess::READ);
	if (file.is_null()) {
		return OK;
	}
	while (!file->eof_reached()) {
		const String line = file->get_line();
		if (line.is_empty()) {
			continue;
		}
		const Vector<String> fields = line.split("::");
		ERR_FAIL_COND_V(fields.size() != 4, ERR_FILE_CORRUPT);
		const String md5 = fields[1].strip_edges();
		ERR_FAIL_COND_V(md5.length() != 32 && md5.length() != 64, ERR_FILE_CORRUPT);
		Entry entry;
		entry.source_hash = md5.left(32);
		entry.import_hash = md5.substr(32);
		ERR_FAIL_COND_V(!is_digest(entry.source_hash, HashingContext::HASH_MD5) ||
						(!entry.import_hash.is_empty() && !is_digest(entry.import_hash, HashingContext::HASH_MD5)),
				ERR_FILE_CORRUPT);
		entry.legacy_md5 = md5;
		entry.source_modified_time = fields[2].strip_edges().to_int();
		entry.saved_path = fields[3];
		entry.legacy = true;
		r_entries[fields[0]] = entry;
	}
	return file->get_error() == ERR_FILE_EOF ? OK : file->get_error();
}

Error ExportContentHashCache::save(const String &p_base_path, const HashMap<String, Entry> &p_entries, bool p_legacy_md5) {
	Ref<ConfigFile> config;
	config.instantiate();
	config->set_value("_cache", "version", 2);
	String legacy_text;
	int entry_index = 0;
	for (const KeyValue<String, Entry> &item : p_entries) {
		const Entry &entry = item.value;
		if (!entry.used) {
			continue;
		}
		const String section = "entry_" + itos(entry_index++);
		config->set_value(section, "path", item.key);
		config->set_value(section, "algorithm", ContentHash::get_algorithm_name(entry.algorithm));
		config->set_value(section, "source_hash", entry.source_hash);
		config->set_value(section, "import_hash", entry.import_hash);
		config->set_value(section, "source_modified_time", entry.source_modified_time);
		config->set_value(section, "import_modified_time", entry.import_modified_time);
		config->set_value(section, "saved_path", entry.saved_path);
		if (p_legacy_md5) {
			const String md5 = entry.algorithm == HashingContext::HASH_MD5 ? entry.source_hash + entry.import_hash : entry.legacy_md5;
			ERR_FAIL_COND_V(md5.is_empty(), ERR_UNCONFIGURED);
			config->set_value(section, "legacy_md5", md5);
			legacy_text += item.key + "::" + md5 + "::" + itos(entry.source_modified_time) + "::" + entry.saved_path + "\n";
		}
	}
	RETURN_IF_ERROR(write_atomic(p_base_path.path_join("file_cache_v2"), config->encode_to_text()));
	const String legacy_path = p_base_path.path_join("file_cache");
	if (p_legacy_md5) {
		return write_atomic(legacy_path, legacy_text);
	}
	if (FileAccess::exists(legacy_path)) {
		return DirAccess::remove_absolute(legacy_path);
	}
	return OK;
}
