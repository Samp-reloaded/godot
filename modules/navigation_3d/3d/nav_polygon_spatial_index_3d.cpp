/**************************************************************************/
/*  nav_polygon_spatial_index_3d.cpp                                      */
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

#include "nav_polygon_spatial_index_3d.h"

#include "nav_map_iteration_3d.h"
#include "nav_region_iteration_3d.h"

#include "core/profiling/execution_detail_profile.h"
#include "core/templates/sort_array.h"

using namespace Nav3D;

double NavPolygonSpatialIndex3D::Bounds::coordinate_scale(const Vector3 &p_point) {
	return MAX(MAX(Math::abs(double(p_point.x)), Math::abs(double(p_point.y))), Math::abs(double(p_point.z)));
}

void NavPolygonSpatialIndex3D::Bounds::merge(const Bounds &p_other) {
	for (int axis = 0; axis < 3; ++axis) {
		min[axis] = MIN(min[axis], p_other.min[axis]);
		max[axis] = MAX(max[axis], p_other.max[axis]);
	}
	scale = MAX(scale, p_other.scale);
	projection_error_factor = MAX(projection_error_factor, p_other.projection_error_factor);
}

double NavPolygonSpatialIndex3D::_map_projection_error_factor(const Polygon &p_polygon) {
	const LocalVector<Vector3> &vertices = p_polygon.vertices;
	if (vertices.size() == 3) {
		const Vector3 edge0 = vertices[1] - vertices[0];
		const Vector3 edge1 = vertices[2] - vertices[0];
		const double longest_squared = MAX(
				MAX(edge0.length_squared(), edge1.length_squared()), (vertices[2] - vertices[1]).length_squared());
		const double normal_length = edge0.cross(edge1).length();
		if (longest_squared < 1.0 / 4096.0 || normal_length <= longest_squared / 8.0) {
			return 0.0;
		}
		// The exact edge cross/dot divided by the squared normal length is
		// a barycentric coordinate of the projected point. Roundoff in that
		// sign test can admit a point slightly outside the triangle. The
		// ratio of longest edge squared to normal length bounds sensitivity
		// both when forming the normal and when recovering the barycentric
		// coordinate. The padding includes these two factors, reconstruction
		// of the point, and the error in edge and plane distance arithmetic.
		const double condition = 1.0 + longest_squared / normal_length;
		return 128.0 * ROUNDING * condition * condition;
	}
	if (vertices.size() == 4) {
		// Axis-aligned rectangles have exact plane direction and the inside
		// tests use one signed coordinate difference for each of four sides.
		int edge_axes[4];
		for (uint32_t i = 0; i < 4; ++i) {
			const Vector3 edge = vertices[(i + 1) % 4] - vertices[i];
			int axis = -1;
			for (int component = 0; component < 3; ++component) {
				if (edge[component] != 0.0) {
					if (axis != -1 || Math::abs(edge[component]) < 1.0 / 64.0) {
						return 0.0;
					}
					axis = component;
				}
			}
			if (axis == -1) {
				return 0.0;
			}
			edge_axes[i] = axis;
		}
		if (edge_axes[0] != edge_axes[1] && edge_axes[0] == edge_axes[2] && edge_axes[1] == edge_axes[3]) {
			return 128.0 * ROUNDING;
		}
	}
	// Arbitrary or degenerate polygons can produce projections outside the
	// vertex bounds with the existing closest-point routine.
	return 0.0;
}

void NavPolygonSpatialIndex3D::build(const NavMapIteration3D &p_iteration, uint32_t p_polygon_count) {
	GodotProfileExecutionZone("godot_navigation", "NavPolygonSpatialIndex3D::build");
	entries.reserve(p_polygon_count);

	uint32_t ordinal = 0;
	for (const Ref<NavRegionIteration3D> &region : p_iteration.region_iterations) {
		for (const Polygon &polygon : region->get_navmesh_polygons()) {
			const Entry entry{ &polygon, ordinal++ };
			if (polygon.vertices.size() < 3) {
				continue;
			}

			Bounds bounds;
			bounds.min = polygon.vertices[0];
			bounds.max = polygon.vertices[0];
			bool bounded = true;
			for (const Vector3 &vertex : polygon.vertices) {
				const double scale = Bounds::coordinate_scale(vertex);
				if (!vertex.is_finite() || scale > MAX_INDEX_COORDINATE) {
					bounded = false;
					break;
				}
				bounds.scale = MAX(bounds.scale, scale);
				for (int axis = 0; axis < 3; ++axis) {
					bounds.min[axis] = MIN(bounds.min[axis], vertex[axis]);
					bounds.max[axis] = MAX(bounds.max[axis], vertex[axis]);
				}
			}
			if (!bounded) {
				unbounded_entries.push_back(entry);
				continue;
			}

			bounds.projection_error_factor = _map_projection_error_factor(polygon);
			if (bounds.projection_error_factor == 0.0) {
				map_projection_fallback.push_back(entry);
			}
			const uint32_t enabled_layers = region->get_enabled() ? polygon.owner->get_navigation_layers() & region->get_navigation_layers() : 0;
			entries.push_back({ entry, bounds, enabled_layers });
		}
	}
	if (!entries.is_empty()) {
		_build_node(0, entries.size());
	}
}

void NavPolygonSpatialIndex3D::clear() {
	entries.clear();
	unbounded_entries.clear();
	map_projection_fallback.clear();
	nodes.clear();
}

uint32_t NavPolygonSpatialIndex3D::_build_node(uint32_t p_begin, uint32_t p_end) {
	const uint32_t node_index = nodes.size();
	Node node;
	node.bounds = entries[p_begin].bounds;
	node.begin = p_begin;
	node.end = p_end;
	for (uint32_t i = p_begin; i < p_end; ++i) {
		const IndexedEntry &entry = entries[i];
		node.bounds.merge(entry.bounds);
		node.enabled_layers |= entry.enabled_layers;
		node.has_map_projection |= entry.bounds.projection_error_factor != 0.0;
	}
	nodes.push_back(node);

	constexpr uint32_t leaf_size = 8;
	if (p_end - p_begin <= leaf_size) {
		return node_index;
	}

	struct CenterOrder {
		int axis = 0;
		bool operator()(const IndexedEntry &p_a, const IndexedEntry &p_b) const {
			const double a = double(p_a.bounds.min[axis]) + double(p_a.bounds.max[axis]);
			const double b = double(p_b.bounds.min[axis]) + double(p_b.bounds.max[axis]);
			return a != b ? a < b : p_a.entry.ordinal < p_b.entry.ordinal;
		}
	};
	const Vector3 extent = node.bounds.max - node.bounds.min;
	SortArray<IndexedEntry, CenterOrder> sort;
	sort.compare.axis = extent.max_axis_index();
	const uint32_t middle = p_begin + (p_end - p_begin) / 2;
	sort.nth_element(p_begin, p_end, middle, entries.ptr());

	const uint32_t left = _build_node(p_begin, middle);
	const uint32_t right = _build_node(middle, p_end);
	nodes[node_index].left = left;
	nodes[node_index].right = right;
	return node_index;
}
