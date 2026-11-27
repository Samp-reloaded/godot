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
#include "core/io/marshalls.h"
#include "core/object/class_db.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/version.h"

static int _get_pad(int p_alignment, uint64_t p_n) {
	const int rest = int(p_n % p_alignment);
	int pad = 0;
	if (rest > 0) {
		pad = p_alignment - rest;
	}

	return pad;
}

namespace {

constexpr uint64_t PCK_HEADER_BYTES = 6 * sizeof(uint32_t) + 2 * sizeof(uint64_t) + 16 * sizeof(uint32_t);
constexpr uint64_t PCK_DIRECTORY_FIELD_OFFSET = 6 * sizeof(uint32_t) + sizeof(uint64_t);
constexpr uint32_t PCK_PLANNED_WRITE_BUFFER_BYTES = 16 * 1024;
constexpr uint32_t PCK_PLANNED_DIRECT_WRITE_BYTES = 4 * 1024;

} // namespace

// A preplanned, unencrypted pack writes its final byte sequence once.
// Ordinary and encrypted pack writes use the same field encoding without hashing the stream.
struct PCKPacker::PackOutput {
	FileAccess &file;
	PCKPacker &packer;

	uint64_t get_position() const {
		return packer.artifact_hash.is_valid() ? packer.planned_position : file.get_position();
	}

	bool store_hashed(const uint8_t *p_bytes, uint64_t p_size) const {
		if (!file.store_buffer(p_bytes, p_size) || packer.artifact_hash->update_bytes(p_bytes, size_t(p_size)) != OK) {
			packer.planned_write_failed = true;
			return false;
		}
		return true;
	}

	bool flush_pending() const {
		if (packer.planned_write_failed) {
			return false;
		}
		if (packer.planned_pending_bytes == 0) {
			return true;
		}
		if (!store_hashed(packer.planned_buffer.ptr(), packer.planned_pending_bytes)) {
			return false;
		}
		packer.planned_pending_bytes = 0;
		return true;
	}

	bool store(const uint8_t *p_bytes, uint64_t p_size) const {
		if (p_size == 0) {
			return true;
		}
		if (packer.artifact_hash.is_null()) {
			return file.store_buffer(p_bytes, p_size);
		}
		if (packer.planned_write_failed || p_size > SIZE_MAX || p_size > UINT64_MAX - packer.planned_position) {
			return false;
		}

		// Keep the large image spans borrowed. Coalesce only short resource
		// envelopes, alignment bytes and directory fields before writing and hashing.
		if (p_size >= PCK_PLANNED_DIRECT_WRITE_BYTES) {
			if (!flush_pending() || !store_hashed(p_bytes, p_size)) {
				return false;
			}
		} else {
			if (p_size > PCK_PLANNED_WRITE_BUFFER_BYTES - packer.planned_pending_bytes && !flush_pending()) {
				return false;
			}
			memcpy(packer.planned_buffer.ptrw() + packer.planned_pending_bytes, p_bytes, size_t(p_size));
			packer.planned_pending_bytes += uint32_t(p_size);
		}
		packer.planned_position += p_size;
		return true;
	}

	bool store_32(uint32_t p_value) const {
		uint8_t bytes[sizeof(p_value)];
		encode_uint32(p_value, bytes);
		return store(bytes, sizeof(bytes));
	}

	bool store_64(uint64_t p_value) const {
		uint8_t bytes[sizeof(p_value)];
		encode_uint64(p_value, bytes);
		return store(bytes, sizeof(bytes));
	}

	bool pad(int p_size) const {
		static constexpr uint8_t zeros[32] = {};
		for (int written = 0; written < p_size;) {
			const int chunk = MIN(int(sizeof(zeros)), p_size - written);
			if (!store(zeros, chunk)) {
				return false;
			}
			written += chunk;
		}
		return true;
	}
};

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
	_reset_artifact_digest();
	return _write_header();
}

