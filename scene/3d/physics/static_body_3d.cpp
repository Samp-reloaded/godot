/**************************************************************************/
/*  static_body_3d.cpp                                                    */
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

#include "static_body_3d.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "scene/resources/physics_material.h"

#ifndef NAVIGATION_3D_DISABLED
#include "core/math/convex_hull.h"
#include "scene/resources/3d/box_shape_3d.h"
#include "scene/resources/3d/capsule_shape_3d.h"
#include "scene/resources/3d/concave_polygon_shape_3d.h"
#include "scene/resources/3d/convex_polygon_shape_3d.h"
#include "scene/resources/3d/cylinder_shape_3d.h"
#include "scene/resources/3d/height_map_shape_3d.h"
#include "scene/resources/3d/navigation_mesh_source_geometry_data_3d.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "scene/resources/3d/shape_3d.h"
#include "scene/resources/3d/sphere_shape_3d.h"
#include "scene/resources/navigation_mesh.h"
#include "servers/navigation_3d/navigation_server_3d.h"

Callable StaticBody3D::_navmesh_source_geometry_parsing_callback;
RID StaticBody3D::_navmesh_source_geometry_parser;
#endif // NAVIGATION_3D_DISABLED

void StaticBody3D::set_physics_material_override(const Ref<PhysicsMaterial> &p_physics_material_override) {
	if (physics_material_override.is_valid()) {
		physics_material_override->disconnect_changed(callable_mp(this, &StaticBody3D::_reload_physics_characteristics));
	}

	physics_material_override = p_physics_material_override;

	if (physics_material_override.is_valid()) {
		physics_material_override->connect_changed(callable_mp(this, &StaticBody3D::_reload_physics_characteristics));
	}
	_reload_physics_characteristics();
}

Ref<PhysicsMaterial> StaticBody3D::get_physics_material_override() const {
	return physics_material_override;
}

void StaticBody3D::set_constant_linear_velocity(const Vector3 &p_vel) {
	constant_linear_velocity = p_vel;

	PhysicsServer3D::get_singleton()->body_set_state(get_rid(), PS3DE::BODY_STATE_LINEAR_VELOCITY, constant_linear_velocity);
}

void StaticBody3D::set_constant_angular_velocity(const Vector3 &p_vel) {
	constant_angular_velocity = p_vel;

	PhysicsServer3D::get_singleton()->body_set_state(get_rid(), PS3DE::BODY_STATE_ANGULAR_VELOCITY, constant_angular_velocity);
}

Vector3 StaticBody3D::get_constant_linear_velocity() const {
	return constant_linear_velocity;
}

Vector3 StaticBody3D::get_constant_angular_velocity() const {
	return constant_angular_velocity;
}

void StaticBody3D::_reload_physics_characteristics() {
	if (physics_material_override.is_null()) {
		PhysicsServer3D::get_singleton()->body_set_param(get_rid(), PS3DE::BODY_PARAM_BOUNCE, 0);
		PhysicsServer3D::get_singleton()->body_set_param(get_rid(), PS3DE::BODY_PARAM_FRICTION, 1);
	} else {
		PhysicsServer3D::get_singleton()->body_set_param(get_rid(), PS3DE::BODY_PARAM_BOUNCE, physics_material_override->computed_bounce());
		PhysicsServer3D::get_singleton()->body_set_param(get_rid(), PS3DE::BODY_PARAM_FRICTION, physics_material_override->computed_friction());
	}
}

#ifndef NAVIGATION_3D_DISABLED
void StaticBody3D::navmesh_parse_init() {
	ERR_FAIL_NULL(NavigationServer3D::get_singleton());
	if (!_navmesh_source_geometry_parser.is_valid()) {
		_navmesh_source_geometry_parsing_callback = callable_mp_static(&StaticBody3D::navmesh_parse_source_geometry);
		_navmesh_source_geometry_parser = NavigationServer3D::get_singleton()->source_geometry_parser_create();
		NavigationServer3D::get_singleton()->source_geometry_parser_set_callback(_navmesh_source_geometry_parser, _navmesh_source_geometry_parsing_callback);
	}
}

