/**************************************************************************/
/*  atomic_file_writer.cpp                                                */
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

#include "atomic_file_writer.h"

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"
#include "core/templates/safe_refcount.h"

namespace {

struct StagedFileCleanup {
	String path;

	~StagedFileCleanup() {
		if (!path.is_empty() && FileAccess::exists(path)) {
			DirAccess::remove_absolute(path);
		}
	}
};

// FileAccess's void flush/close interfaces do not report all buffered write errors.
// Verify the staged file before publishing it, without allocating another copy of its contents.
Error verify_staged_file(const String &p_path, const Vector<uint8_t> &p_data) {
	Error error = OK;
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ, &error);
	if (file.is_null()) {
		return error;
	}
	if (file->get_length() != uint64_t(p_data.size())) {
		return ERR_FILE_CANT_WRITE;
	}
	uint8_t buffer[32768];
	uint64_t offset = 0;
	while (offset < uint64_t(p_data.size())) {
		const uint64_t length = MIN(uint64_t(sizeof(buffer)), uint64_t(p_data.size()) - offset);
		const uint64_t read = file->get_buffer(buffer, length);
		if (read != length || memcmp(buffer, p_data.ptr() + offset, length) != 0) {
			return ERR_FILE_CANT_WRITE;
		}
		if (file->get_error() != OK) {
			return file->get_error();
		}
		offset += read;
	}
	return OK;
}

} // namespace

Error AtomicFileWriter::write(const String &p_path, const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND_V(p_path.is_empty() || p_path.get_file().is_empty(), ERR_INVALID_PARAMETER);
	Ref<DirAccess> directory = DirAccess::create_for_path(p_path);
	if (directory.is_null()) {
		return ERR_UNAVAILABLE;
	}

	static SafeNumeric<uint64_t> sequence;
	String staged_path;
	for (int attempt = 0; attempt < 64; attempt++) {
		staged_path = p_path + ".tmp-" + itos(OS::get_singleton()->get_process_id()) + "-" + uitos(sequence.increment());
		if (!directory->file_exists(staged_path) && !directory->dir_exists(staged_path)) {
			break;
		}
		staged_path = String();
	}
	if (staged_path.is_empty()) {
		return ERR_CANT_CREATE;
	}

	Error error = OK;
	Ref<FileAccess> file = FileAccess::open(staged_path, FileAccess::WRITE, &error);
	if (file.is_null()) {
		return error;
	}
	StagedFileCleanup cleanup;
	cleanup.path = staged_path;
	if (!file->store_buffer(p_data)) {
		file->close();
		return ERR_FILE_CANT_WRITE;
	}
	file->flush();
	error = file->get_error();
	file->close();
	file.unref();
	if (error != OK) {
		return error;
	}
	error = verify_staged_file(staged_path, p_data);
	if (error != OK) {
		return error;
	}

	error = DirAccess::rename_atomic_absolute(staged_path, p_path);
	if (error == OK) {
		cleanup.path = String();
	}
	return error;
}
