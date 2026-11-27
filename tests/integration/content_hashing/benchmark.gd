extends SceneTree

const ALGORITHMS := [
	{"name": "md5", "type": HashingContext.HASH_MD5, "digest_bytes": 16},
	{"name": "sha256", "type": HashingContext.HASH_SHA256, "digest_bytes": 32},
	{"name": "xxh128", "type": HashingContext.HASH_XXH128, "digest_bytes": 16},
]

var _failures: Array[String] = []
var _checks: int = 0
var _checksum: int = 0
var _results_path: String = ""
var _config: Dictionary = {}
var _report: Dictionary = {
	"schema_version": 1,
	"cases": [],
	"correctness": {},
	"fixture_validation": [],
}


func _initialize() -> void:
	var arguments := OS.get_cmdline_user_args()
	if arguments.size() != 2:
		push_error("Expected benchmark config JSON path and results JSON path")
		quit(1)
		return
	_results_path = arguments[1]
	var input := FileAccess.open(arguments[0], FileAccess.READ)
	if input == null:
		_check(false, "Cannot read benchmark config: " + arguments[0])
		_finish()
		return
	var parser := JSON.new()
	var parse_error := parser.parse(input.get_as_text())
	input.close()
	if parse_error != OK or not parser.data is Dictionary:
		_check(false, "Benchmark config must be a JSON object: " + parser.get_error_message())
		_finish()
		return
	_config = parser.data
	_config["warmup_ms"] = int(_config.get("warmup_ms", 100))
	_config["target_sample_ms"] = int(_config.get("target_sample_ms", 25))
	_config["samples_per_case"] = int(_config.get("samples_per_case", 7))
	_config["max_iterations"] = int(_config.get("max_iterations", 100000))
	_config["include_dual_md5"] = bool(_config.get("include_dual_md5", false))
	_check(_config.get("samples") is Array, "Config samples must be an array")
	_check(_config["warmup_ms"] >= 0, "warmup_ms must be nonnegative")
	_check(_config["target_sample_ms"] > 0, "target_sample_ms must be positive")
	_check(_config["samples_per_case"] > 0, "samples_per_case must be positive")
	_check(_config["max_iterations"] > 0, "max_iterations must be positive")
	if not _failures.is_empty():
		_finish()
		return
	_check(
		HashingContext.hash_buffer(PackedByteArray(), HashingContext.HASH_XXH128).hex_encode() == "99aa06d3014798d86001c324468d497f",
		"XXH128 empty canonical vector mismatch"
	)
	_check(
		HashingContext.hash_buffer("abc".to_utf8_buffer(), HashingContext.HASH_XXH128).hex_encode() == "06b05ab6733a618578af5f94892f3950",
		"XXH128 abc canonical vector mismatch"
	)
	if not _failures.is_empty():
		_finish()
		return

	_report["engine_version"] = Engine.get_version_info()
	_report["timing"] = {
		"clock": "Time.get_ticks_usec",
		"warmup_ms": _config["warmup_ms"],
		"target_sample_ms": _config["target_sample_ms"],
		"samples_per_case": _config["samples_per_case"],
		"max_iterations": _config["max_iterations"],
		"warm_file": "FileAccess.get_hash opens and reads an already warmed file on every operation.",
		"scope": "Native hashing API calls plus GDScript loop and assignment. Buffer hex conversion is outside timing; file API hexadecimal formatting is included.",
		"dual_md5": "Optional cases issue two separate native hashing calls per iteration; they do not measure a fused implementation.",
	}
	_report["skipped_samples"] = []
	for sample_value in _config["samples"]:
		if not sample_value is Dictionary:
			_check(false, "Each sample must be a JSON object")
			break
		var sample: Dictionary = sample_value
		if not _validate_sample_description(sample):
			break
		var path: String = sample["path"]
		var file := FileAccess.open(path, FileAccess.READ)
		if file == null:
			_check(false, "Cannot open sample file: " + path)
			break
		var data := file.get_buffer(file.get_length())
		var read_error := file.get_error()
		file.close()
		_check(read_error == OK or read_error == ERR_FILE_EOF, "Cannot read complete sample: " + str(sample["id"]))
		_check(data.size() == int(sample["actual_bytes"]), "Actual sample length differs from config: " + str(sample["id"]))
		var digests := _validate_digests(sample, data)
		_validate_native_asset(sample)
		if not _failures.is_empty():
			break
		if data.is_empty():
			_report["skipped_samples"].append({"sample_id": sample["id"], "reason": "Zero-byte samples are validated but not benchmarked."})
			continue
		for mode in ["buffer", "warm_file"]:
			for algorithm in ALGORITHMS:
				var result := _benchmark_case(sample, data, mode, algorithm, digests[algorithm["name"]], false)
				if not result.is_empty():
					_report["cases"].append(result)
				if not _failures.is_empty():
					break
				if _config["include_dual_md5"] and algorithm["name"] != "md5":
					result = _benchmark_case(sample, data, mode, algorithm, digests[algorithm["name"]], true)
					if not result.is_empty():
						_report["cases"].append(result)
					if not _failures.is_empty():
						break
			if not _failures.is_empty():
				break
		if not _failures.is_empty():
			break
	_finish()


