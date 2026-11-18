/**************************************************************************/
/*  file_access_encrypted.cpp                                             */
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

#include "file_access_encrypted.h"

#include "core/os/mutex.h"
#include "core/variant/variant.h"

static BinaryMutex encrypted_file_rng_mutex;
CryptoCore::RandomGenerator *FileAccessEncrypted::_fae_static_rng = nullptr;

void FileAccessEncrypted::deinitialize() {
	MutexLock lock(encrypted_file_rng_mutex);
	if (_fae_static_rng) {
		memdelete(_fae_static_rng);
		_fae_static_rng = nullptr;
	}
}

Error FileAccessEncrypted::_prepare_iv(const Vector<uint8_t> &p_iv, Vector<uint8_t> &r_iv) {
	if (!p_iv.is_empty()) {
		ERR_FAIL_COND_V(p_iv.size() != 16, ERR_INVALID_PARAMETER);
		r_iv = p_iv;
		return OK;
	}

	Error err = r_iv.resize(16);
	ERR_FAIL_COND_V(err != OK, err);

	MutexLock lock(encrypted_file_rng_mutex);
	if (unlikely(!_fae_static_rng)) {
		_fae_static_rng = memnew(CryptoCore::RandomGenerator);
		if (_fae_static_rng->init() != OK) {
			memdelete(_fae_static_rng);
			_fae_static_rng = nullptr;
			ERR_FAIL_V_MSG(FAILED, "Failed to initialize random number generator.");
		}
	}
	return _fae_static_rng->get_random_bytes(r_iv.ptrw(), 16);
}

Error FileAccessEncrypted::store_encrypted(FileAccess &p_file, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_key, uint8_t r_md5[16], bool p_with_magic, const Vector<uint8_t> &p_iv) {
	ERR_FAIL_COND_V(p_key.size() != 32, ERR_INVALID_PARAMETER);
	Vector<uint8_t> initial_iv;
	Error err = _prepare_iv(p_iv, initial_iv);
	ERR_FAIL_COND_V(err != OK, err);
	return _store_encrypted(p_file, p_data, p_key, p_with_magic, initial_iv, r_md5);
}

Error FileAccessEncrypted::_store_encrypted(FileAccess &p_file, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_key, bool p_with_magic, const Vector<uint8_t> &p_iv, uint8_t r_md5[16]) {
	const uint8_t *plaintext = p_data.ptr();
	const uint64_t length = p_data.size();
	Error err = CryptoCore::md5(plaintext, length, r_md5);
	ERR_FAIL_COND_V(err != OK, err);

	CryptoCore::AESContext ctx;
	err = ctx.set_encode_key(p_key.ptr(), 256);
	ERR_FAIL_COND_V(err != OK, err);

	if ((p_with_magic && !p_file.store_32(ENCRYPTED_HEADER_MAGIC)) ||
			!p_file.store_buffer(r_md5, 16) ||
			!p_file.store_64(length) ||
			!p_file.store_buffer(p_iv.ptr(), 16)) {
		return ERR_FILE_CANT_WRITE;
	}

	// Whole AES blocks carry CFB state across writes. Only the final partial block is zero padded.
	constexpr size_t block_size = 16;
	uint8_t chain_iv[block_size];
	memcpy(chain_iv, p_iv.ptr(), block_size);
	uint8_t encrypted[32768];
	static_assert(sizeof(encrypted) % block_size == 0);
	const uint64_t aligned_length = length - length % block_size;
	uint64_t offset = 0;
	while (offset < aligned_length) {
		const size_t size = MIN(uint64_t(sizeof(encrypted)), aligned_length - offset);
		err = ctx.encrypt_cfb(size, chain_iv, plaintext + offset, encrypted);
		ERR_FAIL_COND_V(err != OK, err);
		if (!p_file.store_buffer(encrypted, size)) {
			return ERR_FILE_CANT_WRITE;
		}
		offset += size;
	}

	if (offset < length) {
		uint8_t tail[block_size] = {};
		memcpy(tail, plaintext + offset, length - offset);
		err = ctx.encrypt_cfb(block_size, chain_iv, tail, encrypted);
		ERR_FAIL_COND_V(err != OK, err);
		if (!p_file.store_buffer(encrypted, block_size)) {
			return ERR_FILE_CANT_WRITE;
		}
	}
	return OK;
}