Error PCKPacker::pck_start_preplanned(const String &p_pck_path, uint64_t p_aligned_payload_bytes, int p_alignment) {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::start_preplanned");
	ERR_FAIL_COND_V(p_alignment <= 0 || p_aligned_payload_bytes % p_alignment != 0, ERR_INVALID_PARAMETER);

	alignment = p_alignment;
	enc_dir = false;
	_reset_artifact_digest();
	const uint64_t base = PCK_HEADER_BYTES + _get_pad(alignment, PCK_HEADER_BYTES);
	ERR_FAIL_COND_V(p_aligned_payload_bytes > UINT64_MAX - base, ERR_PARAMETER_RANGE_ERROR);
	planned_directory = base + p_aligned_payload_bytes;
	RETURN_IF_ERROR(planned_buffer.resize_uninitialized(PCK_PLANNED_WRITE_BUFFER_BYTES));
	artifact_hash.instantiate();
	RETURN_IF_ERROR(artifact_hash->start(HashingContext::HASH_XXH128));

	file = FileAccess::open(p_pck_path, FileAccess::WRITE);
	ERR_FAIL_COND_V(file.is_null(), ERR_CANT_CREATE);
	return _write_header();
}

Error PCKPacker::_write_header() {
	const uint32_t version = hash_algorithm == HashingContext::HASH_MD5 ? PACK_FORMAT_VERSION_V4 : PACK_FORMAT_VERSION_V5;
	uint32_t pack_flags = PACK_REL_FILEBASE;
	if (enc_dir) {
		pack_flags |= PACK_DIR_ENCRYPTED;
	}
	const int padding = _get_pad(alignment, PCK_HEADER_BYTES);
	file_base = PCK_HEADER_BYTES + padding;
	uint8_t header[PCK_HEADER_BYTES] = {};
	uint8_t *cursor = header;
	cursor += encode_uint32(PACK_HEADER_MAGIC, cursor);
	cursor += encode_uint32(version, cursor);
	cursor += encode_uint32(GODOT_VERSION_MAJOR, cursor);
	cursor += encode_uint32(GODOT_VERSION_MINOR, cursor);
	cursor += encode_uint32(GODOT_VERSION_PATCH, cursor);
	cursor += encode_uint32(pack_flags, cursor);
	cursor += encode_uint64(file_base, cursor);
	cursor += encode_uint64(planned_directory, cursor);
	for (int i = 0; i < 16; i++) {
		// V5 uses the first word after the sparse bundle salt for its hash ID.
		cursor += encode_uint32(version == PACK_FORMAT_VERSION_V5 && i == 8 ? ContentHash::to_format_id(hash_algorithm) : 0, cursor);
	}
	const PackOutput output{ *file.ptr(), *this };
	if (!output.store(header, sizeof(header)) || !output.pad(padding)) {
		return ERR_FILE_CANT_WRITE;
	}
	files.clear();
	return OK;
}

Error PCKPacker::add_file_removal(const String &p_target_path) {
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");

	File pf;
	// Normalize the target path the same way as the packed file index.
	pf.path = p_target_path.simplify_path().trim_prefix("res://");
	pf.ofs = PackOutput{ *file.ptr(), *this }.get_position();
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

Error PCKPacker::add_file_from_spans(const String &p_target_path, Span<Span<uint8_t>> p_chunks) {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::write_segmented_entry");
	ERR_FAIL_COND_V(file.is_null(), ERR_INVALID_PARAMETER);

	File entry;
	entry.path = p_target_path.simplify_path().trim_prefix("res://");
	entry.src_path = "<spans>";
	const PackOutput output{ *file.ptr(), *this };
	entry.ofs = output.get_position();

	HashingContext hash;
	RETURN_IF_ERROR(hash.start(hash_algorithm));
	for (const Span<uint8_t> &chunk : p_chunks) {
		if (chunk.is_empty()) {
			continue;
		}
		ERR_FAIL_COND_V(chunk.size() > SIZE_MAX || chunk.size() > UINT64_MAX - entry.size, ERR_PARAMETER_RANGE_ERROR);
		RETURN_IF_ERROR(hash.update_bytes(chunk.ptr(), size_t(chunk.size())));
		if (!output.store(chunk.ptr(), chunk.size())) {
			return ERR_FILE_CANT_WRITE;
		}
		entry.size += chunk.size();
	}
	entry.digest = hash.finish();
	ERR_FAIL_COND_V(entry.digest.size() != ContentHash::get_digest_size(hash_algorithm), ERR_CANT_CREATE);
	RETURN_IF_ERROR(_align_payload());
	files.push_back(entry);
	return OK;
}

Error PCKPacker::_add_file(const String &p_target_path, const String &p_source_path, const Vector<uint8_t> &p_data, bool p_encrypt) {
	GodotProfileExecutionBytes("godot_resources", "PCKPacker::write_entry", p_data.size());
	ERR_FAIL_COND_V_MSG(file.is_null(), ERR_INVALID_PARAMETER, "File must be opened before use.");
	ERR_FAIL_COND_V(p_encrypt && artifact_hash.is_valid(), ERR_INVALID_PARAMETER);

	File pf;
	// Normalize the target path the same way as the packed file index.
	pf.path = p_target_path.simplify_path().trim_prefix("res://");
	pf.src_path = p_source_path;
	const PackOutput output{ *file.ptr(), *this };
	pf.ofs = output.get_position();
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
		ERR_FAIL_COND_V(!output.store(p_data.ptr(), p_data.size()), ERR_FILE_CANT_WRITE);
	}

	RETURN_IF_ERROR(_align_payload());
	files.push_back(pf);

	return OK;
}

