/**************************************************************************/
/*  samp_texture_pack.cpp                                                */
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

#include "samp_profiler.h"

#include "core/config/engine.h"
#include "core/io/content_hash.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/missing_resource.h"
#include "core/io/pck_packer.h"
#include "core/io/resource_format_binary.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/variant/array.h"

namespace {

constexpr int64_t MAX_BATCH_BYTES = 128 * 1024 * 1024;
constexpr int64_t MAX_MEMBER_BYTES = 64 * 1024 * 1024;
constexpr int MAX_MEMBER_COUNT = 65536;
constexpr int DIGEST_BYTES = 16;
constexpr uint64_t PACK_ALIGNMENT = 32;

struct TexturePackMember {
	String path;
	PackedByteArray input_bytes;
	int64_t offset = 0;
	int64_t length = 0;
	int64_t maximum_bytes = 0;
	int width = 0;
	int height = 0;
	Image::Format format = Image::FORMAT_MAX;
	bool mipmaps = false;
	String name;
	Dictionary metadata;
	PackedByteArray resource_bytes;
	uint64_t prefix_size = 0;
	uint64_t output_size = 0;
	bool borrows_pixels = false;

	Span<uint8_t> payload(const PackedByteArray *p_slab) const {
		return { p_slab ? p_slab->ptr() + offset : input_bytes.ptr(), uint64_t(length) };
	}
};

Dictionary pack_result(Error p_error, int64_t p_member_index = -1) {
	Dictionary result;
	result["error"] = p_error;
	result["member_index"] = p_member_index;
	return result;
}

bool is_resource_member_path(const String &p_path) {
	if (!p_path.begins_with("res://") || !p_path.ends_with(".res") || p_path.length() > 1024) {
		return false;
	}
	const String relative = p_path.substr(6);
	for (const String &segment : relative.split("/")) {
		if (segment.is_empty() || segment == "." || segment == "..") {
			return false;
		}
		for (int index = 0; index < segment.length(); ++index) {
			const char32_t ch = segment[index];
			if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')) {
				return false;
			}
		}
	}
	return true;
}

Ref<MissingResource> texture_dictionary_external_resource(const String &p_path, const String &p_class) {
	Ref<MissingResource> resource;
	resource.instantiate();
	resource->set_original_class(p_class);
	resource->set_path_cache(p_path);
	return resource;
}

Error read_pack_member(const Variant &p_descriptor, const PackedByteArray *p_slab, TexturePackMember &r_member) {
	if (p_descriptor.get_type() != Variant::DICTIONARY) {
		return ERR_INVALID_PARAMETER;
	}
	const Dictionary descriptor = p_descriptor;
	const Variant path = descriptor.get("path", Variant());
	if (path.get_type() != Variant::STRING || !is_resource_member_path(String(path))) {
		return ERR_INVALID_PARAMETER;
	}
	r_member.path = path;

	if (p_slab) {
		const Variant offset = descriptor.get("offset", Variant());
		const Variant length = descriptor.get("length", Variant());
		if (offset.get_type() != Variant::INT || length.get_type() != Variant::INT) {
			return ERR_INVALID_PARAMETER;
		}
		r_member.offset = offset;
		r_member.length = length;
		if (r_member.offset < 0 || r_member.offset > p_slab->size() ||
				r_member.length > p_slab->size() - r_member.offset) {
			return ERR_INVALID_PARAMETER;
		}
	} else {
		const Variant bytes = descriptor.get("bytes", Variant());
		if (bytes.get_type() != Variant::PACKED_BYTE_ARRAY) {
			return ERR_INVALID_PARAMETER;
		}
		// Take a reference to the member's existing Godot buffer. There is no
		// source-slab allocation and the buffer remains owned through the write.
		r_member.input_bytes = bytes;
		r_member.length = r_member.input_bytes.size();
	}
	if (r_member.length <= 0 || r_member.length > MAX_MEMBER_BYTES) {
		return ERR_INVALID_PARAMETER;
	}
	const Variant format = descriptor.get("format", Variant());
	if (format.get_type() == Variant::NIL) {
		return OK;
	}

	const Variant width = descriptor.get("width", Variant());
	const Variant height = descriptor.get("height", Variant());
	const Variant mipmaps = descriptor.get("mipmaps", Variant());
	const Variant name = descriptor.get("name", Variant());
	const Variant metadata = descriptor.get("metadata", Variant());
	const Variant maximum_bytes = descriptor.get("maximum_bytes", Variant());
	if (format.get_type() != Variant::INT || width.get_type() != Variant::INT || height.get_type() != Variant::INT ||
			mipmaps.get_type() != Variant::BOOL || name.get_type() != Variant::STRING ||
			metadata.get_type() != Variant::DICTIONARY || maximum_bytes.get_type() != Variant::INT) {
		return ERR_INVALID_PARAMETER;
	}

	const int64_t image_format = format;
	const int64_t image_width = width;
	const int64_t image_height = height;
	r_member.maximum_bytes = maximum_bytes;
	if ((image_format != Image::FORMAT_RGBA8 && image_format != Image::FORMAT_DXT1 &&
				image_format != Image::FORMAT_DXT3 && image_format != Image::FORMAT_DXT5) ||
			image_width <= 0 || image_width > Image::MAX_WIDTH || image_height <= 0 || image_height > Image::MAX_HEIGHT ||
			image_width * image_height > Image::MAX_PIXELS ||
			r_member.maximum_bytes <= 0 || r_member.maximum_bytes > MAX_MEMBER_BYTES) {
		return ERR_INVALID_PARAMETER;
	}
	r_member.width = int(image_width);
	r_member.height = int(image_height);
	r_member.format = Image::Format(image_format);
	r_member.mipmaps = mipmaps;
	r_member.name = name;
	r_member.metadata = metadata;
	if (r_member.length != Image::get_image_data_size(r_member.width, r_member.height, r_member.format, r_member.mipmaps)) {
		return ERR_INVALID_PARAMETER;
	}
	return OK;
}

} // namespace