bool StaticBody3D::NavigationShape::capture(const Ref<Shape3D> &p_shape, const Transform3D &p_transform) {
	kind = Kind::NONE;
	points.clear();
	heights.clear();
	transform = p_transform;

	if (const BoxShape3D *box = Object::cast_to<BoxShape3D>(p_shape.ptr())) {
		kind = Kind::BOX;
		size = box->get_size();
	} else if (const CapsuleShape3D *capsule = Object::cast_to<CapsuleShape3D>(p_shape.ptr())) {
		kind = Kind::CAPSULE;
		radius = capsule->get_radius();
		height = capsule->get_height();
	} else if (const CylinderShape3D *cylinder = Object::cast_to<CylinderShape3D>(p_shape.ptr())) {
		kind = Kind::CYLINDER;
		radius = cylinder->get_radius();
		height = cylinder->get_height();
	} else if (const SphereShape3D *sphere = Object::cast_to<SphereShape3D>(p_shape.ptr())) {
		kind = Kind::SPHERE;
		radius = sphere->get_radius();
	} else if (const ConcavePolygonShape3D *concave = Object::cast_to<ConcavePolygonShape3D>(p_shape.ptr())) {
		kind = Kind::CONCAVE;
		points = concave->get_faces();
	} else if (const ConvexPolygonShape3D *convex = Object::cast_to<ConvexPolygonShape3D>(p_shape.ptr())) {
		kind = Kind::CONVEX;
		points = convex->get_points();
	} else if (const HeightMapShape3D *height_map = Object::cast_to<HeightMapShape3D>(p_shape.ptr())) {
		kind = Kind::HEIGHT_MAP;
		width = height_map->get_map_width();
		depth = height_map->get_map_depth();
		if (width >= 2 && depth >= 2) {
			heights = height_map->get_map_data();
		}
	}
	return kind != Kind::NONE;
}

void StaticBody3D::NavigationShape::append(NavigationMeshSourceGeometryData3D &r_geometry) const {
	switch (kind) {
		case Kind::BOX:
		case Kind::CAPSULE:
		case Kind::CYLINDER:
		case Kind::SPHERE: {
			Array mesh;
			mesh.resize(RSE::ARRAY_MAX);
			if (kind == Kind::BOX) {
				BoxMesh::create_mesh_array(mesh, size);
			} else if (kind == Kind::CAPSULE) {
				CapsuleMesh::create_mesh_array(mesh, radius, height);
			} else if (kind == Kind::CYLINDER) {
				CylinderMesh::create_mesh_array(mesh, radius, radius, height);
			} else {
				SphereMesh::create_mesh_array(mesh, radius, radius * 2.0);
			}
			r_geometry.add_mesh_array(mesh, transform);
			break;
		}
		case Kind::CONCAVE: {
			r_geometry.add_faces(points, transform);
			break;
		}
		case Kind::CONVEX: {
			Geometry3D::MeshData hull;
			if (ConvexHullComputer::convex_hull(points, hull) != OK) {
				return;
			}
			PackedVector3Array faces;
			for (const Geometry3D::MeshData::Face &face : hull.faces) {
				for (uint32_t k = 2; k < face.indices.size(); ++k) {
					faces.push_back(hull.vertices[face.indices[0]]);
					faces.push_back(hull.vertices[face.indices[k - 1]]);
					faces.push_back(hull.vertices[face.indices[k]]);
				}
			}
			r_geometry.add_faces(faces, transform);
			break;
		}
		case Kind::HEIGHT_MAP: {
			if (width < 2 || depth < 2) {
				return;
			}
			const Vector3 start = Vector3(width - 1, 0, depth - 1) * -0.5;
			PackedVector3Array faces;
			ERR_FAIL_COND(faces.resize(int64_t(depth - 1) * (width - 1) * 6) != OK);
			Vector3 *triangles = faces.ptrw();
			const real_t *samples = heights.ptr();
			for (int d = 0; d < depth - 1; d++) {
				for (int w = 0; w < width - 1; w++) {
					const int64_t sample = int64_t(width) * d + w;
					const Vector3 v00 = start + Vector3(w, samples[sample], d);
					const Vector3 v10 = start + Vector3(w + 1, samples[sample + 1], d);
					const Vector3 v01 = start + Vector3(w, samples[sample + width], d + 1);
					const Vector3 v11 = start + Vector3(w + 1, samples[sample + width + 1], d + 1);
					*triangles++ = v00;
					*triangles++ = v10;
					*triangles++ = v01;
					*triangles++ = v10;
					*triangles++ = v11;
					*triangles++ = v01;
				}
			}
			r_geometry.add_faces(faces, transform);
			break;
		}
		case Kind::NONE:
			break;
	}
}

