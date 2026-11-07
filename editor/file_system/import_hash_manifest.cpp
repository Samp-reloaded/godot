/**************************************************************************/
/*  import_hash_manifest.cpp                                              */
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

#include "import_hash_manifest.h"

#include "core/io/atomic_file_writer.h"
#include "core/io/config_file.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"

namespace {

bool valid_digest(const String &p_value, HashingContext::HashType p_algorithm) {
	if (p_value.length() != ContentHash::get_digest_size(p_algorithm) * 2) {
		return false;
	}
	for (int i = 0; i < p_value.length(); i++) {
		const char32_t character = p_value[i];
		if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') || (character >= 'A' && character <= 'F'))) {
			return false;
		}
	}
	return true;
}

Error atomic_write(const String &p_path, const String &p_contents) {
	return AtomicFileWriter::write(p_path, p_contents.to_utf8_buffer());
}

struct FileStamp {
	String path;
	uint64_t time = 0;
	int64_t size = 0;
};

Error take_stamps(const String &p_source, const Vector<String> &p_dest_paths, Vector<FileStamp> &r_stamps) {
	Vector<String> paths = p_dest_paths;
	paths.push_back(p_source);
	paths.push_back(p_source + ".import");
	for (const String &path : paths) {
		if (!FileAccess::exists(path)) {
			return ERR_FILE_NOT_FOUND;
		}
		r_stamps.push_back({ path, FileAccess::get_modified_time(path), FileAccess::get_size(path) });
	}
	return OK;
}

bool stamps_match(const Vector<FileStamp> &p_stamps) {
	for (const FileStamp &stamp : p_stamps) {
		if (!FileAccess::exists(stamp.path) || FileAccess::get_modified_time(stamp.path) != stamp.time || FileAccess::get_size(stamp.path) != stamp.size) {
			return false;
		}
	}
	return true;
}

struct Hashes {
	ContentHash::Result source;
	ContentHash::Result dest;
	ContentHash::Result import;
};

Error calculate(const String &p_source, const Vector<String> &p_dest_paths, const ContentHashPolicy &p_policy, bool p_need_md5, Hashes &r_hashes) {
	Error err = ContentHash::hash_file(p_source + ".import", p_policy.content_algorithm, r_hashes.import, p_need_md5);
	if (err == OK) {
		err = ContentHash::hash_file(p_source, p_policy.content_algorithm, r_hashes.source, p_need_md5);
	}
	if (err == OK && !p_dest_paths.is_empty()) {
		err = ContentHash::hash_files(p_dest_paths, p_policy.content_algorithm, r_hashes.dest, p_need_md5);
	}
	return err;
}

Error publish(const String &p_base_path, const ContentHashPolicy &p_policy, const String &p_editor_cache_dir, const Hashes &p_hashes) {
	const bool write_md5 = p_policy.content_algorithm == HashingContext::HASH_MD5 || p_policy.generate_legacy_md5;
	if (write_md5) {
		Error err = ImportHashManifest::invalidate_legacy_filesystem_cache(p_editor_cache_dir);
		if (err != OK) {
			return err;
		}
		const String source_md5 = ContentHash::hex(p_policy.content_algorithm == HashingContext::HASH_MD5 ? p_hashes.source.digest : p_hashes.source.legacy_md5);
		String contents = "source_md5=\"" + source_md5 + "\"\n";
		if (!p_hashes.dest.digest.is_empty()) {
			contents += "dest_md5=\"" + ContentHash::hex(p_policy.content_algorithm == HashingContext::HASH_MD5 ? p_hashes.dest.digest : p_hashes.dest.legacy_md5) + "\"\n";
		}
		err = atomic_write(p_base_path + ".md5", contents);
		if (err != OK) {
			return err;
		}
	}
	String contents = "version=1\nalgorithm=\"" + ContentHash::get_algorithm_name(p_policy.content_algorithm) + "\"\n";
	contents += "source_hash=\"" + ContentHash::hex(p_hashes.source.digest) + "\"\n";
	contents += "dest_hash=\"" + ContentHash::hex(p_hashes.dest.digest) + "\"\n";
	contents += "import_hash=\"" + ContentHash::hex(p_hashes.import.digest) + "\"\n";
	Error err = atomic_write(p_base_path + ".hash", contents);
	if (err != OK) {
		return err;
	}
	if (!write_md5 && FileAccess::exists(p_base_path + ".md5")) {
		err = DirAccess::remove_absolute(p_base_path + ".md5");
		if (err != OK && FileAccess::exists(p_base_path + ".md5")) {
			return err;
		}
	}
	return OK;
}

} // namespace

String ImportHashManifest::Digest::encode() const {
	return value.is_empty() ? String() : ContentHash::get_algorithm_name(algorithm) + ":" + value;
}

Error ImportHashManifest::Digest::decode(const String &p_text, Digest &r_digest, bool p_legacy) {
	r_digest = Digest();
	if (p_text.is_empty()) {
		return OK;
	}
	if (p_legacy) {
		r_digest.value = p_text;
	} else {
		if (p_text.get_slice_count(":") != 2) {
			return ERR_FILE_CORRUPT;
		}
		Error err = ContentHash::parse_algorithm(p_text.get_slice(":", 0), r_digest.algorithm);
		if (err != OK) {
			return err;
		}
		r_digest.value = p_text.get_slice(":", 1);
	}
	return valid_digest(r_digest.value, r_digest.algorithm) ? OK : ERR_FILE_CORRUPT;
}

