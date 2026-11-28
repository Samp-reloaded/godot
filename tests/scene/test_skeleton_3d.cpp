/**************************************************************************/
/*  test_skeleton_3d.cpp                                                  */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_skeleton_3d)

#ifndef _3D_DISABLED

#include "scene/3d/skeleton_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"

namespace TestSkeleton3D {

TEST_CASE("[Skeleton3D] Test per-bone meta") {
	Skeleton3D *skeleton = memnew(Skeleton3D);
	skeleton->add_bone("root");
	skeleton->set_bone_rest(0, Transform3D());

	// Adding meta to bone.
	skeleton->set_bone_meta(0, "key1", "value1");
	skeleton->set_bone_meta(0, "key2", 12345);
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key1") == "value1", "Bone meta missing.");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key2") == Variant(12345), "Bone meta missing.");

	// Rename bone and check if meta persists.
	skeleton->set_bone_name(0, "renamed_root");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key1") == "value1", "Bone meta missing.");
	CHECK_MESSAGE(skeleton->get_bone_meta(0, "key2") == Variant(12345), "Bone meta missing.");

	// Retrieve list of keys.
	List<StringName> keys;
	skeleton->get_bone_meta_list(0, &keys);
	CHECK_MESSAGE(keys.size() == 2, "Wrong number of bone meta keys.");
	CHECK_MESSAGE(keys.find("key1"), "key1 not found in bone meta list");
	CHECK_MESSAGE(keys.find("key2"), "key2 not found in bone meta list");

	// Removing meta.
	skeleton->set_bone_meta(0, "key1", Variant());
	skeleton->set_bone_meta(0, "key2", Variant());
	CHECK_MESSAGE(!skeleton->has_bone_meta(0, "key1"), "Bone meta key1 should be deleted.");
	CHECK_MESSAGE(!skeleton->has_bone_meta(0, "key2"), "Bone meta key2 should be deleted.");
	List<StringName> should_be_empty_keys;
	skeleton->get_bone_meta_list(0, &should_be_empty_keys);
	CHECK_MESSAGE(should_be_empty_keys.size() == 0, "Wrong number of bone meta keys.");

	// Deleting non-existing key should succeed.
	skeleton->set_bone_meta(0, "non-existing-key", Variant());
	memdelete(skeleton);
}

TEST_CASE("[Skeleton3D] Rig version tracks local rests and topology") {
	Skeleton3D *skeleton = memnew(Skeleton3D);
	const uint64_t empty_version = skeleton->get_bone_rig_version();
	skeleton->add_bone("root");
	const uint64_t added_version = skeleton->get_bone_rig_version();
	CHECK(added_version > empty_version);

	skeleton->set_bone_pose_position(0, Vector3(1, 2, 3));
	skeleton->set_bone_enabled(0, false);
	CHECK(skeleton->get_bone_rig_version() == added_version);

	const uint64_t original_topology = skeleton->get_bone_topology_version();
	const Transform3D edited_rest(Basis(), Vector3(real_t(0.000001), 0, 0));
	skeleton->set_bone_rest(0, edited_rest);
	const uint64_t edited_version = skeleton->get_bone_rig_version();
	CHECK(edited_version > added_version);
	CHECK(skeleton->get_bone_topology_version() == original_topology);
	skeleton->set_bone_rest(0, edited_rest);
	CHECK(skeleton->get_bone_rig_version() == edited_version);

	skeleton->add_bone("child");
	const uint64_t child_version = skeleton->get_bone_rig_version();
	skeleton->set_bone_parent(1, 0);
	const uint64_t parented_version = skeleton->get_bone_rig_version();
	CHECK(parented_version > child_version);
	skeleton->set_bone_name(1, "renamed_child");
	const uint64_t renamed_version = skeleton->get_bone_rig_version();
	CHECK(renamed_version > parented_version);
	skeleton->localize_rests();
	const uint64_t localized_version = skeleton->get_bone_rig_version();
	CHECK(localized_version > renamed_version);
	skeleton->unparent_bone_and_rest(1);
	const uint64_t unparented_version = skeleton->get_bone_rig_version();
	CHECK(unparented_version > localized_version);
	skeleton->clear_bones();
	CHECK(skeleton->get_bone_rig_version() > unparented_version);

	memdelete(skeleton);
}

#ifndef REAL_T_IS_DOUBLE
TEST_CASE("[SceneTree][Skeleton3D] Batch TRS preserves local poses and invalidates global poses") {
	Skeleton3D *skeleton = memnew(Skeleton3D);
	CHECK(skeleton->set_bone_poses_trs(PackedFloat32Array()));
	CHECK(skeleton->get_bone_poses_trs().is_empty());

	skeleton->add_bone("root");
	skeleton->add_bone("child");
	skeleton->set_bone_parent(1, 0);
	skeleton->set_bone_rest(1, Transform3D(Basis(), Vector3(0, 2, 0)));
	skeleton->set_bone_enabled(1, false);
	SceneTree::get_singleton()->get_root()->add_child(skeleton);
	CHECK(skeleton->get_bone_global_pose(1).origin == Vector3(0, 2, 0));

	PackedFloat32Array pose = {
		3, 4, 5, 0, 0, 0, 1, 1, 1, 1,
		8, 9, 10, 0, 0, 0, 2, -2, 3, 4,
	};
	CHECK(skeleton->set_bone_poses_trs(pose));
	CHECK(skeleton->get_bone_poses_trs() == pose);
	CHECK_FALSE(skeleton->is_bone_enabled(1));
	CHECK(skeleton->get_bone_global_pose(1).origin == Vector3(3, 6, 5));

	PackedFloat32Array incomplete_pose = pose;
	incomplete_pose.write[0] = 99;
	incomplete_pose.resize(incomplete_pose.size() - 1);
	CHECK_FALSE(skeleton->set_bone_poses_trs(incomplete_pose));
	CHECK(skeleton->get_bone_poses_trs() == pose);

	const PackedFloat32Array incoming = {
		0, 0, 0, 0, 0, 0, -1, 1, 1, 1,
		2, 3, 4, 0, 0, 0, -1, 2, 1, 2,
	};
	CHECK_FALSE(skeleton->blend_bone_poses_trs(incomplete_pose, 0.5f));
	CHECK_FALSE(skeleton->blend_bone_poses_trs(incoming, 1.01f));
	CHECK(skeleton->get_bone_poses_trs() == pose);
	CHECK(skeleton->blend_bone_poses_trs(incoming, 0.5f));
	CHECK(skeleton->get_bone_pose_position(0) == Vector3(1.5f, 2.0f, 2.5f));
	CHECK(skeleton->get_bone_pose_rotation(0) == Quaternion(0, 0, 0, -1));
	CHECK(skeleton->get_bone_pose_scale(1) == Vector3(0, 2, 3));
	CHECK_FALSE(skeleton->is_bone_enabled(1));
	CHECK(skeleton->get_bone_global_pose(1).origin == Vector3(1.5f, 4.0f, 2.5f));

	memdelete(skeleton);
}
#endif

} // namespace TestSkeleton3D

#endif // _3D_DISABLED
