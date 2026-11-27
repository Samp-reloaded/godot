/**************************************************************************/
/*  pck_packer.cpp                                                        */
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

#include "pck_packer.h"

#include "core/io/content_hash.h"
#include "core/io/file_access.h"
#include "core/io/file_access_encrypted.h"
#include "core/io/file_access_pack.h" // PACK_HEADER_MAGIC, PACK_FORMAT_VERSION
#include "core/object/class_db.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/version.h"

static int _get_pad(int p_alignment, int p_n) {
	int rest = p_n % p_alignment;
	int pad = 0;
	if (rest > 0) {
		pad = p_alignment - rest;
	}

	return pad;
}

void PCKPacker::_bind_methods() {
	ClassDB::bind_method(D_METHOD("pck_start", "pck_path", "alignment", "key", "encrypt_directory"), &PCKPacker::pck_start, DEFVAL(32), DEFVAL("0000000000000000000000000000000000000000000000000000000000000000"), DEFVAL(false));
	ClassDB::bind_method(D_METHOD("add_file", "target_path", "source_path", "encrypt"), &PCKPacker::add_file, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("add_file_from_buffer", "target_path", "data", "encrypt"), &PCKPacker::add_file_from_buffer, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("add_file_removal", "target_path"), &PCKPacker::add_file_removal);
	ClassDB::bind_method(D_METHOD("flush", "verbose"), &PCKPacker::flush, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("set_hash_algorithm", "algorithm"), &PCKPacker::set_hash_algorithm);
	ClassDB::bind_method(D_METHOD("get_hash_algorithm"), &PCKPacker::get_hash_algorithm);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "hash_algorithm", PROPERTY_HINT_ENUM, "MD5:0,SHA256:2,XXH128:3", PROPERTY_USAGE_DEFAULT | PROPERTY_USAGE_CLASS_IS_ENUM, "HashingContext.HashType"), "set_hash_algorithm", "get_hash_algorithm");
}

void PCKPacker::set_hash_algorithm(HashingContext::HashType p_algorithm) {
	ERR_FAIL_COND_MSG(file.is_valid(), "The hash algorithm cannot change while a pack is open.");
	ERR_FAIL_COND_MSG(ContentHash::to_format_id(p_algorithm) == UINT32_MAX, "Unsupported pack content hash algorithm.");
	hash_algorithm = p_algorithm;
}

HashingContext::HashType PCKPacker::get_hash_algorithm() const {
	return hash_algorithm;
}

Error PCKPacker::pck_start(const String &p_pck_path, int p_alignment, const String &p_key, bool p_encrypt_directory) {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::start");
	ERR_FAIL_COND_V_MSG((p_key.is_empty() || !p_key.is_valid_hex_number(false) || p_key.length() != 64), ERR_CANT_CREATE, "Invalid Encryption Key (must be 64 characters long).");
	ERR_FAIL_COND_V_MSG(p_alignment <= 0, ERR_CANT_CREATE, "Invalid alignment, must be greater then 0.");

	String _key = p_key.to_lower();
	key.resize(32);
	for (int i = 0; i < 32; i++) {
		int v = 0;
		if (i * 2 < _key.length()) {
			char32_t ct = _key[i * 2];
			if (is_digit(ct)) {
				ct = ct - '0';
			} else if (ct >= 'a' && ct <= 'f') {
				ct = 10 + ct - 'a';
			}
			v |= ct << 4;
		}

		if (i * 2 + 1 < _key.length()) {
			char32_t ct = _key[i * 2 + 1];
			if (is_digit(ct)) {
				ct = ct - '0';
			} else if (ct >= 'a' && ct <= 'f') {
				ct = 10 + ct - 'a';
			}
			v |= ct;
		}
		key.write[i] = v;
	}
	enc_dir = p_encrypt_directory;

	file = FileAccess::open(p_pck_path, FileAccess::WRITE);
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_CANT_CREATE, vformat("Can't open file to write: '%s'.", String(p_pck_path)));

	alignment = p_alignment;

	file->store_32(PACK_HEADER_MAGIC);
	const uint32_t version = hash_algorithm == HashingContext::HASH_MD5 ? PACK_FORMAT_VERSION_V4 : PACK_FORMAT_VERSION_V5;
	file->store_32(version);
	file->store_32(GODOT_VERSION_MAJOR);
	file->store_32(GODOT_VERSION_MINOR);
	file->store_32(GODOT_VERSION_PATCH);

	uint32_t pack_flags = PACK_REL_FILEBASE;
	if (enc_dir) {
		pack_flags |= PACK_DIR_ENCRYPTED;
	}
	file->store_32(pack_flags); // flags

	file_base_ofs = file->get_position();
	file->store_64(0); // Files base.

	dir_base_ofs = file->get_position();
	file->store_64(0); // Directory offset.

	for (int i = 0; i < 16; i++) {
		// V5 uses the first word after the sparse bundle salt for its hash ID.
		file->store_32(version == PACK_FORMAT_VERSION_V5 && i == 8 ? ContentHash::to_format_id(hash_algorithm) : 0);
	}

	// Align for first file.
	int pad = _get_pad(alignment, file->get_position());
	for (int i = 0; i < pad; i++) {
		file->store_8(0);
	}

	file_base = file->get_position();
	file->seek(file_base_ofs);
	file->store_64(file_base); // Update files base.
	file->seek(file_base);

	files.clear();

	return OK;
}