func _check(condition: bool, message: String) -> bool:
	_checks += 1
	if not condition:
		_failures.append(message)
		push_error(message)
	return condition


func _validate_sample_description(sample: Dictionary) -> bool:
	for field in ["id", "kind", "target_bytes", "actual_bytes", "path", "sha256", "md5"]:
		if not _check(sample.has(field), "Sample is missing required field: " + field):
			return false
	return _check(int(sample["actual_bytes"]) >= 0, "Sample actual_bytes must be nonnegative")


func _validate_digests(sample: Dictionary, data: PackedByteArray) -> Dictionary:
	var digests := {}
	for algorithm in ALGORITHMS:
		var name: String = algorithm["name"]
		var buffer_digest := HashingContext.hash_buffer(data, algorithm["type"])
		var text := buffer_digest.hex_encode()
		var file_digest := FileAccess.get_hash(sample["path"], algorithm["type"])
		_check(buffer_digest.size() == algorithm["digest_bytes"], str(sample["id"]) + ": incorrect " + name + " digest length")
		_check(text == file_digest, str(sample["id"]) + ": buffer/file " + name + " digests differ")
		if name == "md5" or name == "sha256":
			_check(text == sample[name], str(sample["id"]) + ": " + name + " differs from independent fixture digest")
		digests[name] = text
	return digests


func _validate_native_asset(sample: Dictionary) -> bool:
	var path: String = sample["path"]
	var extension := path.get_extension().to_lower()
	if extension == "png":
		for field in ["width", "height", "pixel_sha256"]:
			if not _check(sample.has(field), "PNG sample is missing field: " + field):
				return false
		var image := Image.load_from_file(path)
		if not _check(image != null, str(sample["id"]) + ": native PNG decode failed"):
			return false
		var dimensions_match := image.get_width() == int(sample["width"]) and image.get_height() == int(sample["height"])
		_check(dimensions_match, str(sample["id"]) + ": decoded PNG dimensions differ from fixture")
		if image.get_format() != Image.FORMAT_RGBA8:
			image.convert(Image.FORMAT_RGBA8)
		var pixels_hash := HashingContext.hash_buffer(image.get_data(), HashingContext.HASH_SHA256).hex_encode()
		var pixels_match := _check(pixels_hash == sample["pixel_sha256"], str(sample["id"]) + ": decoded PNG pixels differ from independent fixture digest")
		_report["fixture_validation"].append({
			"sample_id": sample["id"],
			"loader": "Image.load_from_file",
			"width": image.get_width(),
			"height": image.get_height(),
			"pixel_format": "RGBA8",
			"pixel_sha256": pixels_hash,
			"passed": dimensions_match and pixels_match,
		})
		return dimensions_match and pixels_match
	if extension == "glb":
		var document := GLTFDocument.new()
		var state := GLTFState.new()
		var load_error := document.append_from_file(path, state)
		var loaded := _check(load_error == OK, str(sample["id"]) + ": native GLB decode failed with error " + str(load_error))
		_report["fixture_validation"].append({
			"sample_id": sample["id"],
			"loader": "GLTFDocument.append_from_file",
			"error": load_error,
			"passed": loaded,
		})
		return loaded
	return true


func _time_block(mode: String, data: PackedByteArray, path: String, algorithm: int, iterations: int, dual_md5: bool) -> Dictionary:
	var buffer_digest := PackedByteArray()
	var buffer_md5 := PackedByteArray()
	var file_digest: String = ""
	var file_md5: String = ""
	var started: int
	var elapsed_usec: int
	if mode == "buffer":
		started = Time.get_ticks_usec()
		if dual_md5:
			for _iteration in iterations:
				buffer_digest = HashingContext.hash_buffer(data, algorithm)
				buffer_md5 = HashingContext.hash_buffer(data, HashingContext.HASH_MD5)
		else:
			for _iteration in iterations:
				buffer_digest = HashingContext.hash_buffer(data, algorithm)
		elapsed_usec = Time.get_ticks_usec() - started
		file_digest = buffer_digest.hex_encode()
		if dual_md5:
			file_md5 = buffer_md5.hex_encode()
	else:
		started = Time.get_ticks_usec()
		if dual_md5:
			for _iteration in iterations:
				file_digest = FileAccess.get_hash(path, algorithm)
				file_md5 = FileAccess.get_hash(path, HashingContext.HASH_MD5)
		else:
			for _iteration in iterations:
				file_digest = FileAccess.get_hash(path, algorithm)
		elapsed_usec = Time.get_ticks_usec() - started
	# Consume the result after timing so conversion and checksums do not dominate small buffers.
	if not file_digest.is_empty():
		_checksum = ((_checksum << 5) ^ file_digest.unicode_at(0) ^ file_digest.length()) & 0x7fffffff
	if dual_md5 and not file_md5.is_empty():
		_checksum = ((_checksum << 5) ^ file_md5.unicode_at(0) ^ file_md5.length()) & 0x7fffffff
	return {"elapsed_usec": elapsed_usec, "digest": file_digest, "legacy_md5_digest": file_md5}


