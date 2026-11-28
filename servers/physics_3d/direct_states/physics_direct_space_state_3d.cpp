/**************************************************************************/
/*  physics_direct_space_state_3d.cpp                                     */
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

#include "physics_direct_space_state_3d.h"

#include "core/object/class_db.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/variant/typed_array.h"

#include <cstring>

Dictionary PhysicsDirectSpaceState3D::_intersect_ray(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, Dictionary());

	PS3DT::RayResult result;
	bool res = intersect_ray(ray_query->get_parameters(), result);

	if (!res) {
		return Dictionary();
	}

	Dictionary d;
	d["position"] = result.position;
	d["normal"] = result.normal;
	d["face_index"] = result.face_index;
	d["collider_id"] = result.collider_id;
	d["collider"] = result.get_collider();
	d["shape"] = result.shape;
	d["rid"] = result.rid;

	return d;
}

namespace {
static constexpr int COMPACT_RAY_HIT_BYTES = 2 * sizeof(Vector3) + 2 * sizeof(uint64_t) + 2 * sizeof(int32_t);
static constexpr int COMPACT_RAY_BATCH_MAX = 64;

static constexpr int compact_ray_batch_bytes(int p_hit_count) {
	return sizeof(uint64_t) + p_hit_count * COMPACT_RAY_HIT_BYTES;
}

void write_compact_ray_hit(uint8_t *p_output, const PS3DT::RayResult &p_hit) {
	// Same-process wire representation. Keep field sizes and ordering in sync with VehicleSuspensionRayHit.
	static_assert(sizeof(Vector3) == 3 * sizeof(real_t));
	const uint64_t ids[] = { p_hit.rid.get_id(), uint64_t(p_hit.collider_id) };
	const int32_t indices[] = { p_hit.shape, p_hit.face_index };
	memcpy(p_output, &p_hit.position, sizeof(Vector3));
	memcpy(p_output + sizeof(Vector3), &p_hit.normal, sizeof(Vector3));
	memcpy(p_output + 2 * sizeof(Vector3), ids, sizeof(ids));
	memcpy(p_output + 2 * sizeof(Vector3) + sizeof(ids), indices, sizeof(indices));
}
} // namespace

void PhysicsDirectSpaceState3D::CompactRayBatchResult::add_hit(int p_ray_index, const PS3DT::RayResult &p_hit) {
	hits |= uint64_t(1) << p_ray_index;
	write_compact_ray_hit(output + hit_count++ * COMPACT_RAY_HIT_BYTES, p_hit);
}

void PhysicsDirectSpaceState3D::_intersect_ray_batch(PhysicsRayQueryParameters3D &p_ray_query, const Vector3 *p_endpoints, int p_ray_count, CompactRayBatchResult &r_result) {
	for (int i = 0; i < p_ray_count; ++i) {
		p_ray_query.set_from(p_endpoints[i * 2]);
		p_ray_query.set_to(p_endpoints[i * 2 + 1]);
		PS3DT::RayResult hit;
		if (intersect_ray(p_ray_query.get_parameters(), hit)) {
			r_result.add_hit(i, hit);
		}
	}
}

int PhysicsDirectSpaceState3D::_write_compact_ray_batch(PhysicsRayQueryParameters3D &p_ray_query, const Vector3 *p_endpoints, int p_ray_count, uint8_t *r_output) {
	CompactRayBatchResult result{ r_output + sizeof(uint64_t) };
	_intersect_ray_batch(p_ray_query, p_endpoints, p_ray_count, result);
	memcpy(r_output, &result.hits, sizeof(result.hits));
	return compact_ray_batch_bytes(result.hit_count);
}

PackedByteArray PhysicsDirectSpaceState3D::_intersect_ray_compact(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query, const Vector3 &p_from, const Vector3 &p_to) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, PackedByteArray());
	ray_query->set_from(p_from);
	ray_query->set_to(p_to);

	PS3DT::RayResult hit;
	if (!intersect_ray(ray_query->get_parameters(), hit)) {
		return PackedByteArray();
	}

	PackedByteArray bytes;
	ERR_FAIL_COND_V(bytes.resize_uninitialized(COMPACT_RAY_HIT_BYTES) != OK, PackedByteArray());
	write_compact_ray_hit(bytes.ptrw(), hit);
	return bytes;
}

PackedByteArray PhysicsDirectSpaceState3D::_intersect_ray_batch_compact(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query, const PackedVector3Array &p_endpoints, int p_ray_count) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, PackedByteArray());
	ERR_FAIL_COND_V(p_ray_count <= 0 || p_ray_count > COMPACT_RAY_BATCH_MAX || p_endpoints.size() < p_ray_count * 2, PackedByteArray());
#ifdef GODOT_USE_PERFETTO
	TRACE_EVENT("godot_jolt_queries", "PhysicsDirectSpaceState3D::intersect_ray_batch_compact", "ray_count", p_ray_count);
