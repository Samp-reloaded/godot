/**************************************************************************/
/*  renderer_interpolation.h                                              */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                    */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,     */
/* distribute, sublicense, and/or sell copies of the Software, and to      */
/* permit persons to whom the Software is furnished to do so, subject to   */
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
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE       */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                  */
/**************************************************************************/

#pragma once

#include "core/config/engine.h"

// The main thread may be simulating the next frame while the renderer consumes this one.
class RendererInterpolationFrame {
	inline static thread_local const double *frame_fraction = nullptr;
	const double *previous_fraction;

public:
	explicit RendererInterpolationFrame(const double *p_fraction) :
			previous_fraction(frame_fraction) {
		frame_fraction = p_fraction;
	}

	~RendererInterpolationFrame() {
		frame_fraction = previous_fraction;
	}

	RendererInterpolationFrame(const RendererInterpolationFrame &) = delete;
	RendererInterpolationFrame &operator=(const RendererInterpolationFrame &) = delete;

	static double get_fraction() {
		return frame_fraction ? *frame_fraction : Engine::get_singleton()->get_physics_interpolation_fraction();
	}
};
