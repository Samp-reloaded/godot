extends SceneTree

var failures: Array[String] = []


func check(condition: bool, message: String) -> void:
	if not condition:
		failures.append(message)
		push_error(message)


func normalized_pixels(image: Image) -> PackedByteArray:
	var normalized := image.duplicate() as Image
	if normalized.is_compressed():
		check(normalized.decompress() == OK, "Cannot decompress imported image")
	normalized.clear_mipmaps()
	normalized.convert(Image.FORMAT_RGBA8)
	var pixels := normalized.get_data()
	# Alpha-border processing may change invisible RGB without changing pixels.
	for offset in range(0, pixels.size(), 4):
		if pixels[offset + 3] == 0:
			pixels[offset] = 0
			pixels[offset + 1] = 0
			pixels[offset + 2] = 0
	return pixels


func sha256(bytes: PackedByteArray) -> String:
	var context := HashingContext.new()
	check(context.start(HashingContext.HASH_SHA256) == OK, "Cannot start pixel hash")
	check(context.update(bytes) == OK, "Cannot hash image pixels")
	return context.finish().hex_encode()


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() < 2:
		push_error("Expected report path and resource names")
		quit(1)
		return
	var resources := []
	for index in range(1, arguments.size()):
		var name := arguments[index]
		var source := "res://" + name
		var metadata := ConfigFile.new()
		check(metadata.load(source + ".import") == OK, "Cannot read resource metadata: " + name)
		var uid: String = metadata.get_value("remap", "uid", "")
		check(not uid.is_empty(), "Imported resource has no UID: " + name)
		check(ResourceLoader.get_resource_uid(source) == ResourceUID.text_to_id(uid), "Resource UID no longer resolves: " + name)
		var remaps: Array[String] = []
		for key in metadata.get_section_keys("remap"):
			if key == "path" or key.begins_with("path."):
				var destination: String = metadata.get_value("remap", key, "")
				check(FileAccess.file_exists(destination), "Missing remapped resource: " + destination)
				remaps.append(destination)
		remaps.sort()
		check(not remaps.is_empty(), "Imported resource has no remap: " + name)
		var texture := ResourceLoader.load(source, "Texture2D", ResourceLoader.CACHE_MODE_IGNORE) as Texture2D
		check(texture != null, "Cannot load imported texture: " + name)
		if texture == null:
			continue
		var image := texture.get_image()
		var original := Image.load_from_file(source)
		check(image != null and original != null, "Cannot read imported/source pixels: " + name)
		if image == null or original == null:
			continue
		check(image.get_size() == original.get_size(), "Imported dimensions changed: " + name)
		var pixels := normalized_pixels(image)
		check(pixels == normalized_pixels(original), "Imported pixels differ from the original source: " + name)
		resources.append({"source": name, "uid": uid, "remaps": remaps, "width": image.get_width(), "height": image.get_height(), "pixel_sha256": sha256(pixels), "resource_class": texture.get_class()})
	var output := FileAccess.open(arguments[0], FileAccess.WRITE)
	if output == null:
		push_error("Cannot write resource inspection report")
		quit(1)
		return
	output.store_string(JSON.stringify({"resources": resources, "failures": failures}, "\t"))
	output.close()
	quit(0 if failures.is_empty() else 1)