func _valid_block(block: Dictionary, digest: String, md5: String, dual_md5: bool, label: String) -> bool:
	if not _check(block["digest"] == digest, label + ": digest changed during measurement"):
		return false
	return not dual_md5 or _check(block["legacy_md5_digest"] == md5, label + ": legacy MD5 changed during measurement")


func _benchmark_case(sample: Dictionary, data: PackedByteArray, mode: String, algorithm: Dictionary, digest: String, dual_md5: bool) -> Dictionary:
	var path: String = sample["path"]
	var algorithm_type: int = algorithm["type"]
	var label := str(sample["id"]) + "/" + mode + "/" + str(algorithm["name"])
	if dual_md5:
		label += "+separate_md5_calls"
	var maximum: int = _config["max_iterations"]
	var warm_iterations: int = 1
	var warm_deadline := Time.get_ticks_usec() + int(_config["warmup_ms"]) * 1000
	while Time.get_ticks_usec() < warm_deadline:
		var warm := _time_block(mode, data, path, algorithm_type, warm_iterations, dual_md5)
		if not _valid_block(warm, digest, sample["md5"], dual_md5, label):
			return {}
		if warm["elapsed_usec"] < 1000:
			warm_iterations = mini(maximum, warm_iterations * 2)

	var iterations: int = 1
	var target_usec: int = int(_config["target_sample_ms"]) * 1000
	while true:
		var calibration := _time_block(mode, data, path, algorithm_type, iterations, dual_md5)
		if not _valid_block(calibration, digest, sample["md5"], dual_md5, label):
			return {}
		if calibration["elapsed_usec"] >= target_usec or iterations >= maximum:
			break
		var ratio := float(target_usec) / float(maxi(1, int(calibration["elapsed_usec"])))
		iterations = mini(maximum, maxi(iterations + 1, int(ceil(float(iterations) * minf(ratio * 1.1, 16.0)))))

	var values: Array[float] = []
	var last_block := {}
	for _sample_index in int(_config["samples_per_case"]):
		last_block = _time_block(mode, data, path, algorithm_type, iterations, dual_md5)
		if not _valid_block(last_block, digest, sample["md5"], dual_md5, label):
			return {}
		if not _check(last_block["elapsed_usec"] > 0, label + ": block is below the clock resolution"):
			return {}
		values.append(float(last_block["elapsed_usec"]) * 1000.0 / float(iterations))
	var sorted := values.duplicate()
	sorted.sort()
	var median := _quantile(sorted, 0.5)
	return {
		"sample_id": sample["id"],
		"kind": sample["kind"],
		"mode": mode,
		"algorithm": algorithm["name"],
		"variant": "separate_md5_calls" if dual_md5 else "single",
		"operations_per_iteration": 2 if dual_md5 else 1,
		"bytes": data.size(),
		"target_bytes": sample["target_bytes"],
		"iterations_per_sample": iterations,
		"iteration_limit_reached": iterations == maximum,
		"samples_ns_per_op": values,
		"median_ns": median,
		"p10_ns": _quantile(sorted, 0.1),
		"p90_ns": _quantile(sorted, 0.9),
		"min_ns": sorted[0],
		"max_ns": sorted[sorted.size() - 1],
		"throughput_mib_s": float(data.size()) / 1048576.0 * 1000000000.0 / median,
		"digest": digest,
		"legacy_md5_digest": last_block["legacy_md5_digest"],
		"status": "ok",
	}


func _quantile(values: Array[float], fraction: float) -> float:
	var position := float(values.size() - 1) * fraction
	var lower := int(floor(position))
	var upper := mini(lower + 1, values.size() - 1)
	return lerpf(values[lower], values[upper], position - float(lower))


func _finish() -> void:
	_report["engine_version"] = Engine.get_version_info()
	_report["checksum"] = _checksum
	_report["correctness"] = {"passed": _failures.is_empty(), "checks": _checks, "failures": _failures}
	var output := FileAccess.open(_results_path, FileAccess.WRITE)
	if output == null:
		push_error("Cannot write benchmark report: " + _results_path)
		quit(1)
		return
	output.store_string(JSON.stringify(_report, "\t"))
	var write_error := output.get_error()
	output.close()
	if write_error != OK:
		push_error("Failed to write complete benchmark report: " + _results_path)
		quit(1)
		return
	print("Content hashing benchmark: ", _report["cases"].size(), " cases; correctness=", _failures.is_empty(), "; output=", _results_path)
	quit(0 if _failures.is_empty() else 1)