Dictionary SampProfiler::serialize_binary_texture_dictionary(const String &p_path, const PackedStringArray &p_names,
		const PackedStringArray &p_masks, const PackedInt32Array &p_texture_rows, const PackedInt32Array &p_mip_rows,
		const PackedStringArray &p_member_paths, int64_t p_maximum_bytes) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::serialize_texture_dictionary");
	if (Engine::get_singleton()->is_editor_hint()) {
		return Dictionary{ { "error", ERR_UNAVAILABLE } };
	}

	constexpr int TEXTURE_FIELDS = 11;
	constexpr int MIP_COUNT_FIELD = 10;
	constexpr int MIP_FIELDS = 4;
	const int64_t texture_count = p_names.size();
	if (!is_resource_member_path(p_path) || p_path.get_file() != "dictionary.res" || p_maximum_bytes <= 0 ||
			texture_count >= MAX_MEMBER_COUNT || p_masks.size() != texture_count || p_member_paths.size() != texture_count ||
			p_texture_rows.size() != texture_count * TEXTURE_FIELDS || p_mip_rows.size() % MIP_FIELDS != 0) {
		return Dictionary{ { "error", ERR_INVALID_PARAMETER } };
	}
	const int64_t maximum_bytes = MIN(p_maximum_bytes, MAX_MEMBER_BYTES);
	const int64_t row_bytes = (p_texture_rows.size() + int64_t(p_mip_rows.size())) * int64_t(sizeof(int32_t));
	if (row_bytes > maximum_bytes) {
		return Dictionary{ { "error", ERR_PARAMETER_RANGE_ERROR } };
	}

	const String texture_directory = p_path.get_base_dir().path_join("textures");
	int64_t mip_count = 0;
	for (int64_t index = 0; index < texture_count; ++index) {
		const int count = p_texture_rows[index * TEXTURE_FIELDS + MIP_COUNT_FIELD];
		const String &member = p_member_paths[index];
		if (count < 0 || member.length() > 1024 || member != texture_directory.path_join(itos(index) + ".res")) {
			return Dictionary{ { "error", ERR_INVALID_DATA } };
		}
		mip_count += count;
	}
	if (p_mip_rows.size() / MIP_FIELDS != mip_count) {
		return Dictionary{ { "error", ERR_INVALID_DATA } };
	}

	// Binary resources store array entries as external indices. At load time the
	// C# script is attached first and Godot restores its exported Array<Texture2D>.
	Array textures;
	const int texture_array_size = int(texture_count);
	const Error allocation = textures.resize(texture_array_size);
	if (allocation != OK) {
		return Dictionary{ { "error", allocation } };
	}
	for (int index = 0; index < texture_array_size; ++index) {
		textures[index] = texture_dictionary_external_resource(p_member_paths[index], "ImageTexture");
	}
	Ref<MissingResource> dictionary;
	dictionary.instantiate();
	dictionary->set_original_class("Resource");
	dictionary->set_recording_properties(true);
	dictionary->set(SNAME("TextureNames"), p_names);
	dictionary->set(SNAME("MaskNames"), p_masks);
	dictionary->set(SNAME("TextureRows"), p_texture_rows);
	dictionary->set(SNAME("MipRows"), p_mip_rows);
	dictionary->set(SNAME("Textures"), textures);

	const Ref<MissingResource> script = texture_dictionary_external_resource(
			"res://src/Samp.Godot/Caching/CachedTextureDictionaryResource.cs", "CSharpScript");
	ResourceFormatSaverBinaryInstance saver;
	saver.set_detached_script(dictionary, script, "CachedTextureDictionaryResource");
	Dictionary encoded = saver.save_view_to_buffer(p_path, dictionary, maximum_bytes);
	// These links were never registered. Clear their private path caches so their
	// destruction does not require a lookup under ResourceCache's global lock.
	script->set_path_cache(String());
	for (const Variant &entry : textures) {
		const Ref<MissingResource> texture = entry;
		texture->set_path_cache(String());
	}
	return encoded;
}

