// gfx3d_imgui.hpp - the internal bridge between std.imgui (rt_imgui.cpp) and
// the std.gfx3d backends (rt_gfx3d.cpp) - MKOD 1.0.7.
//
// Dear ImGui draws through the very same Direct3D 11, Direct3D 12, Vulkan and
// OpenGL objects the 3D device renders with, so the renderer backend is
// initialised and called from rt_gfx3d.cpp, where those objects live. This
// header is private to the runtime: it is not installed and std/imgui.mkod
// does not declare any of it.
//
// The order of a frame is:
//
//     device.begin(colour)            // the frame starts
//     ... 3D draws ...
//     imgui.new_frame()               // mk_g3d_imgui_new_frame + ImGui::NewFrame
//     ... windows and widgets ...
//     imgui.render()                  // ImGui::Render + mk_g3d_imgui_render
//     device.end()                    // present
#pragma once

#include <cstdint>

extern "C" {

// Attaches Dear ImGui to a gfx3d device: the Win32 platform backend for the
// device's window and the renderer backend of the device's backend. Returns 1
// on success, 0 on failure and leaves a message in `error` (a std::string*).
int32_t mk_g3d_imgui_attach(void* device, void* error);
void mk_g3d_imgui_detach(void* device);

// Runs the platform and renderer "new frame" hooks of the attached backends
// (input, window size, DPI, deferred device objects). 1 when attached.
int32_t mk_g3d_imgui_new_frame(void* device);

// Draws the ImGui draw data into the device's current target. Valid between
// device.begin() and device.end() only.
int32_t mk_g3d_imgui_render(void* device);

// The client size of the device's window in pixels (0 for an invalid device).
void mk_g3d_imgui_window_size(void* device, int32_t* width, int32_t* height);

// True while the device shows a window.
int32_t mk_g3d_imgui_visible(void* device);

// The DPI scale of the device's window (1.0 when it has none).
float mk_g3d_imgui_dpi_scale(void* device);

// The ImTextureID of a std.gfx3d texture on the attached backend (0 when the
// texture is not uploaded or the backend cannot show it).
uint64_t mk_g3d_imgui_texture_id(void* device, void* texture);

}  // extern "C"

// Implemented in rt_imgui.cpp: called by rt_gfx3d.cpp just before the backend
// of a device is shut down, so the ImGui context that was attached to it is
// released with it (calling device.close() without ui.close() leaks nothing).
extern "C" void mk_imgui_device_closing(void* device);
