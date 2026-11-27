extends SceneTree

var failures: Array[String] = []


func check(condition: bool, message: String) -> void:
	if not condition:
		failures.append(message)
		push_error(message)


func hash_files(paths: PackedStringArray, algorithm: int) -> String:
	var context := HashingContext.new()
	check(context.start(algorithm) == OK, "Cannot start multi-file context")
	for path in paths:
		var file := FileAccess.open(path, FileAccess.READ)
		check(file != null, "Cannot read imported output " + path)
		if file == null:
			return ""
		while file.get_position() < file.get_length():
			check(context.update(file.get_buffer(4096)) == OK, "Cannot hash imported output")
	return context.finish().hex_encode()


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() != 3:
		push_error("Expected mode, report path and pack directory")
		quit(1)
		return
	var algorithm: int = ProjectSettings.get_setting("filesystem/content_hashing/algorithm")
	var report := {
		"settings": {
			"content": algorithm,
			"legacy_md5": ProjectSettings.get_setting("filesystem/content_hashing/generate_legacy_md5"),
			"shader": ProjectSettings.get_setting("rendering/shader_compiler/shader_cache/hash_algorithm"),
		},
		"manifests": [],
		"packs": [],
		"procedural_resources": [],
	}
	for name in ["sample.png", "sample.svg"]:
		var source: String = "res://" + name
		if not FileAccess.file_exists(source):
			continue
		var metadata := ConfigFile.new()
		check(metadata.load(source + ".import") == OK, "Cannot read import metadata")
		var destinations: PackedStringArray = metadata.get_value("deps", "dest_files", PackedStringArray())
		report["manifests"].append({
			"source": name,
			"source_hash": FileAccess.get_hash(source, algorithm),
			"dest_hash": hash_files(destinations, algorithm),
			"import_hash": FileAccess.get_hash(source + ".import", algorithm),
		})
	if arguments[0] == "api" or arguments[0] == "benchmark":
		test_api(arguments[2], report)
	if arguments[0] == "benchmark":
		report["benchmarks"] = benchmark(arguments[2])
	report["failures"] = failures
	var output := FileAccess.open(arguments[1], FileAccess.WRITE)
	if output == null:
		push_error("Cannot write integration report")
		quit(1)
		return
	output.store_string(JSON.stringify(report, "\t"))
	output.close()
	quit(0 if failures.is_empty() else 1)