Error PCKPacker::_align_payload() {
	GodotProfileExecutionZone("godot_resources", "PCKPacker::align_payload");
	const PackOutput output{ *file.ptr(), *this };
	const int padding = _get_pad(alignment, output.get_position());
	return output.pad(padding) ? OK : ERR_FILE_CANT_WRITE;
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
		RETURN_IF_ERROR(_align_payload());

		// Write directory.
		const PackOutput output{ *file.ptr(), *this };
		const uint64_t dir_offset = output.get_position();
		if (planned_directory == 0) {
			file->seek(PCK_DIRECTORY_FIELD_OFFSET);
			if (!file->store_64(dir_offset)) {
				return ERR_FILE_CANT_WRITE;
			}
			file->seek(dir_offset);
		} else if (dir_offset != planned_directory) {
			return ERR_INVALID_DATA;
		}

		if (!output.store_32(uint32_t(files.size()))) {
			return ERR_FILE_CANT_WRITE;
		}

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
		const PackOutput output{ *fhead.ptr(), *this };
		const int file_num = files.size();
		for (int i = 0; i < file_num; i++) {
			CharString utf8_string = files[i].path.utf8();
			int string_len = utf8_string.length();
			int pad = _get_pad(4, string_len);

			if (!output.store_32(uint32_t(string_len + pad)) ||
					!output.store((const uint8_t *)utf8_string.get_data(), string_len) || !output.pad(pad)) {
				return ERR_FILE_CANT_WRITE;
			}

			if (!output.store_64(files[i].ofs - file_base) || !output.store_64(files[i].size) ||
					!output.store(files[i].digest.ptr(), files[i].digest.size())) {
				return ERR_FILE_CANT_WRITE;
			}

			uint32_t flags = 0;
			if (files[i].encrypted) {
				flags |= PACK_FILE_ENCRYPTED;
			}
			if (files[i].removal) {
				flags |= PACK_FILE_REMOVAL;
			}
			if (!output.store_32(flags)) {
				return ERR_FILE_CANT_WRITE;
			}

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
		const PackOutput output{ *file.ptr(), *this };
		if (!output.flush_pending()) {
			return ERR_FILE_CANT_WRITE;
		}
		file->flush();
		const Error error = file->get_error();
		if (error == OK && artifact_hash.is_valid()) {
			artifact_size = file->get_position();
			artifact_digest = artifact_hash->finish();
		}
		artifact_hash.unref();
		planned_buffer.clear();
		file.unref();
		fhead.unref();
		if (error == OK && planned_directory != 0 && artifact_digest.size() != 16) {
			return ERR_CANT_CREATE;
		}
		return error;
	}
}

bool PCKPacker::get_last_written_member(uint64_t &r_size, Vector<uint8_t> &r_digest) const {
	if (files.is_empty() || files[files.size() - 1].removal) {
		return false;
	}
	const File &member = files[files.size() - 1];
	r_size = member.size;
	r_digest = member.digest;
	return true;
}

bool PCKPacker::get_written_digest(uint64_t &r_size, PackedByteArray &r_digest) const {
	if (artifact_digest.is_empty()) {
		return false;
	}
	r_size = artifact_size;
	r_digest = artifact_digest;
	return true;
}

void PCKPacker::_reset_artifact_digest() {
	planned_directory = 0;
	planned_buffer.clear();
	planned_position = 0;
	planned_pending_bytes = 0;
	planned_write_failed = false;
	artifact_hash.unref();
	artifact_digest.clear();
	artifact_size = 0;
}

void PCKPacker::abort() {
	file.unref();
	files.clear();
	_reset_artifact_digest();
}

PCKPacker::~PCKPacker() {
	if (file.is_valid()) {
		flush();
	}
}
