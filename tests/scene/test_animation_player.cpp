/**************************************************************************/
/*  test_animation_player.cpp                                             */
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

TEST_FORCE_LINK(test_animation_player)

#include "scene/animation/animation_player.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "scene/resources/animation.h"

namespace TestAnimationPlayer {

TEST_CASE("[AnimationPlayer] get & set default_blend_time") {
	AnimationPlayer *animation_player = memnew(AnimationPlayer);
	animation_player->set_default_blend_time(4.0);

	CHECK(animation_player->get_default_blend_time() == doctest::Approx(4.0f));
	memdelete(animation_player);
}

TEST_CASE("[AnimationPlayer] get & set blend_time") {
	String anim1 = "animation1";
	String anim2 = "animation2";
	const Ref<Animation> animation1 = memnew(Animation);
	const Ref<Animation> animation2 = memnew(Animation);
	const Ref<AnimationLibrary> animation_library = memnew(AnimationLibrary);
	animation_library->add_animation(anim1, animation1);
	animation_library->add_animation(anim2, animation2);

	AnimationPlayer *animation_player = memnew(AnimationPlayer);
	animation_player->add_animation_library("", animation_library);

	animation_player->set_blend_time(anim1, anim2, 4.0);
	CHECK(animation_player->get_blend_time(anim1, anim2) == doctest::Approx(4.0f));
	memdelete(animation_player);
}

TEST_CASE("[SceneTree][AnimationPlayer] Changes to clips during playback blending") {
	Node *target = memnew(Node);
	AnimationPlayer *player = memnew(AnimationPlayer);
	target->add_child(player);
	SceneTree::get_singleton()->get_root()->add_child(target);
	player->set_deterministic(true);
	player->set_callback_mode_process(AnimationMixer::ANIMATION_CALLBACK_MODE_PROCESS_MANUAL);

	const auto make_animation = [](int p_priority) {
		const Ref<Animation> animation = memnew(Animation);
		const int track = animation->add_track(Animation::TYPE_VALUE);
		animation->track_set_path(track, NodePath(".:process_priority"));
		animation->track_insert_key(track, 0.0, p_priority);
		return animation;
	};
	const Ref<AnimationLibrary> library = memnew(AnimationLibrary);
	library->add_animation("outgoing", make_animation(0));
	library->add_animation("incoming", make_animation(100));
	player->add_animation_library("", library);
	player->play("outgoing");
	player->advance(0.0);
	player->play("incoming", 0.5);
	player->advance(0.1);
	SIGNAL_WATCH(player, "animation_finished");

	SUBCASE("Removing the outgoing clip restores the full incoming weight") {
		library->remove_animation("outgoing");
		player->advance(0.1);
		CHECK(target->get_process_priority() == 100);
		CHECK(player->get_current_animation() == StringName("incoming"));
		CHECK_FALSE(player->has_animation("outgoing"));
	}

	SUBCASE("Replacing an outgoing clip does not blend the unrelated new resource") {
		library->add_animation("outgoing", make_animation(200));
		player->advance(0.1);
		CHECK(target->get_process_priority() == 100);
		CHECK(player->get_current_animation() == StringName("incoming"));
	}

	SUBCASE("Renaming keeps the outgoing resource and current playback") {
		library->rename_animation("outgoing", "renamed_outgoing");
		library->rename_animation("incoming", "renamed_incoming");
		player->advance(0.1);
		CHECK(target->get_process_priority() < 100);
		CHECK(player->get_current_animation() == StringName("renamed_incoming"));
	}

	SUBCASE("Removing the current clip stops playback without completing it") {
		library->remove_animation("incoming");
		player->advance(0.1);
		CHECK_FALSE(player->is_playing());
		CHECK_FALSE(player->has_animation("incoming"));
	}

	SIGNAL_CHECK_FALSE("animation_finished");
	memdelete(target);
}

} // namespace TestAnimationPlayer