Dictionary SampProfiler::write_binary_texture_pack(const String &p_staging_path, const PackedByteArray &p_payload, const Array &p_members, bool p_use_xxh128) const {
	GodotProfileExecutionBytes("godot_resources", "BinaryResource::write_texture_pack", p_payload.size());
	return _write_binary_texture_pack(p_staging_path, p_members, p_use_xxh128, &p_payload);
}

Dictionary SampProfiler::write_binary_texture_pack_members(const String &p_staging_path, const Array &p_members, bool p_use_xxh128) const {
	GodotProfileExecutionZone("godot_resources", "BinaryResource::write_texture_pack_members");
	return _write_binary_texture_pack(p_staging_path, p_members, p_use_xxh128, nullptr);
}

Dictionary SampProfiler::inspect_binary_pack_payload(const PackedByteArray &p_bytes) const {
	GodotProfileExecutionBytes("godot_resources", "PCKPacker::inspect_payload", p_bytes.size());
	ContentHash::Result hash;
	if (ContentHash::hash_buffer(p_bytes, HashingContext::HASH_XXH128, hash) != OK) {
		return {};
	}
	return Dictionary{ { "size", int64_t(p_bytes.size()) }, { "xxh128", ContentHash::hex(hash.digest) }, { "bytes", p_bytes } };
}