#endif
	PackedByteArray bytes;
	ERR_FAIL_COND_V(bytes.resize_uninitialized(compact_ray_batch_bytes(p_ray_count)) != OK, PackedByteArray());
	const int written = _write_compact_ray_batch(*ray_query.ptr(), p_endpoints.ptr(), p_ray_count, bytes.ptrw());
	ERR_FAIL_COND_V(bytes.resize_uninitialized(written) != OK, PackedByteArray());
	return bytes;
}

int PhysicsDirectSpaceState3D::intersect_ray_batch_compact_into(PhysicsRayQueryParameters3D &p_ray_query, const Vector3 *p_endpoints, int p_endpoint_count, int p_ray_count, uint8_t *r_output, int p_output_capacity) {
	ERR_FAIL_COND_V(p_ray_count <= 0 || p_ray_count > COMPACT_RAY_BATCH_MAX || p_endpoint_count < p_ray_count * 2, 0);
	const int required_output = compact_ray_batch_bytes(p_ray_count);
	ERR_FAIL_COND_V(p_output_capacity < required_output, 0);
	ERR_FAIL_NULL_V(p_endpoints, 0);
	ERR_FAIL_NULL_V(r_output, 0);

	const uintptr_t input_address = reinterpret_cast<uintptr_t>(p_endpoints);
	const uintptr_t output_address = reinterpret_cast<uintptr_t>(r_output);
	const bool overlaps = input_address <= output_address
			? output_address - input_address < p_ray_count * 2 * sizeof(Vector3)
			: input_address - output_address < static_cast<uintptr_t>(required_output);
	ERR_FAIL_COND_V(overlaps, 0);
#ifdef GODOT_USE_PERFETTO
	TRACE_EVENT("godot_jolt_queries", "PhysicsDirectSpaceState3D::intersect_ray_batch_compact_into", "ray_count", p_ray_count);
#endif
	return _write_compact_ray_batch(p_ray_query, p_endpoints, p_ray_count, r_output);
}

TypedArray<Dictionary> PhysicsDirectSpaceState3D::_intersect_point(RequiredParam<PhysicsPointQueryParameters3D> p_point_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(point_query, p_point_query, TypedArray<Dictionary>());

	Vector<PS3DT::ShapeResult> ret;
	ret.resize(p_max_results);

	int rc = intersect_point(point_query->get_parameters(), ret.ptrw(), ret.size());

	if (rc == 0) {
		return TypedArray<Dictionary>();
	}

	TypedArray<Dictionary> r;
	r.resize(rc);
	for (int i = 0; i < rc; i++) {
		Dictionary d;
		d["rid"] = ret[i].rid;
		d["collider_id"] = ret[i].collider_id;
		d["collider"] = ret[i].get_collider();
		d["shape"] = ret[i].shape;
		r[i] = d;
	}
	return r;
}

TypedArray<Dictionary> PhysicsDirectSpaceState3D::_intersect_shape(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, TypedArray<Dictionary>());

	Vector<PS3DT::ShapeResult> sr;
	int rc;
	{
		GodotProfileExecutionZone("godot_jolt_queries", "PhysicsDirectSpaceState3D::collect_shape_results");
		sr.resize(p_max_results);
		rc = intersect_shape(shape_query->get_parameters(), sr.ptrw(), sr.size());
	}
	GodotProfileExecutionZone("godot_jolt_queries", "PhysicsDirectSpaceState3D::marshal_shape_results");
	TypedArray<Dictionary> ret;
	ret.resize(rc);
	for (int i = 0; i < rc; i++) {
		Dictionary d;
		d["rid"] = sr[i].rid;
		d["collider_id"] = sr[i].collider_id;
		d["collider"] = sr[i].get_collider();
		d["shape"] = sr[i].shape;
		ret[i] = d;
	}

	return ret;
}

Vector<real_t> PhysicsDirectSpaceState3D::_cast_motion(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, Vector<real_t>());

	real_t closest_safe = 1.0f, closest_unsafe = 1.0f;
	bool res = cast_motion(shape_query->get_parameters(), closest_safe, closest_unsafe);
	if (!res) {
		return Vector<real_t>();
	}
	Vector<real_t> ret;
	ret.resize(2);
	ret.write[0] = closest_safe;
	ret.write[1] = closest_unsafe;
	return ret;
}

TypedArray<Vector3> PhysicsDirectSpaceState3D::_collide_shape(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, int p_max_results) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, TypedArray<Vector3>());

	Vector<Vector3> ret;
	ret.resize(p_max_results * 2);
	int rc = 0;
	bool res = collide_shape(shape_query->get_parameters(), ret.ptrw(), p_max_results, rc);
	if (!res) {
		return TypedArray<Vector3>();
	}
	TypedArray<Vector3> r;
	r.resize(rc * 2);
	for (int i = 0; i < rc * 2; i++) {
		r[i] = ret[i];
	}
	return r;
}

