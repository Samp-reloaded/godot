extends RefCounted


func inspect(report_path: String, expected_shader: int) -> bool:
	var settings := {
		"content": ProjectSettings.get_setting("filesystem/content_hashing/algorithm"),
		"legacy_md5": ProjectSettings.get_setting("filesystem/content_hashing/generate_legacy_md5"),
		"shader": ProjectSettings.get_setting("rendering/shader_compiler/shader_cache/hash_algorithm"),
	}
	var output := FileAccess.open(report_path, FileAccess.WRITE)
	if output == null:
		push_error("Cannot write exported runtime policy report")
		return false
	output.store_string(JSON.stringify(settings, "\t"))
	output.close()
	if settings["content"] != 3 or settings["legacy_md5"] != false or settings["shader"] != expected_shader:
		push_error("Unexpected exported runtime policy: " + str(settings))
		return false
	print("CONTENT_HASH_EXPORT_POLICY_OK")
	return true