Error PCKPacker::add_file_removal(const String &p_target_path) {
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");

	File pf;
	// Normalize the target path the same way as the packed file index.
	pf.path = p_target_path.simplify_path().trim_prefix("res://");
	pf.ofs = file->get_position();
	pf.size = 0;
	pf.removal = true;

	pf.digest.resize_initialized(ContentHash::get_digest_size(hash_algorithm));

	files.push_back(pf);

	return OK;
}

Error PCKPacker::add_file(const String &p_target_path, const String &p_source_path, bool p_encrypt) {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::add_file");
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");

	Ref<FileAccess> f;
	Vector<uint8_t> data;
	{
		GodotProfileExecutionZone("godot_resources", "PCKPacker::read_source");
		f = FileAccess::open(p_source_path, FileAccess::READ);
		if (f.is_null()) {
			return ERR_FILE_CANT_OPEN;
		}
		const uint64_t length = f->get_length();
		ERR_FAIL_COND_V(length > uint64_t(INT64_MAX), ERR_FILE_CANT_READ);
		data = f->get_buffer(length);
		ERR_FAIL_COND_V(uint64_t(data.size()) != length, ERR_FILE_CANT_READ);
	}

	return _add_file(p_target_path, p_source_path, data, p_encrypt);
}

Error PCKPacker::add_file_from_buffer(const String &p_target_path, const Vector<uint8_t> &p_data, bool p_encrypt) {
	return _add_file(p_target_path, "<PackedByteArray>", p_data, p_encrypt);
}