Dictionary SampProfiler::_write_binary_texture_pack(const String &p_staging_path, const Array &p_members, bool p_use_xxh128,
		const PackedByteArray *p_slab) const {
	if (Engine::get_singleton()->is_editor_hint()) {
		return pack_result(ERR_UNAVAILABLE);
	}
	const String output = p_staging_path.replace_char('\\', '/').simplify_path();
	if (output.is_empty() || !output.is_absolute_path() || output.contains("://") ||
			p_members.is_empty() || p_members.size() > MAX_MEMBER_COUNT || (p_slab && p_slab->size() > MAX_BATCH_BYTES)) {
		return pack_result(ERR_INVALID_PARAMETER);
	}
	if (FileAccess::exists(output)) {
		return pack_result(ERR_ALREADY_EXISTS);
	}

	LocalVector<TexturePackMember> members;
	members.resize(p_members.size());
	HashSet<String> paths;
	int64_t remaining_bytes = MAX_BATCH_BYTES;
	for (int index = 0; index < p_members.size(); ++index) {
		TexturePackMember &member = members[index];
		const Error error = read_pack_member(p_members[index], p_slab, member);
		if (error != OK) {
			return pack_result(error, index);
		}
		if (paths.has(member.path)) {
			return pack_result(ERR_DUPLICATE_SYMBOL, index);
		}
		paths.insert(member.path);
		const int64_t budget = MAX(member.maximum_bytes, member.length);
		if (budget > remaining_bytes) {
			return pack_result(ERR_PARAMETER_RANGE_ERROR, index);
		}
		remaining_bytes -= budget;
	}

	PackedInt64Array sizes;
	PackedByteArray digests;
	if (sizes.resize(members.size()) != OK || digests.resize(members.size() * DIGEST_BYTES) != OK) {
		return pack_result(ERR_OUT_OF_MEMORY);
	}

	// Only save the small resource envelopes up front. Their exact lengths give
	// the final directory offset before the first byte of the pack is written.
	uint64_t aligned_payload_bytes = 0;
	int64_t borrowed_pixel_bytes = 0;
	for (uint32_t index = 0; index < members.size(); ++index) {
		TexturePackMember &member = members[index];
		const Span<uint8_t> payload = member.payload(p_slab);
		if (member.format == Image::FORMAT_MAX) {
			member.output_size = payload.size();
		} else {
			Error error = _encode_texture_pack_leaf(payload, member.width, member.height, member.mipmaps, member.format,
					member.name, member.metadata, member.maximum_bytes, member.resource_bytes, member.prefix_size);
			if (error == OK) {
				member.borrows_pixels = true;
				member.output_size = member.resource_bytes.size() + payload.size();
				borrowed_pixel_bytes += member.length;
			} else if (error == ERR_INVALID_DATA) {
				// The regular owning encoder remains available if the save view's field layout changes.
				PackedByteArray pixels = member.input_bytes;
				if (p_slab) {
					error = pixels.resize_uninitialized(member.length);
					if (error != OK) {
						return pack_result(error, index);
					}
					memcpy(pixels.ptrw(), payload.ptr(), payload.size());
				}
				const Dictionary encoded = serialize_binary_texture_leaf(pixels, member.width, member.height,
						member.mipmaps, member.format, member.name, member.metadata, member.maximum_bytes);
				error = Error(int64_t(encoded["error"]));
				if (error != OK) {
					return pack_result(error, index);
				}
				member.resource_bytes = encoded["bytes"];
				member.output_size = member.resource_bytes.size();
			} else {
				return pack_result(error, index);
			}
		}
		if (member.output_size == 0) {
			return pack_result(ERR_INVALID_DATA, index);
		}
		aligned_payload_bytes += (member.output_size + PACK_ALIGNMENT - 1) & ~(PACK_ALIGNMENT - 1);
	}

	PCKPacker packer;
	packer.set_hash_algorithm(p_use_xxh128 ? HashingContext::HASH_XXH128 : HashingContext::HASH_MD5);
	Error error = packer.pck_start_preplanned(output, aligned_payload_bytes, PACK_ALIGNMENT);
	if (error != OK) {
		packer.abort();
		return pack_result(error);
	}

	for (uint32_t index = 0; index < members.size(); ++index) {
		const TexturePackMember &member = members[index];
		const Span<uint8_t> payload = member.payload(p_slab);
		if (member.format == Image::FORMAT_MAX) {
			const Span<uint8_t> chunks[] = { payload };
			error = packer.add_file_from_spans(member.path, chunks);
		} else if (member.borrows_pixels) {
			const uint8_t *bytes = member.resource_bytes.ptr();
			const Span<uint8_t> chunks[] = {
				{ bytes, member.prefix_size },
				payload,
				{ bytes + member.prefix_size, uint64_t(member.resource_bytes.size()) - member.prefix_size },
			};
			error = packer.add_file_from_spans(member.path, chunks);
		} else {
			error = packer.add_file_from_buffer(member.path, member.resource_bytes);
		}
		if (error != OK) {
			packer.abort();
			return pack_result(error, index);
		}

		PackedByteArray digest;
		uint64_t size = 0;
		if (!packer.get_last_written_member(size, digest) || size != member.output_size || digest.size() != DIGEST_BYTES) {
			packer.abort();
			return pack_result(ERR_INVALID_DATA, index);
		}
		sizes.write[index] = int64_t(size);
		memcpy(digests.ptrw() + index * DIGEST_BYTES, digest.ptr(), DIGEST_BYTES);
	}

	error = packer.flush();
	if (error != OK) {
		packer.abort();
		return pack_result(error);
	}
	uint64_t artifact_size = 0;
	PackedByteArray artifact_digest;
	if (!packer.get_written_digest(artifact_size, artifact_digest)) {
		return pack_result(ERR_INVALID_DATA);
	}
	Dictionary result = pack_result(OK);
	result["member_sizes"] = sizes;
	result["member_digests"] = digests;
	result["borrowed_pixel_bytes"] = borrowed_pixel_bytes;
	result["pack_size"] = int64_t(artifact_size);
	result["pack_digest"] = artifact_digest;
	return result;
}