Error FileAccessEncrypted::open_and_parse(Ref<FileAccess> p_base, const Vector<uint8_t> &p_key, Mode p_mode, bool p_with_magic, const Vector<uint8_t> &p_iv) {
	ERR_FAIL_COND_V_MSG(file.is_valid(), ERR_ALREADY_IN_USE, vformat("Can't open file while another file from path '%s' is open.", file->get_path_absolute()));
	ERR_FAIL_COND_V(p_key.size() != 32, ERR_INVALID_PARAMETER);

	pos = 0;
	eofed = false;
	use_magic = p_with_magic;

	if (p_mode == MODE_WRITE_AES256) {
		Error err = _prepare_iv(p_iv, iv);
		ERR_FAIL_COND_V(err != OK, err);
		data.clear();
		writing = true;
		file = p_base;
		key = p_key;

	} else if (p_mode == MODE_READ) {
		writing = false;
		key = p_key;

		if (use_magic) {
			uint32_t magic = p_base->get_32();
			ERR_FAIL_COND_V(magic != ENCRYPTED_HEADER_MAGIC, ERR_FILE_UNRECOGNIZED);
		}

		unsigned char md5d[16];
		ERR_FAIL_COND_V(p_base->get_buffer(md5d, sizeof(md5d)) != sizeof(md5d), ERR_FILE_CORRUPT);
		const uint64_t length = p_base->get_64();

		Error err = iv.resize(16);
		ERR_FAIL_COND_V(err != OK, err);
		ERR_FAIL_COND_V(p_base->get_buffer(iv.ptrw(), 16) != 16, ERR_FILE_CORRUPT);

		const uint64_t base = p_base->get_position();
		const uint64_t file_length = p_base->get_length();
		ERR_FAIL_COND_V(base > file_length || length > uint64_t(INT64_MAX) - 15, ERR_FILE_CORRUPT);
		const uint64_t padded_length = (length + 15) & ~uint64_t(15);
		ERR_FAIL_COND_V(padded_length > file_length - base, ERR_FILE_CORRUPT);
		err = data.resize(padded_length);
		ERR_FAIL_COND_V(err != OK, err);

		CryptoCore::MD5Context md5;
		err = md5.start();
		ERR_FAIL_COND_V(err != OK, err);

		if (padded_length != 0) {
			CryptoCore::AESContext ctx;
			err = ctx.set_encode_key(key.ptr(), 256); // CFB uses the encryption key schedule in both directions.
			ERR_FAIL_COND_V(err != OK, err);

			// Read, decrypt, and hash each block while it is still in cache.
			constexpr size_t chunk_size = 32768;
			static_assert(chunk_size % 16 == 0);
			uint8_t *output = data.ptrw();
			uint8_t *chain_iv = iv.ptrw();
			for (uint64_t offset = 0; offset < padded_length;) {
				const size_t size = MIN(uint64_t(chunk_size), padded_length - offset);
				ERR_FAIL_COND_V(p_base->get_buffer(output + offset, size) != size, ERR_FILE_CORRUPT);
				err = ctx.decrypt_cfb(size, chain_iv, output + offset, output + offset);
				ERR_FAIL_COND_V(err != OK, err);
				err = md5.update(output + offset, MIN(uint64_t(size), length - offset));
				ERR_FAIL_COND_V(err != OK, err);
				offset += size;
			}
		}

		unsigned char hash[16];
		err = md5.finish(hash);
		ERR_FAIL_COND_V(err != OK, err);

		uint8_t digest_difference = 0;
		for (size_t i = 0; i < sizeof(hash); i++) {
			digest_difference |= hash[i] ^ md5d[i];
		}
		ERR_FAIL_COND_V_MSG(digest_difference != 0, ERR_FILE_CORRUPT, "The MD5 sum of the decrypted file does not match the expected value. It could be that the file is corrupt, or that the provided decryption key is invalid.");

		err = data.resize(length);
		ERR_FAIL_COND_V(err != OK, err);
		file = p_base;
	}

	return OK;
}

Error FileAccessEncrypted::open_and_parse_password(Ref<FileAccess> p_base, const String &p_key, Mode p_mode) {
	String cs = p_key.md5_text();
	ERR_FAIL_COND_V(cs.length() != 32, ERR_INVALID_PARAMETER);
	Vector<uint8_t> key_md5;
	key_md5.resize(32);
	for (int i = 0; i < 32; i++) {
		key_md5.write[i] = cs[i];
	}

	return open_and_parse(p_base, key_md5, p_mode);
}

Error FileAccessEncrypted::open_internal(const String &p_path, int p_mode_flags) {
	return OK;
}

void FileAccessEncrypted::_close() {
	if (file.is_null()) {
		return;
	}

	Error err = OK;
	if (writing) {
		uint8_t hash[16];
		err = _store_encrypted(*file.ptr(), data, key, use_magic, iv, hash);
		data.clear();
	}

	file.unref();
	ERR_FAIL_COND_MSG(err != OK, "Failed to write encrypted file.");
}

