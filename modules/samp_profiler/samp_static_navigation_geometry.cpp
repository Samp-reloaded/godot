#include "samp_profiler.h"

#if !defined(NAVIGATION_3D_DISABLED) && !defined(PHYSICS_3D_DISABLED)

#include "core/object/class_db.h"
#include "core/os/thread.h"
#include "core/profiling/execution_detail_profile.h"
#include "core/templates/local_vector.h"
#include "scene/3d/node_3d.h"
#include "scene/3d/physics/static_body_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/resources/3d/navigation_mesh_source_geometry_data_3d.h"
#include "scene/resources/3d/shape_3d.h"

class SampStaticNavigationGeometry : public RefCounted {
	GDCLASS(SampStaticNavigationGeometry, RefCounted);

protected:
	static void _bind_methods() {}

public:
	Transform3D root_transform;
	LocalVector<StaticBody3D::NavigationShape> shapes;
};

void register_samp_static_navigation_geometry() {
	GDREGISTER_INTERNAL_CLASS(SampStaticNavigationGeometry);
}

namespace {

bool capture_collision_node(Node *p_node, uint32_t p_collision_mask, SampStaticNavigationGeometry &r_capture) {
	const StringName &native_type = p_node->get_class_name();
	if (StaticBody3D *body = Object::cast_to<StaticBody3D>(p_node); body && native_type == SNAME("StaticBody3D")) {
		if (body->get_collision_layer() & p_collision_mask) {
			List<uint32_t> owners;
			body->get_shape_owners(&owners);
			const Transform3D body_transform = body->get_global_transform();
			for (uint32_t owner : owners) {
				if (body->is_shape_owner_disabled(owner)) {
					continue;
				}
				const Transform3D transform = body_transform * body->shape_owner_get_transform(owner);
				const int shape_count = body->shape_owner_get_shape_count(owner);
				for (int index = 0; index < shape_count; ++index) {
					const Ref<Shape3D> shape = body->shape_owner_get_shape(owner, index);
					if (shape.is_null()) {
						continue;
					}
					StaticBody3D::NavigationShape captured;
					if (!captured.capture(shape, transform)) {
						return false;
					}
					r_capture.shapes.push_back(std::move(captured));
				}
			}
		}
	} else if (native_type != SNAME("Node3D") && native_type != SNAME("CollisionShape3D")) {
		// Leave other native geometry producers with the general parser.
		return false;
	}

	for (int index = 0, count = p_node->get_child_count(); index < count; ++index) {
		if (!capture_collision_node(p_node->get_child(index), p_collision_mask, r_capture)) {
			return false;
		}
	}
	return true;
}

} // namespace

Ref<RefCounted> SampProfiler::capture_static_navigation_geometry(Node *p_target, const StringName &p_source_group, uint32_t p_collision_mask) const {
	GodotProfileExecutionZone("godot_navigation", "SampProfiler::capture_static_navigation_geometry");
	ERR_FAIL_COND_V(!Thread::is_main_thread(), Ref<RefCounted>());
	Node3D *target = Object::cast_to<Node3D>(p_target);
	ERR_FAIL_COND_V(!target || !target->is_inside_tree() || p_source_group.is_empty(), Ref<RefCounted>());

	Ref<SampStaticNavigationGeometry> capture;
	capture.instantiate();
	capture->root_transform = target->get_global_transform().affine_inverse();
	// GroupsWithChildren reads each selected root in SceneTree order, then visits its children in order.
	for (Node *root : target->get_tree()->get_nodes_in_group(p_source_group)) {
		if (!capture_collision_node(root, p_collision_mask, **capture)) {
			return Ref<RefCounted>();
		}
	}
	return capture;
}

Error SampProfiler::fill_static_navigation_geometry(const Ref<RefCounted> &p_capture, const Ref<Resource> &p_geometry) const {
	GodotProfileExecutionZone("godot_navigation", "SampProfiler::fill_static_navigation_geometry");
	const Ref<SampStaticNavigationGeometry> capture = p_capture;
	const Ref<NavigationMeshSourceGeometryData3D> geometry = p_geometry;
	ERR_FAIL_COND_V(capture.is_null() || geometry.is_null(), ERR_INVALID_PARAMETER);
	geometry->clear();
	geometry->root_node_transform = capture->root_transform;
	for (const StaticBody3D::NavigationShape &shape : capture->shapes) {
		shape.append(**geometry);
	}
	return OK;
}

#endif