Dictionary PhysicsDirectSpaceState3D::_get_rest_info(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, Dictionary());

	PS3DT::ShapeRestInfo sri;

	bool res = rest_info(shape_query->get_parameters(), &sri);
	Dictionary r;
	if (!res) {
		return r;
	}

	r["point"] = sri.point;
	r["normal"] = sri.normal;
	r["rid"] = sri.rid;
	r["collider_id"] = sri.collider_id;
	r["shape"] = sri.shape;
	r["linear_velocity"] = sri.linear_velocity;

	return r;
}

bool PhysicsDirectSpaceState3D::_intersect_ray_into(RequiredParam<PhysicsRayQueryParameters3D> p_ray_query, RequiredParam<PhysicsIntersectRayResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(ray_query, p_ray_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return intersect_ray(ray_query->get_parameters(), result->result);
}

bool PhysicsDirectSpaceState3D::_intersect_point_into(RequiredParam<PhysicsPointQueryParameters3D> p_point_query, RequiredParam<PhysicsIntersectPointResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(point_query, p_point_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->intersection_count = intersect_point(point_query->get_parameters(), result->result.ptr(), result->get_max_intersections());

	return result->intersection_count > 0;
}

bool PhysicsDirectSpaceState3D::_intersect_shape_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsIntersectShapeResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->intersection_count = intersect_shape(shape_query->get_parameters(), result->result.ptr(), result->get_max_intersections());

	return result->intersection_count > 0;
}

int PhysicsDirectSpaceState3D::_intersect_shape_areas_distinct(const PS3DT::ShapeParameters &, PS3DT::ShapeResult *, int) {
	return -1;
}

bool PhysicsDirectSpaceState3D::_intersect_shape_areas_distinct_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsIntersectShapeResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	const int count = _intersect_shape_areas_distinct(shape_query->get_parameters(), result->result.ptr(), result->get_max_intersections());
	result->intersection_count = MAX(count, 0);
	return count >= 0;
}

bool PhysicsDirectSpaceState3D::_cast_motion_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsCastMotionResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	result->safe_fraction = 1.0;
	result->unsafe_fraction = 1.0;

	return cast_motion(shape_query->get_parameters(), result->safe_fraction, result->unsafe_fraction) && result->safe_fraction < 1.0;
}

bool PhysicsDirectSpaceState3D::_collide_shape_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsCollideShapeResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return collide_shape(shape_query->get_parameters(), result->result.ptr(), result->get_max_collisions(), result->collision_count);
}

bool PhysicsDirectSpaceState3D::_get_rest_info_into(RequiredParam<PhysicsShapeQueryParameters3D> p_shape_query, RequiredParam<PhysicsGetRestInfoResult3D> p_result) {
	EXTRACT_PARAM_OR_FAIL_V(shape_query, p_shape_query, false);
	EXTRACT_PARAM_OR_FAIL_V(result, p_result, false);

	return rest_info(shape_query->get_parameters(), &result->result);
}

PhysicsDirectSpaceState3D::PhysicsDirectSpaceState3D() {
}

void PhysicsDirectSpaceState3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("intersect_ray", "parameters"), &PhysicsDirectSpaceState3D::_intersect_ray);
	ClassDB::bind_method(D_METHOD("intersect_ray_compact", "parameters", "from", "to"), &PhysicsDirectSpaceState3D::_intersect_ray_compact);
	ClassDB::bind_method(D_METHOD("intersect_ray_batch_compact", "parameters", "endpoints", "ray_count"), &PhysicsDirectSpaceState3D::_intersect_ray_batch_compact);
	ClassDB::bind_method(D_METHOD("intersect_point", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_intersect_point, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("intersect_shape", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_intersect_shape, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("cast_motion", "parameters"), &PhysicsDirectSpaceState3D::_cast_motion);
	ClassDB::bind_method(D_METHOD("collide_shape", "parameters", "max_results"), &PhysicsDirectSpaceState3D::_collide_shape, DEFVAL(32));
	ClassDB::bind_method(D_METHOD("get_rest_info", "parameters"), &PhysicsDirectSpaceState3D::_get_rest_info);

	ClassDB::bind_method(D_METHOD("intersect_ray_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_ray_into);
	ClassDB::bind_method(D_METHOD("intersect_point_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_point_into);
	ClassDB::bind_method(D_METHOD("intersect_shape_areas_distinct_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_shape_areas_distinct_into);
	ClassDB::bind_method(D_METHOD("intersect_shape_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_intersect_shape_into);
	ClassDB::bind_method(D_METHOD("cast_motion_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_cast_motion_into);
	ClassDB::bind_method(D_METHOD("collide_shape_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_collide_shape_into);
	ClassDB::bind_method(D_METHOD("get_rest_info_into", "parameters", "result"), &PhysicsDirectSpaceState3D::_get_rest_info_into);
}