Error PCKPacker::_add_file(const String &p_target_path, const String &p_source_path, const Vector<uint8_t> &p_data, bool p_encrypt) {
	GodotProfileExecutionBytes("godot_resources", "PCKPacker::write_entry", p_data.size());
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");

	File pf;
	// Normalize the target path the same way as the packed file index.
	pf.path = p_target_path.simplify_path().trim_prefix("res://");
	pf.src_path = p_source_path;
	pf.ofs = file->get_position();
	pf.size = p_data.size();
	pf.encrypted = p_encrypt;

	uint8_t envelope_digest[16];
	const bool reuse_envelope_digest = p_encrypt && hash_algorithm == HashingContext::HASH_MD5;
	if (reuse_envelope_digest) {
		RETURN_IF_ERROR(pf.digest.resize(sizeof(envelope_digest)));
	} else {
		GodotProfileExecutionZone("godot_resources", "PCKPacker::hash_payload");
		ContentHash::Result hash;
		RETURN_IF_ERROR(ContentHash::hash_buffer(p_data, hash_algorithm, hash));
		pf.digest = hash.digest;
	}
	if (p_encrypt) {
		GodotProfileExecutionZone("godot_resources", "PCKPacker::hash_encrypt_and_write_payload");
		// The encrypted file envelope still uses MD5, independently of the PCK directory.
		uint8_t *md5 = reuse_envelope_digest ? pf.digest.ptrw() : envelope_digest;
		RETURN_IF_ERROR(FileAccessEncrypted::store_encrypted(*file.ptr(), p_data, key, md5, false));
	} else {
		GodotProfileExecutionZone("godot_resources", "PCKPacker::write_payload");
		ERR_FAIL_COND_V(!file->store_buffer(p_data), ERR_FILE_CANT_WRITE);
	}

	int pad = _get_pad(alignment, file->get_position());
	{
		GodotProfileExecutionZone("godot_resources", "PCKPacker::align_payload");
		for (int j = 0; j < pad; j++) {
			ERR_FAIL_COND_V(!file->store_8(0), ERR_FILE_CANT_WRITE);
		}
	}

	files.push_back(pf);

	return OK;
}

Error PCKPacker::flush(bool p_verbose) {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::flush");
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");
#ifdef GODOT_USE_PERFETTO
	TRACE_EVENT_INSTANT("godot_resources", "PCKPacker::directory_layout", "entries", files.size(), "encrypted", enc_dir, "alignment", alignment);
#endif

	Ref<FileAccessEncrypted> fae;
	Ref<FileAccess> fhead;
	{
		GodotProfileExecutionZone("godot_resources", "PCKPacker::prepare_directory");
		int dir_padding = _get_pad(alignment, file->get_position());
		for (int i = 0; i < dir_padding; i++) {
			file->store_8(0);
		}

		// Write directory.
		uint64_t dir_offset = file->get_position();
		file->seek(dir_base_ofs);
		file->store_64(dir_offset);
		file->seek(dir_offset);

		file->store_32(uint32_t(files.size()));

		fhead = file;

		if (enc_dir) {
			fae.instantiate();
			ERR_FAIL_COND_V(fae.is_null(), ERR_CANT_CREATE);

			Error err = fae->open_and_parse(file, key, FileAccessEncrypted::MODE_WRITE_AES256, false);
			ERR_FAIL_COND_V(err != OK, ERR_CANT_CREATE);

			fhead = fae;
		}
	}

	{
		GodotProfileExecutionZone("godot_resources", "PCKPacker::write_directory_entries");
		const int file_num = files.size();
		for (int i = 0; i < file_num; i++) {
			CharString utf8_string = files[i].path.utf8();
			int string_len = utf8_string.length();
			int pad = _get_pad(4, string_len);

			fhead->store_32(uint32_t(string_len + pad));
			fhead->store_buffer((const uint8_t *)utf8_string.get_data(), string_len);
			for (int j = 0; j < pad; j++) {
				fhead->store_8(0);
			}

			fhead->store_64(files[i].ofs - file_base);
			fhead->store_64(files[i].size);
			fhead->store_buffer(files[i].digest);

			uint32_t flags = 0;
			if (files[i].encrypted) {
				flags |= PACK_FILE_ENCRYPTED;
			}
			if (files[i].removal) {
				flags |= PACK_FILE_REMOVAL;
			}
			fhead->store_32(flags);

			if (p_verbose) {
				print_line(vformat("[%d/%d - %d%%] PCKPacker flush: %s -> %s", i + 1, file_num, float(i + 1) / file_num * 100, files[i].src_path, files[i].path));
			}
		}
	}

	if (fae.is_valid()) {
		GodotProfileExecutionZone("godot_resources", "PCKPacker::finalize_encrypted_directory");
		fhead.unref();
		fae.unref();
	}

	{
		GodotProfileExecutionZone("godot_resources", "PCKPacker::close_output");
		file.unref();
		fhead.unref();
	}
	return OK;
}

PCKPacker::~PCKPacker() {
	if (file.is_valid()) {
		flush();
	}
}
