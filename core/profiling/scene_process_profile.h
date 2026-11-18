/**************************************************************************/
/*  scene_process_profile.h                                               */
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
/* distribute, sublicense, and/or sell copies of the Software, and to      */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY    */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,    */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE        */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#ifdef GODOT_USE_PERFETTO
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"

#include <optional>

class Object;
class Resource;
class StringName;

// One bounded summary per script in this group's dispatch, independent of the detailed event budget.
class GodotSceneProcessProfile {
	friend class GodotManagedProcessProfile;

	struct CallbackStats {
		CharString script_path;
		uint64_t calls = 0;
		uint64_t total_usec = 0;
		uint64_t max_usec = 0;
	};

	struct Group {
		HashMap<uint64_t, CallbackStats> callbacks;
		CallbackStats overflow;
		const Object *target = nullptr;
		uint64_t capture_generation = 0;
		bool physics = false;
	};

	static thread_local GodotSceneProcessProfile *active;
	GodotSceneProcessProfile *previous = nullptr;
	std::optional<Group> group;

	CallbackStats *take_target(const Object *p_owner, const Resource &p_script, const StringName &p_method);

public:
	explicit GodotSceneProcessProfile(bool p_physics);
	~GodotSceneProcessProfile();

	void set_target(const Object *p_owner) {
		if (group) {
			group->target = p_owner;
		}
	}
};

class GodotManagedProcessProfile {
	GodotSceneProcessProfile::CallbackStats *stats = nullptr;
	uint64_t started_usec = 0;

public:
	GodotManagedProcessProfile(const Object *p_owner, const Resource &p_script, const StringName &p_method);
	~GodotManagedProcessProfile();
};

#define GodotProfileSceneProcess(m_physics) GodotSceneProcessProfile __godot_scene_process(m_physics)
#define GodotProfileSceneProcessTarget(m_owner) __godot_scene_process.set_target(m_owner)
#define GodotProfileManagedProcess(m_owner, m_script, m_method) GodotManagedProcessProfile __godot_managed_process(m_owner, m_script, m_method)
#else
#define GodotProfileSceneProcess(m_physics)
#define GodotProfileSceneProcessTarget(m_owner)
#define GodotProfileManagedProcess(m_owner, m_script, m_method)
#endif