bool FileAccessEncrypted::is_open() const {
	return file.is_valid();
}

String FileAccessEncrypted::get_path() const {
	if (file.is_valid()) {
		return file->get_path();
	} else {
		return "";
	}
}

String FileAccessEncrypted::get_path_absolute() const {
	if (file.is_valid()) {
		return file->get_path_absolute();
	} else {
		return "";
	}
}

void FileAccessEncrypted::seek(uint64_t p_position) {
	if (p_position > get_length()) {
		p_position = get_length();
	}

	pos = p_position;
	eofed = false;
}

void FileAccessEncrypted::seek_end(int64_t p_position) {
	seek(get_length() + p_position);
}

uint64_t FileAccessEncrypted::get_position() const {
	return pos;
}

uint64_t FileAccessEncrypted::get_length() const {
	return data.size();
}

bool FileAccessEncrypted::eof_reached() const {
	return eofed;
}

uint64_t FileAccessEncrypted::get_buffer(uint8_t *p_dst, uint64_t p_length) const {
	ERR_FAIL_COND_V_MSG(writing, -1, "File has not been opened in read mode.");

	if (!p_length) {
		return 0;
	}

	ERR_FAIL_NULL_V(p_dst, -1);

	uint64_t to_copy = MIN(p_length, get_length() - pos);

	if (to_copy != 0) {
		memcpy(p_dst, data.ptr() + pos, to_copy);
	}
	pos += to_copy;

	if (to_copy < p_length) {
		eofed = true;
	}

	return to_copy;
}

Error FileAccessEncrypted::get_error() const {
	return eofed ? ERR_FILE_EOF : OK;
}

bool FileAccessEncrypted::store_buffer(const uint8_t *p_src, uint64_t p_length) {
	ERR_FAIL_COND_V_MSG(!writing, false, "File has not been opened in write mode.");

	if (!p_length) {
		return true;
	}

	ERR_FAIL_NULL_V(p_src, false);

	if (pos + p_length >= get_length()) {
		ERR_FAIL_COND_V(data.resize(pos + p_length) != OK, false);
	}

	memcpy(data.ptrw() + pos, p_src, p_length);
	pos += p_length;

	return true;
}

void FileAccessEncrypted::flush() {
	ERR_FAIL_COND_MSG(!writing, "File has not been opened in write mode.");

	// encrypted files keep data in memory till close()
}

bool FileAccessEncrypted::file_exists(const String &p_name) {
	Ref<FileAccess> fa = FileAccess::open(p_name, FileAccess::READ);
	if (fa.is_null()) {
		return false;
	}
	return true;
}

uint64_t FileAccessEncrypted::_get_modified_time(const String &p_file) {
	if (file.is_valid()) {
		return file->get_modified_time(p_file);
	} else {
		return 0;
	}
}

uint64_t FileAccessEncrypted::_get_access_time(const String &p_file) {
	if (file.is_valid()) {
		return file->get_access_time(p_file);
	} else {
		return 0;
	}
}

int64_t FileAccessEncrypted::_get_size(const String &p_file) {
	if (file.is_valid()) {
		return file->get_size(p_file);
	} else {
		return -1;
	}
}

BitField<FileAccess::UnixPermissionFlags> FileAccessEncrypted::_get_unix_permissions(const String &p_file) {
	if (file.is_valid()) {
		return file->_get_unix_permissions(p_file);
	}
	return 0;
}

Error FileAccessEncrypted::_set_unix_permissions(const String &p_file, BitField<FileAccess::UnixPermissionFlags> p_permissions) {
	if (file.is_valid()) {
		return file->_set_unix_permissions(p_file, p_permissions);
	}
	return FAILED;
}

bool FileAccessEncrypted::_get_hidden_attribute(const String &p_file) {
	if (file.is_valid()) {
		return file->_get_hidden_attribute(p_file);
	}
	return false;
}

Error FileAccessEncrypted::_set_hidden_attribute(const String &p_file, bool p_hidden) {
	if (file.is_valid()) {
		return file->_set_hidden_attribute(p_file, p_hidden);
	}
	return FAILED;
}

bool FileAccessEncrypted::_get_read_only_attribute(const String &p_file) {
	if (file.is_valid()) {
		return file->_get_read_only_attribute(p_file);
	}
	return false;
}

Error FileAccessEncrypted::_set_read_only_attribute(const String &p_file, bool p_ro) {
	if (file.is_valid()) {
		return file->_set_read_only_attribute(p_file, p_ro);
	}
	return FAILED;
}

void FileAccessEncrypted::close() {
	_close();
}

FileAccessEncrypted::~FileAccessEncrypted() {
	_close();
}
