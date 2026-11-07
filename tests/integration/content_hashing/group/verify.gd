extends SceneTree

var failures: Array[String] = []


func check(condition: bool, message: String) -> void:
	if not condition:
		failures.append(message)
		push_error(message)


func hash_files(paths: PackedStringArray, algorithm: int) -> String:
	var context := HashingContext.new()
	check(context.start(algorithm) == OK, "Cannot start grouped file hashing")
	for path in paths:
		var file := FileAccess.open(path, FileAccess.READ)
		check(file != null, "Missing grouped output: " + path)
		if file == null:
			return ""
		while file.get_position() < file.get_length():
			check(context.update(file.get_buffer(4096)) == OK, "Cannot hash grouped output")
	return context.finish().hex_encode()


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() != 1:
		quit(1)
		return
	var algorithm: int = ProjectSettings.get_setting("filesystem/content_hashing/algorithm")
	var algorithm_name: String = {HashingContext.HASH_MD5: "md5", HashingContext.HASH_SHA256: "sha256", HashingContext.HASH_XXH128: "xxh128"}.get(algorithm, "invalid")
	for name in ["part_a.png", "part_b.png", "atlas.png"]:
		var source: String = "res://" + name
		var metadata := ConfigFile.new()
		check(metadata.load(source + ".import") == OK, "Cannot load group metadata")
		var destinations := PackedStringArray(metadata.get_value("deps", "dest_files", []))
		var base: String = "res://.godot/imported/" + name + "-" + source.md5_text()
		var manifest := ConfigFile.new()
		check(manifest.load(base + ".hash") == OK, "Missing grouped hash manifest")
		check(manifest.get_value("", "version", 0) == 1, "Incorrect grouped hash format")
		check(manifest.get_value("", "algorithm", "") == algorithm_name, "Grouped primary algorithm must match Project Settings")
		check(manifest.get_value("", "source_hash", "") == FileAccess.get_hash(source, algorithm), "Grouped source hash mismatch")
		check(manifest.get_value("", "import_hash", "") == FileAccess.get_hash(source + ".import", algorithm), "Grouped .import hash mismatch: stream was not closed")
		check(manifest.get_value("", "dest_hash", "") == hash_files(destinations, algorithm), "Grouped output hash mismatch")
		if FileAccess.file_exists(base + ".md5"):
			var legacy := ConfigFile.new()
			check(legacy.load(base + ".md5") == OK, "Cannot load grouped legacy hash")
			check(legacy.get_value("", "source_md5", "") == FileAccess.get_md5(source), "Grouped legacy source mismatch")
			check(legacy.get_value("", "dest_md5", "") == hash_files(destinations, HashingContext.HASH_MD5), "Grouped legacy output mismatch")
	var output := FileAccess.open(arguments[0], FileAccess.WRITE)
	if output == null:
		quit(1)
		return
	output.store_string(JSON.stringify({"failures": failures}, "\t"))
	output.close()
	quit(0 if failures.is_empty() else 1)