String ImportHashManifest::policy_key(const ContentHashPolicy &p_policy) {
	return ContentHash::get_algorithm_name(p_policy.content_algorithm) + ":" + ((p_policy.content_algorithm == HashingContext::HASH_MD5 || p_policy.generate_legacy_md5) ? "1" : "0");
}

Error ImportHashManifest::hash_import_file(const String &p_source, HashingContext::HashType p_algorithm, Digest &r_digest) {
	r_digest.algorithm = p_algorithm;
	r_digest.value = String();
	ContentHash::Result result;
	Error err = ContentHash::hash_file(p_source + ".import", p_algorithm, result);
	if (err == OK) {
		r_digest.value = ContentHash::hex(result.digest);
	}
	return err;
}

Error ImportHashManifest::load(const String &p_base_path, Record &r_record) {
	r_record = Record();
	const bool legacy = !FileAccess::exists(p_base_path + ".hash");
	Ref<ConfigFile> config;
	config.instantiate();
	Error err = config->load(p_base_path + (legacy ? ".md5" : ".hash"));
	if (err != OK) {
		return err;
	}
	r_record.legacy = legacy;
	if (legacy) {
		r_record.source_hash = config->get_value("", "source_md5", "");
		r_record.dest_hash = config->get_value("", "dest_md5", "");
	} else {
		const Variant version = config->get_value("", "version", 0);
		const Variant algorithm = config->get_value("", "algorithm", "");
		if (version.get_type() != Variant::INT || int(version) != 1 || algorithm.get_type() != Variant::STRING) {
			return ERR_FILE_CORRUPT;
		}
		err = ContentHash::parse_algorithm(algorithm, r_record.algorithm);
		if (err != OK || !ContentHash::is_content_algorithm(r_record.algorithm)) {
			return ERR_FILE_UNRECOGNIZED;
		}
		r_record.source_hash = config->get_value("", "source_hash", "");
		r_record.dest_hash = config->get_value("", "dest_hash", "");
		r_record.import_hash = config->get_value("", "import_hash", "");
	}
	if (!valid_digest(r_record.source_hash, r_record.algorithm) || (!r_record.dest_hash.is_empty() && !valid_digest(r_record.dest_hash, r_record.algorithm)) || (!legacy && !valid_digest(r_record.import_hash, r_record.algorithm))) {
		return ERR_FILE_CORRUPT;
	}
	return OK;
}

Error ImportHashManifest::write(const String &p_source, const Vector<String> &p_dest_paths, const String &p_base_path, const ContentHashPolicy &p_policy, const String &p_editor_cache_dir) {
	Vector<FileStamp> stamps;
	Error err = take_stamps(p_source, p_dest_paths, stamps);
	if (err != OK) {
		return err;
	}
	Hashes hashes;
	err = calculate(p_source, p_dest_paths, p_policy, p_policy.generate_legacy_md5, hashes);
	if (err != OK) {
		return err;
	}
	if (!stamps_match(stamps)) {
		return ERR_BUSY;
	}
	return publish(p_base_path, p_policy, p_editor_cache_dir, hashes);
}

Error ImportHashManifest::verify_and_migrate(const String &p_source, const Vector<String> &p_dest_paths, const String &p_base_path, const ContentHashPolicy &p_policy, const String &p_editor_cache_dir, bool &r_changed) {
	r_changed = false;
	Record old;
	Error err = load(p_base_path, old);
	if (err != OK) {
		return err;
	}
	Vector<FileStamp> stamps;
	err = take_stamps(p_source, p_dest_paths, stamps);
	if (err != OK) {
		return err;
	}
	Hashes hashes;
	Hashes baseline;
	err = ContentHash::hash_file_pair(p_source + ".import", p_policy.content_algorithm, old.algorithm, hashes.import, baseline.import, p_policy.generate_legacy_md5);
	if (err == OK) {
		err = ContentHash::hash_file_pair(p_source, p_policy.content_algorithm, old.algorithm, hashes.source, baseline.source, p_policy.generate_legacy_md5);
	}
	if (err == OK && !p_dest_paths.is_empty()) {
		err = ContentHash::hash_files_pair(p_dest_paths, p_policy.content_algorithm, old.algorithm, hashes.dest, baseline.dest, p_policy.generate_legacy_md5);
	}
	if (err != OK) {
		return err;
	}
	if (!stamps_match(stamps)) {
		return ERR_BUSY;
	}
	if (ContentHash::hex(baseline.source.digest) != old.source_hash || (!old.import_hash.is_empty() && ContentHash::hex(baseline.import.digest) != old.import_hash) || (!p_dest_paths.is_empty() && (old.dest_hash.is_empty() || ContentHash::hex(baseline.dest.digest) != old.dest_hash))) {
		r_changed = true;
		return OK;
	}
	return publish(p_base_path, p_policy, p_editor_cache_dir, hashes);
}

Error ImportHashManifest::invalidate_legacy_filesystem_cache(const String &p_editor_cache_dir) {
	if (p_editor_cache_dir.is_empty()) {
		return OK;
	}
	const String path = p_editor_cache_dir.path_join("filesystem_cache10");
	if (!FileAccess::exists(path)) {
		return OK;
	}
	Error err = DirAccess::remove_absolute(path);
	return !FileAccess::exists(path) ? OK : (err == OK ? ERR_FILE_CANT_WRITE : err);
}
