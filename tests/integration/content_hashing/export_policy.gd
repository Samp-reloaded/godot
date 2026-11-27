extends SceneTree


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() != 2:
		push_error("Expected policy report path and shader algorithm")
		quit(1)
		return
	var settings := {
		"content": ProjectSettings.get_setting("filesystem/content_hashing/algorithm"),
		"legacy_md5": ProjectSettings.get_setting("filesystem/content_hashing/generate_legacy_md5"),
		"shader": ProjectSettings.get_setting("rendering/shader_compiler/shader_cache/hash_algorithm"),
	}
	var output := FileAccess.open(arguments[0], FileAccess.WRITE)
	if output == null:
		push_error("Cannot write export policy report")
		quit(1)
		return
	output.store_string(JSON.stringify(settings, "\t"))
	output.close()
	if settings["content"] != 3 or settings["legacy_md5"] != false or settings["shader"] != arguments[1].to_int():
		push_error("Unexpected exported content/shader policy: " + str(settings))
		quit(1)
		return
	print("CONTENT_HASH_EXPORT_POLICY_OK")
	quit(0)