func test_api(pack_directory: String, report: Dictionary) -> void:
	check(HashingContext.HASH_MD5 == 0 and HashingContext.HASH_SHA1 == 1 and HashingContext.HASH_SHA256 == 2 and HashingContext.HASH_XXH128 == 3, "Existing enum values changed")
	check("".xxh128_text() == "99aa06d3014798d86001c324468d497f", "Empty canonical vector mismatch")
	check("abc".xxh128_text() == "06b05ab6733a618578af5f94892f3950", "ABC canonical vector mismatch")
	var binary := PackedByteArray([0, 1, 2, 0, 255, 128, 64, 0, 10, 13])
	check(HashingContext.hash_buffer(binary, HashingContext.HASH_XXH128).hex_encode() == "fecb0ee81b5443b23c61cc94e2784318", "Binary canonical vector mismatch")
	var context := HashingContext.new()
	check(context.start(HashingContext.HASH_XXH128) == OK, "Cannot start streaming XXH128")
	check(context.update("a".to_utf8_buffer()) == OK and context.update("bc".to_utf8_buffer()) == OK, "Streaming update failed")
	check(context.finish().hex_encode() == "abc".xxh128_text(), "Streaming differs from one-shot hash")
	check(HashingContext.hash_buffer(PackedByteArray(), HashingContext.HASH_MD5).hex_encode() == "d41d8cd98f00b204e9800998ecf8427e", "MD5 regression")
	check(HashingContext.hash_buffer("abc".to_utf8_buffer(), HashingContext.HASH_SHA256).hex_encode() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA256 regression")
	check(DirAccess.make_dir_recursive_absolute(pack_directory) == OK, "Cannot create pack fixture directory")
	for text in ["", "abc", "Привет, 世界 🌍", "e\u0301", "é"]:
		var bytes: PackedByteArray = text.to_utf8_buffer()
		var expected: String = text.xxh128_text()
		check(text.xxh128_buffer().hex_encode() == expected, "String text/buffer parity failed")
		check(HashingContext.hash_buffer(bytes, HashingContext.HASH_XXH128).hex_encode() == expected, "UTF-8 buffer parity failed")
		var path := pack_directory.path_join("utf8.bin")
		var file := FileAccess.open(path, FileAccess.WRITE)
		check(file != null, "Cannot write UTF-8 file")
		if file != null:
			file.store_buffer(bytes)
			file.close()
			check(FileAccess.get_xxh128(path) == expected, "File convenience hash differs")
			check(FileAccess.get_hash(path, HashingContext.HASH_XXH128) == expected, "Generic file hash differs")
	check("e\u0301".xxh128_text() != "é".xxh128_text(), "Hashing unexpectedly normalizes Unicode")
	check(FileAccess.get_xxh128(pack_directory.path_join("absent.bin")).is_empty(), "Missing file must not return an empty-input digest")
	test_procedural_resources(pack_directory, report)
	for specification in [
		{"algorithm": "md5", "type": HashingContext.HASH_MD5, "version": 4, "format_id": 0},
		{"algorithm": "xxh128", "type": HashingContext.HASH_XXH128, "version": 5, "format_id": 2},
		{"algorithm": "sha256", "type": HashingContext.HASH_SHA256, "version": 5, "format_id": 1},
	]:
		var packer := PCKPacker.new()
		if specification["algorithm"] == "md5":
			check(packer.hash_algorithm == HashingContext.HASH_MD5, "PCKPacker default must remain MD5")
		else:
			packer.hash_algorithm = specification["type"]
		var path: String = pack_directory.path_join(specification["algorithm"] + ".pck")
		var member: String = "res://content-hash-" + specification["algorithm"] + ".bin"
		check(packer.pck_start(path) == OK, "Cannot start runtime pack")
		check(packer.add_file_from_buffer(member, binary) == OK, "Cannot append runtime pack member")
		check(packer.flush() == OK, "Cannot finish runtime pack")
		check(ProjectSettings.load_resource_pack(path, false), "Cannot mount runtime pack")
		var loaded := FileAccess.open(member, FileAccess.READ)
		check(loaded != null, "Cannot open mounted pack member")
		if loaded != null:
			check(loaded.get_buffer(loaded.get_length()) == binary, "Mounted pack payload changed")
			check(FileAccess.get_hash(member, specification["type"]) == HashingContext.hash_buffer(binary, specification["type"]).hex_encode(), "Mounted PCK file hash differs from buffer hash")
		report["packs"].append({"path": path, "member": member, "algorithm": specification["algorithm"], "version": specification["version"], "format_id": specification["format_id"]})


func test_procedural_resources(directory: String, report: Dictionary) -> void:
	var pixels := PackedByteArray([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 30, 40, 50, 255])
	var image := Image.create_from_data(2, 2, false, Image.FORMAT_RGBA8, pixels)
	check(image != null and image.get_data() == pixels, "Cannot construct procedural image")
	for extension in ["res", "tres"]:
		var path: String = directory.path_join("procedural-image." + extension)
		check(ResourceSaver.save(image, path) == OK, "ResourceSaver failed for procedural " + extension)
		var saved := FileAccess.get_file_as_bytes(path)
		check(not saved.is_empty(), "ResourceSaver emitted empty image bytes")
		var hashes := {}
		for algorithm in [HashingContext.HASH_MD5, HashingContext.HASH_SHA256, HashingContext.HASH_XXH128]:
			var file_hash := FileAccess.get_hash(path, algorithm)
			check(file_hash == HashingContext.hash_buffer(saved, algorithm).hex_encode(), "Saved procedural resource file/buffer hash mismatch")
			hashes[str(algorithm)] = file_hash
		var restored := ResourceLoader.load(path, "Image", ResourceLoader.CACHE_MODE_IGNORE) as Image
		check(restored != null, "ResourceLoader could not restore procedural " + extension)
		if restored != null:
			check(restored.get_width() == 2 and restored.get_height() == 2 and restored.get_format() == Image.FORMAT_RGBA8 and restored.get_data() == pixels, "Restored procedural image content changed")
		report["procedural_resources"].append({"path": path, "length": saved.size(), "hashes": hashes})


func benchmark(directory: String) -> Dictionary:
	var data := PackedByteArray()
	data.resize(1024 * 1024)
	for index in data.size():
		data[index] = index % 251
	var cases := [
		{"name": "md5", "type": HashingContext.HASH_MD5, "dual": false},
		{"name": "sha256", "type": HashingContext.HASH_SHA256, "dual": false},
		{"name": "xxh128", "type": HashingContext.HASH_XXH128, "dual": false},
		{"name": "sha256_plus_md5", "type": HashingContext.HASH_SHA256, "dual": true},
		{"name": "xxh128_plus_md5", "type": HashingContext.HASH_XXH128, "dual": true},
	]
	var results := []
	for specification in cases:
		# Warm the native call and pages before taking separate elapsed samples.
		var digest := HashingContext.hash_buffer(data, specification["type"])
		var samples := []
		for repeat in 3:
			var started := Time.get_ticks_usec()
			for iteration in 32:
				digest = HashingContext.hash_buffer(data, specification["type"])
				if specification["dual"]:
					HashingContext.hash_buffer(data, HashingContext.HASH_MD5)
			samples.append(Time.get_ticks_usec() - started)
		results.append({"name": "buffer_" + specification["name"], "bytes_per_operation": data.size(), "operations_per_sample": 32, "elapsed_usec": samples, "digest": digest.hex_encode()})
	var path := directory.path_join("benchmark.bin")
	var output := FileAccess.open(path, FileAccess.WRITE)
	check(output != null, "Cannot create benchmark file")
	if output != null:
		for iteration in 8:
			output.store_buffer(data)
		output.close()
		for algorithm in [HashingContext.HASH_MD5, HashingContext.HASH_SHA256, HashingContext.HASH_XXH128]:
			var digest := FileAccess.get_hash(path, algorithm)
			var samples := []
			for repeat in 3:
				var started := Time.get_ticks_usec()
				for iteration in 4:
					digest = FileAccess.get_hash(path, algorithm)
				samples.append(Time.get_ticks_usec() - started)
			results.append({"name": "warm_file_algorithm_" + str(algorithm), "bytes_per_operation": data.size() * 8, "operations_per_sample": 4, "elapsed_usec": samples, "digest": digest})
	return {"scope": "Warm process and OS pages; GDScript public API calls, not game/editor startup or GPU shader compilation. Buffer dual cases call each algorithm separately and do not measure the internal fused file reader.", "clock": "Time.get_ticks_usec", "results": results}
