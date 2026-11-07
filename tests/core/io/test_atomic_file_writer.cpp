/**************************************************************************/
/*  test_atomic_file_writer.cpp                                           */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_atomic_file_writer)

#include "core/io/atomic_file_writer.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/thread.h"

#ifdef WINDOWS_ENABLED
#include <windows.h>
#endif

namespace TestAtomicFileWriter {

TEST_CASE("[AtomicFileWriter] Creates and replaces complete binary and empty files") {
	Error error = OK;
	Ref<DirAccess> directory = DirAccess::create_temp("atomic-file-writer", false, &error);
	REQUIRE(error == OK);
	REQUIRE(directory.is_valid());
	const String path = directory->get_current_dir().path_join("cache.hash");
	const PackedByteArray original = String("old manifest").to_utf8_buffer();
	REQUIRE(AtomicFileWriter::write(path, original) == OK);
	CHECK(FileAccess::get_file_as_bytes(path) == original);

	PackedByteArray replacement;
	replacement.resize(131073);
	for (int i = 0; i < replacement.size(); i++) {
		replacement.write[i] = uint8_t(i % 251);
	}
	REQUIRE(AtomicFileWriter::write(path, replacement) == OK);
	CHECK(FileAccess::get_file_as_bytes(path) == replacement);
	CHECK(directory->get_files().size() == 1);

	REQUIRE(AtomicFileWriter::write(path, PackedByteArray()) == OK);
	CHECK(FileAccess::get_size(path) == 0);
	CHECK(directory->get_files().size() == 1);
}

TEST_CASE("[AtomicFileWriter] Failed publication preserves existing files and removes its staging file") {
	Error error = OK;
	Ref<DirAccess> directory = DirAccess::create_temp("atomic-file-failure", false, &error);
	REQUIRE(error == OK);
	REQUIRE(directory.is_valid());
	const String path = directory->get_current_dir().path_join("manifest.hash");
	const PackedByteArray original = String("known good manifest").to_utf8_buffer();
	REQUIRE(AtomicFileWriter::write(path, original) == OK);
	CHECK(DirAccess::rename_atomic_absolute(directory->get_current_dir().path_join("missing"), path) != OK);
	CHECK(FileAccess::get_file_as_bytes(path) == original);

	REQUIRE(directory->make_dir("occupied") == OK);
	const String occupied = directory->get_current_dir().path_join("occupied");
	const String marker = occupied.path_join("keep");
	REQUIRE(AtomicFileWriter::write(marker, original) == OK);
	CHECK(AtomicFileWriter::write(occupied, String("replacement").to_utf8_buffer()) != OK);
	CHECK(DirAccess::dir_exists_absolute(occupied));
	CHECK(FileAccess::get_file_as_bytes(marker) == original);
	CHECK(FileAccess::get_file_as_bytes(path) == original);
	CHECK(directory->get_files().size() == 1);
}

#ifdef WINDOWS_ENABLED
TEST_CASE("[AtomicFileWriter] A persistent Windows file lock preserves the previous publication") {
	Error error = OK;
	Ref<DirAccess> directory = DirAccess::create_temp("atomic-file-locked", false, &error);
	REQUIRE(error == OK);
	REQUIRE(directory.is_valid());
	const String path = directory->get_current_dir().path_join("manifest.hash");
	const PackedByteArray original = String("known good manifest").to_utf8_buffer();
	const PackedByteArray replacement = String("updated manifest").to_utf8_buffer();
	REQUIRE(AtomicFileWriter::write(path, original) == OK);
	// Withhold delete sharing, as a scanner or another application can do.
	HANDLE locked_file = CreateFileW((LPCWSTR)path.utf16().get_data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	REQUIRE(locked_file != INVALID_HANDLE_VALUE);
	const Error publication_error = AtomicFileWriter::write(path, replacement);
	const PackedByteArray preserved = FileAccess::get_file_as_bytes(path);
	const bool closed = CloseHandle(locked_file) != 0;
	CHECK(closed);
	CHECK(publication_error != OK);
	CHECK(preserved == original);
	CHECK(directory->get_files().size() == 1);
	REQUIRE(AtomicFileWriter::write(path, replacement) == OK);
	CHECK(FileAccess::get_file_as_bytes(path) == replacement);
}
#endif

#ifdef THREADS_ENABLED
struct WriterData {
	String path;
	PackedByteArray bytes;
	Error error = OK;
};

static void write_repeatedly(void *p_userdata) {
	WriterData *data = static_cast<WriterData *>(p_userdata);
	for (int i = 0; i < 32; i++) {
		data->error = AtomicFileWriter::write(data->path, data->bytes);
		if (data->error != OK) {
			return;
		}
	}
}

TEST_CASE("[AtomicFileWriter] Concurrent publications use independent staging files") {
	Error error = OK;
	Ref<DirAccess> directory = DirAccess::create_temp("atomic-file-concurrent", false, &error);
	REQUIRE(error == OK);
	REQUIRE(directory.is_valid());
	WriterData first;
	first.path = directory->get_current_dir().path_join("shared.cache");
	first.bytes.resize(65537);
	first.bytes.fill(0x57);
	WriterData second;
	second.path = first.path;
	second.bytes.resize(32769);
	second.bytes.fill(0xa9);
	Thread first_thread;
	Thread second_thread;
	first_thread.start(write_repeatedly, &first);
	second_thread.start(write_repeatedly, &second);
	first_thread.wait_to_finish();
	second_thread.wait_to_finish();
	REQUIRE(first.error == OK);
	REQUIRE(second.error == OK);
	const PackedByteArray published = FileAccess::get_file_as_bytes(first.path);
	CHECK((published == first.bytes || published == second.bytes));
	CHECK(directory->get_files().size() == 1);
}
#endif

} // namespace TestAtomicFileWriter
