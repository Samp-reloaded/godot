/**************************************************************************/
/*  register_types.cpp                                                   */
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

#include "register_types.h"

#include "samp_profiler.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

void register_samp_model_save_view();
#if !defined(NAVIGATION_3D_DISABLED) && !defined(PHYSICS_3D_DISABLED)
void register_samp_static_navigation_geometry();
#endif

namespace {
SampProfiler *samp_profiler = nullptr;
}

void initialize_samp_profiler_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SERVERS) {
		return;
	}
	// Keep the singleton callable through Object without requiring a generated
	// SampProfiler wrapper in the stock GodotSharp assembly. Mono resolves an
	// internal class to its nearest exposed base for the managed instance binding.
	register_samp_model_save_view();
#if !defined(NAVIGATION_3D_DISABLED) && !defined(PHYSICS_3D_DISABLED)
	register_samp_static_navigation_geometry();
#endif
	GDREGISTER_INTERNAL_CLASS(SampProfiler);
	samp_profiler = memnew(SampProfiler);
	Engine::get_singleton()->add_singleton(Engine::Singleton("SampProfiler", samp_profiler));
}

void uninitialize_samp_profiler_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SERVERS) {
		return;
	}
	Engine::get_singleton()->remove_singleton("SampProfiler");
	memdelete(samp_profiler);
	samp_profiler = nullptr;
}