void StaticBody3D::navmesh_parse_source_geometry(const Ref<NavigationMesh> &p_navigation_mesh, Ref<NavigationMeshSourceGeometryData3D> p_source_geometry_data, Node *p_node) {
	StaticBody3D *static_body = Object::cast_to<StaticBody3D>(p_node);

	if (static_body == nullptr) {
		return;
	}
	NavigationMesh::ParsedGeometryType parsed_geometry_type = p_navigation_mesh->get_parsed_geometry_type();
	uint32_t parsed_collision_mask = p_navigation_mesh->get_collision_mask();

	if ((parsed_geometry_type == NavigationMesh::PARSED_GEOMETRY_STATIC_COLLIDERS || parsed_geometry_type == NavigationMesh::PARSED_GEOMETRY_BOTH) && (static_body->get_collision_layer() & parsed_collision_mask)) {
		List<uint32_t> shape_owners;
		static_body->get_shape_owners(&shape_owners);
		for (uint32_t shape_owner : shape_owners) {
			if (static_body->is_shape_owner_disabled(shape_owner)) {
				continue;
			}
			const int shape_count = static_body->shape_owner_get_shape_count(shape_owner);
			for (int shape_index = 0; shape_index < shape_count; shape_index++) {
				const Ref<Shape3D> shape = static_body->shape_owner_get_shape(shape_owner, shape_index);
				if (shape.is_null()) {
					continue;
				}

				const Transform3D transform = static_body->get_global_transform() * static_body->shape_owner_get_transform(shape_owner);
				NavigationShape snapshot;
				if (snapshot.capture(shape, transform)) {
					snapshot.append(*p_source_geometry_data.ptr());
				}
			}
		}
	}
}
#endif // NAVIGATION_3D_DISABLED

void StaticBody3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_constant_linear_velocity", "vel"), &StaticBody3D::set_constant_linear_velocity);
	ClassDB::bind_method(D_METHOD("set_constant_angular_velocity", "vel"), &StaticBody3D::set_constant_angular_velocity);
	ClassDB::bind_method(D_METHOD("get_constant_linear_velocity"), &StaticBody3D::get_constant_linear_velocity);
	ClassDB::bind_method(D_METHOD("get_constant_angular_velocity"), &StaticBody3D::get_constant_angular_velocity);

	ClassDB::bind_method(D_METHOD("set_physics_material_override", "physics_material_override"), &StaticBody3D::set_physics_material_override);
	ClassDB::bind_method(D_METHOD("get_physics_material_override"), &StaticBody3D::get_physics_material_override);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "physics_material_override", PROPERTY_HINT_RESOURCE_TYPE, PhysicsMaterial::get_class_static()), "set_physics_material_override", "get_physics_material_override");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "constant_linear_velocity", PROPERTY_HINT_NONE, "suffix:m/s"), "set_constant_linear_velocity", "get_constant_linear_velocity");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "constant_angular_velocity", PROPERTY_HINT_NONE, U"radians_as_degrees,suffix:\u00B0/s"), "set_constant_angular_velocity", "get_constant_angular_velocity");
}

StaticBody3D::StaticBody3D(PS3DE::BodyMode p_mode) :
		PhysicsBody3D(p_mode) {
}
