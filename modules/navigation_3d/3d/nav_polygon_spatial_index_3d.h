/**************************************************************************/
/*  nav_polygon_spatial_index_3d.h                                        */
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

#pragma once

#include "../nav_utils_3d.h"

#include <limits>

struct NavMapIteration3D;

// Each entry points into a region snapshot owned by the same map iteration.
class NavPolygonSpatialIndex3D {
public:
	struct Entry {
		const Nav3D::Polygon *polygon = nullptr;
		uint32_t ordinal = 0;
	};

private:
	static constexpr double ROUNDING = std::numeric_limits<real_t>::epsilon();
	static constexpr double MAX_INDEX_COORDINATE = 1048576.0;

	struct Bounds {
		Vector3 min;
		Vector3 max;
		double scale = 0.0;
		double projection_error_factor = 0.0;

		static double coordinate_scale(const Vector3 &p_point);
		void merge(const Bounds &p_other);
	};

	struct IndexedEntry {
		Entry entry;
		Bounds bounds;
		uint32_t enabled_layers = 0;
	};

	struct Node {
		Bounds bounds;
		uint32_t begin = 0;
		uint32_t end = 0;
		uint32_t left = UINT32_MAX;
		uint32_t right = UINT32_MAX;
		uint32_t enabled_layers = 0;
		bool has_map_projection = false;
	};

	LocalVector<IndexedEntry> entries;
	LocalVector<Entry> unbounded_entries;
	LocalVector<Entry> map_projection_fallback;
	LocalVector<Node> nodes;

	static double _map_projection_error_factor(const Nav3D::Polygon &p_polygon);
	uint32_t _build_node(uint32_t p_begin, uint32_t p_end);

	template <bool MapProjection>
	static _ALWAYS_INLINE_ double _distance_bound(const Bounds &p_bounds, const Vector3 &p_point, double p_scale) {
		if (p_scale > MAX_INDEX_COORDINATE) {
			return 0.0;
		}
		double gap = 0.0;
		for (int axis = 0; axis < 3; ++axis) {
			gap = MAX(gap, double(p_bounds.min[axis]) - double(p_point[axis]));
			gap = MAX(gap, double(p_point[axis]) - double(p_bounds.max[axis]));
		}
		// Face3 returns an affine combination with clamped weights, or
		// nonnegative weights whose rounded sum is less than the determinant.
		// Account for rounding of the weights and reconstruction.
		const double error_factor = MapProjection ? p_bounds.projection_error_factor : 64.0 * ROUNDING;
		const double lower_bound = MAX(0.0, gap - error_factor * (1.0 + p_scale + p_bounds.scale));
		// The largest axis gap is a lower bound on Euclidean distance. Round it
		// towards zero to allow for rounding in the original distance operation.
		const double distance = lower_bound * (1.0 - 16.0 * ROUNDING);
		return MapProjection ? distance * distance : distance;
	}

	template <bool MapProjection, typename Visitor>
	void _query(uint32_t p_node, const Vector3 &p_point, double p_scale, uint32_t p_layers, double p_bound, const real_t &p_limit, Visitor &p_visitor) const {
		const Node &node = nodes[p_node];
		if (p_bound > p_limit || (MapProjection ? !node.has_map_projection : (node.enabled_layers & p_layers) == 0)) {
			return;
		}
		if (node.left == UINT32_MAX) {
			for (uint32_t i = node.begin; i < node.end; ++i) {
				const IndexedEntry &entry = entries[i];
				if ((MapProjection ? entry.bounds.projection_error_factor != 0.0 : (entry.enabled_layers & p_layers) != 0) &&
						_distance_bound<MapProjection>(entry.bounds, p_point, p_scale) <= p_limit) {
					p_visitor(entry.entry);
				}
			}
			return;
		}
		const double left_bound = _distance_bound<MapProjection>(nodes[node.left].bounds, p_point, p_scale);
		const double right_bound = _distance_bound<MapProjection>(nodes[node.right].bounds, p_point, p_scale);
		if (left_bound <= right_bound) {
			_query<MapProjection>(node.left, p_point, p_scale, p_layers, left_bound, p_limit, p_visitor);
			_query<MapProjection>(node.right, p_point, p_scale, p_layers, right_bound, p_limit, p_visitor);
		} else {
			_query<MapProjection>(node.right, p_point, p_scale, p_layers, right_bound, p_limit, p_visitor);
			_query<MapProjection>(node.left, p_point, p_scale, p_layers, left_bound, p_limit, p_visitor);
		}
	}

public:
	void build(const NavMapIteration3D &p_iteration, uint32_t p_polygon_count);
	void clear();

	// The visitor may tighten the current limit. Map projection compares
	// squared distances; path endpoint projection compares linear distances.
	template <bool MapProjection, typename Visitor>
	void query(const Vector3 &p_point, uint32_t p_layers, const real_t &p_limit, Visitor &&p_visitor) const {
		for (const Entry &entry : unbounded_entries) {
			p_visitor(entry);
		}
		if constexpr (MapProjection) {
			for (const Entry &entry : map_projection_fallback) {
				p_visitor(entry);
			}
		}
		if (!nodes.is_empty()) {
			const double scale = p_point.is_finite() ? Bounds::coordinate_scale(p_point) : std::numeric_limits<double>::infinity();
			_query<MapProjection>(0, p_point, scale, p_layers, _distance_bound<MapProjection>(nodes[0].bounds, p_point, scale), p_limit, p_visitor);
		}
	}
};
