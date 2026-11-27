extends SceneTree


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() != 3 or not ProjectSettings.load_resource_pack(arguments[0], false):
		push_error("Unmodified runtime could not mount the legacy pack")
		quit(1)
		return
	var file := FileAccess.open(arguments[1], FileAccess.READ)
	if file == null or file.get_buffer(file.get_length()).hex_encode() != arguments[2]:
		push_error("Unmodified runtime read incorrect legacy payload bytes")
		quit(1)
		return
	print("CONTENT_HASH_BASELINE_PACK_OK")
	quit(0)
