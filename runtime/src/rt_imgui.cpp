// rt_imgui.cpp - MKOD runtime: the Dear ImGui module behind std.imgui (MKOD 1.0.7).
//
// Dear ImGui (github.com/ocornut/imgui, MIT) is vendored in
// runtime/third_party/imgui and linked into the runtime, so a program that uses
// std.imgui installs nothing. This file holds the widgets, the style and the
// fonts; the platform backend (imgui_impl_win32) and the renderer backends
// (Direct3D 11, Direct3D 12, Vulkan, OpenGL 3) are attached to the std.gfx3d
// device by rt_gfx3d.cpp, which owns the GPU objects they draw with - see
// gfx3d_imgui.hpp.
//
// One context per program: `imgui.create(device)` creates the Dear ImGui context
// for a device and `close` releases it. The frame order is
//
//     device.begin(colour)          // starts the std.gfx3d frame
//     ... 3D draws ...
//     ui.new_frame()                // platform + renderer new frame, then NewFrame
//     ... windows and widgets ...
//     ui.render()                   // Render + the renderer backend, before present
//     device.end()                  // present
#include <cstring>
#include <string>
#include <vector>

#include "gfx3d_imgui.hpp"
#include "imgui.h"

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct UiContext {
    void* device = nullptr;
    ImGuiContext* ctx = nullptr;
    std::string error;
    bool frame = false;  // between new_frame() and render()
    // The glyph ranges of the fonts loaded with `font(path, size, true)`: the
    // atlas keeps the pointer, so the storage has to outlive the call.
    std::vector<std::vector<ImWchar>> ranges;
};

// Dear ImGui has one current context; std.imgui keeps one context alive at a
// time as well, so a second `create` before `close` is reported instead of
// silently taking the input of the first.
UiContext* g_ui = nullptr;

// The error of the last failed call, kept for the calls that have no context to
// put it in - `Context.create` returns an invalid context and `last_error()`
// still has to say why.
std::string g_lastError;

void setGlobalError(const std::string& message) {
    g_lastError = message;
    mk_rt_set_last_error(message.c_str());
}

UiContext* uiOf(void* handle) {
    UiContext* ui = static_cast<UiContext*>(handle);
    if (ui == nullptr || ui->ctx == nullptr) return nullptr;
    return ui;
}

const char* textOr(const char* text) {
    return text != nullptr ? text : "";
}

std::vector<std::string>& strings(void* pointer) {
    static std::vector<std::string> empty;
    return pointer != nullptr ? *static_cast<std::vector<std::string>*>(pointer) : empty;
}

std::vector<float>& floats(void* pointer) {
    static std::vector<float> empty;
    return pointer != nullptr ? *static_cast<std::vector<float>*>(pointer) : empty;
}

}  // namespace

extern "C" {

// --- the context ------------------------------------------------------------

void* mk_imgui_create(void* device) {
    if (device == nullptr) {
        setGlobalError("imgui: the device is not valid");
        return nullptr;
    }
    if (g_ui != nullptr) {
        setGlobalError("imgui: a context already exists - close() it before creating another");
        return nullptr;
    }
    UiContext* ui = new UiContext();
    ui->device = device;
    ui->ctx = ImGui::CreateContext();
    if (ui->ctx == nullptr) {
        delete ui;
        setGlobalError("imgui: the Dear ImGui context could not be created");
        return nullptr;
    }
    ImGuiIO& io = ImGui::GetIO();
    // No imgui.ini next to the program: a library must not leave files behind.
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // The window is in physical pixels once the process is DPI aware; the sizes
    // of the style follow the monitor the window was opened on.
    const bool hasWindow = mk_g3d_imgui_visible(device) != 0;
    const float dpiScale = hasWindow ? mk_g3d_imgui_dpi_scale(device) : 1.0f;
    // The built-in font is always the first one of the atlas, so `default_font`
    // has something to go back to after a TrueType file was loaded. Dear ImGui
    // 1.92.6 chooses between its pixel font and its scalable font with a
    // heuristic on the font scale, which is only known once the first frame has
    // started - so the atlas would hold the pixel font while the frame asks for
    // the scalable one (an IM_ASSERT_USER_ERROR at frame 2). Asking for the
    // variant that matches the DPI scale explicitly keeps the two in agreement.
    if (dpiScale > 1.0f) {
        io.Fonts->AddFontDefaultVector();
    } else {
        io.Fonts->AddFontDefaultBitmap();
    }
    std::string error;
    if (mk_g3d_imgui_attach(device, &error) == 0) {
        ImGui::DestroyContext(ui->ctx);
        delete ui;
        setGlobalError(error.empty() ? std::string("imgui: the backends could not start") : error);
        return nullptr;
    }
    if (!hasWindow) {
        // An invisible device has no user in front of it: tests and off-screen
        // renders must not depend on where the real mouse happens to be.
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    } else if (dpiScale > 0.0f && dpiScale != 1.0f) {
        ImGui::GetStyle().ScaleAllSizes(dpiScale);
    }
    ImGui::StyleColorsDark();
    g_lastError.clear();
    g_ui = ui;
    return ui;
}

void mk_imgui_destroy(void* handle) {
    UiContext* ui = static_cast<UiContext*>(handle);
    if (ui == nullptr) return;
    if (g_ui == ui) g_ui = nullptr;
    if (ui->frame) {
        ImGui::EndFrame();
        ui->frame = false;
    }
    mk_g3d_imgui_detach(ui->device);
    if (ui->ctx != nullptr) ImGui::DestroyContext(ui->ctx);
    delete ui;
}

int32_t mk_imgui_valid(void* handle) {
    return uiOf(handle) != nullptr ? 1 : 0;
}

void mk_imgui_last_error(void* handle, void* out) {
    if (out == nullptr) return;
    UiContext* ui = static_cast<UiContext*>(handle);
    if (ui == nullptr) {
        // No context yet (or one that failed to create): the reason is the last
        // failed call.
        *static_cast<std::string*>(out) = g_lastError;
        return;
    }
    *static_cast<std::string*>(out) = !ui->error.empty() ? ui->error : g_lastError;
}

// --- the frame --------------------------------------------------------------

// Starts a Dear ImGui frame inside the std.gfx3d frame of the device.
int32_t mk_imgui_new_frame(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    if (ui->frame) return 0;
    if (mk_g3d_imgui_new_frame(ui->device) == 0) {
        ui->error = "imgui: new_frame() needs a device with an attached context";
        return 0;
    }
    ImGuiIO& io = ImGui::GetIO();
    int32_t width = 0;
    int32_t height = 0;
    mk_g3d_imgui_window_size(ui->device, &width, &height);
    if (mk_g3d_imgui_visible(ui->device) == 0 || io.DisplaySize.x <= 0.0f ||
        io.DisplaySize.y <= 0.0f) {
        // An invisible device has no window to measure: the layout follows the
        // colour target, so every backend lays out the same way.
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    }
    if (io.DeltaTime <= 0.0f) io.DeltaTime = 1.0f / 60.0f;
    if (mk_g3d_imgui_visible(ui->device) != 0) {
        const float scale = mk_g3d_imgui_dpi_scale(ui->device);
        if (scale > 0.0f) ImGui::GetStyle().FontScaleDpi = scale;
    }
    ImGui::NewFrame();
    ui->frame = true;
    return 1;
}

// Ends the Dear ImGui frame and draws it into the target of the device. Call it
// after the last window is closed and before `device.end()` presents the frame.
int32_t mk_imgui_render(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || !ui->frame) return 0;
    ui->frame = false;
    ImGui::Render();
    if (mk_g3d_imgui_render(ui->device) == 0) {
        ui->error = "imgui: render() must be called between device.begin() and device.end()";
        return 0;
    }
    return 1;
}

// --- what the game has to know about the mouse and the keyboard -------------

int32_t mk_imgui_want_capture_mouse(void* handle) {
    UiContext* ui = uiOf(handle);
    return ui != nullptr && ImGui::GetIO().WantCaptureMouse ? 1 : 0;
}

int32_t mk_imgui_want_capture_keyboard(void* handle) {
    UiContext* ui = uiOf(handle);
    return ui != nullptr && ImGui::GetIO().WantCaptureKeyboard ? 1 : 0;
}

void mk_imgui_display_size(void* handle, int32_t* width, int32_t* height) {
    UiContext* ui = uiOf(handle);
    int32_t w = 0;
    int32_t h = 0;
    if (ui != nullptr) {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        if (size.x > 0.0f && size.y > 0.0f) {
            w = static_cast<int32_t>(size.x);
            h = static_cast<int32_t>(size.y);
        } else {
            // Before the first frame Dear ImGui has not measured anything yet:
            // report the size the next frame will use.
            mk_g3d_imgui_window_size(ui->device, &w, &h);
        }
    }
    if (width != nullptr) *width = w;
    if (height != nullptr) *height = h;
}

float mk_imgui_delta_time(void* handle) {
    UiContext* ui = uiOf(handle);
    return ui != nullptr ? ImGui::GetIO().DeltaTime : 0.0f;
}

float mk_imgui_framerate(void* handle) {
    UiContext* ui = uiOf(handle);
    return ui != nullptr ? ImGui::GetIO().Framerate : 0.0f;
}

void mk_imgui_mouse_pos(void* handle, float* x, float* y) {
    UiContext* ui = uiOf(handle);
    const ImVec2 pos = ui != nullptr ? ImGui::GetIO().MousePos : ImVec2(0.0f, 0.0f);
    if (x != nullptr) *x = pos.x;
    if (y != nullptr) *y = pos.y;
}

int32_t mk_imgui_mouse_down(void* handle, int32_t button) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || button < 0 || button > 2) return 0;
    return ImGui::GetIO().MouseDown[button] ? 1 : 0;
}

// The DPI scale of the device's window (1.0 for an invisible device).
float mk_imgui_dpi_scale(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 1.0f;
    return mk_g3d_imgui_visible(ui->device) != 0 ? mk_g3d_imgui_dpi_scale(ui->device) : 1.0f;
}

// --- windows ----------------------------------------------------------------
//
// Every Begin* that returns 0 is closed here, so a program only calls the
// matching End* when the Begin* returned true - the same shape Dear ImGui
// documents for BeginTabItem and TreeNode, made uniform for all of them.

int32_t mk_imgui_begin(void* handle, const char* title) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    if (ImGui::Begin(textOr(title))) return 1;
    ImGui::End();
    return 0;
}

int32_t mk_imgui_begin_open(void* handle, const char* title, int32_t* open) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    bool value = open != nullptr ? *open != 0 : true;
    const bool visible = ImGui::Begin(textOr(title), open != nullptr ? &value : nullptr);
    if (open != nullptr) *open = value ? 1 : 0;
    if (visible) return 1;
    ImGui::End();
    return 0;
}

// A window at a fixed place and size (the panel of a game), optionally with a
// close button.
int32_t mk_imgui_begin_at(void* handle, const char* title, float x, float y, float width,
                          float height, int32_t* open) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
    bool value = open != nullptr ? *open != 0 : true;
    const bool visible = ImGui::Begin(textOr(title), open != nullptr ? &value : nullptr);
    if (open != nullptr) *open = value ? 1 : 0;
    if (visible) return 1;
    ImGui::End();
    return 0;
}

void mk_imgui_end(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::End();
}

int32_t mk_imgui_begin_child(void* handle, const char* id, float width, float height) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    if (ImGui::BeginChild(textOr(id), ImVec2(width, height), ImGuiChildFlags_Borders)) return 1;
    ImGui::EndChild();
    return 0;
}

void mk_imgui_end_child(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndChild();
}

void mk_imgui_same_line(void* handle, float spacing) {
    if (uiOf(handle) == nullptr) return;
    if (spacing < 0.0f) {
        ImGui::SameLine();
    } else {
        ImGui::SameLine(spacing);
    }
}

void mk_imgui_new_line(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::NewLine();
}

void mk_imgui_separator(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::Separator();
}

void mk_imgui_spacing(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::Spacing();
}

void mk_imgui_indent(void* handle, float width) {
    if (uiOf(handle) != nullptr) ImGui::Indent(width);
}

void mk_imgui_unindent(void* handle, float width) {
    if (uiOf(handle) != nullptr) ImGui::Unindent(width);
}

// --- columns, tables, tabs and trees ----------------------------------------

void mk_imgui_columns(void* handle, int32_t count, const char* id) {
    if (uiOf(handle) == nullptr) return;
    ImGui::Columns(count, id != nullptr && id[0] != '\0' ? id : nullptr, count > 1);
}

void mk_imgui_next_column(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::NextColumn();
}

void mk_imgui_end_columns(void* handle) {
    // The old Columns() API is closed by asking for one column again.
    if (uiOf(handle) != nullptr) ImGui::Columns(1);
}

int32_t mk_imgui_begin_table(void* handle, const char* id, int32_t columns) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    const int32_t count = columns > 0 ? columns : 1;
    if (ImGui::BeginTable(textOr(id), count)) return 1;
    ImGui::EndTable();
    return 0;
}

void mk_imgui_table_setup_column(void* handle, const char* label) {
    if (uiOf(handle) != nullptr) ImGui::TableSetupColumn(textOr(label));
}

void mk_imgui_table_headers_row(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::TableHeadersRow();
}

void mk_imgui_table_next_row(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::TableNextRow();
}

void mk_imgui_table_next_column(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::TableNextColumn();
}

void mk_imgui_end_table(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndTable();
}

int32_t mk_imgui_begin_tab_bar(void* handle, const char* id) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    if (ImGui::BeginTabBar(textOr(id))) return 1;
    ImGui::EndTabBar();
    return 0;
}

int32_t mk_imgui_begin_tab_item(void* handle, const char* label) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::BeginTabItem(textOr(label)) ? 1 : 0;
}

void mk_imgui_end_tab_item(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndTabItem();
}

void mk_imgui_end_tab_bar(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndTabBar();
}

int32_t mk_imgui_tree_node(void* handle, const char* label) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::TreeNode(textOr(label)) ? 1 : 0;
}

int32_t mk_imgui_tree_node_open(void* handle, const char* label, int32_t open) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    const ImGuiTreeNodeFlags flags = open != 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    return ImGui::TreeNodeEx(textOr(label), flags) ? 1 : 0;
}

void mk_imgui_tree_pop(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::TreePop();
}

// --- menu bar, menus, popups and tooltips -----------------------------------

int32_t mk_imgui_begin_menu_bar(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    // A menu bar that does not open has nothing to close: Dear ImGui would
    // report EndMenuBar() in the wrong window.
    return ImGui::BeginMenuBar() ? 1 : 0;
}

void mk_imgui_end_menu_bar(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndMenuBar();
}

int32_t mk_imgui_begin_menu(void* handle, const char* label) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::BeginMenu(textOr(label)) ? 1 : 0;
}

void mk_imgui_end_menu(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndMenu();
}

int32_t mk_imgui_menu_item(void* handle, const char* label, const char* shortcut, int32_t* selected,
                           int32_t enabled) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    bool value = selected != nullptr ? *selected != 0 : false;
    const bool picked = ImGui::MenuItem(textOr(label),
                                       shortcut != nullptr && shortcut[0] != '\0' ? shortcut : nullptr,
                                       selected != nullptr ? &value : nullptr, enabled != 0);
    if (selected != nullptr) *selected = value ? 1 : 0;
    return picked ? 1 : 0;
}

void mk_imgui_open_popup(void* handle, const char* id) {
    if (uiOf(handle) != nullptr) ImGui::OpenPopup(textOr(id));
}

int32_t mk_imgui_begin_popup(void* handle, const char* id) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::BeginPopup(textOr(id)) ? 1 : 0;
}

void mk_imgui_end_popup(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndPopup();
}

int32_t mk_imgui_begin_tooltip(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    ImGui::BeginTooltip();
    return 1;
}

void mk_imgui_end_tooltip(void* handle) {
    if (uiOf(handle) != nullptr) ImGui::EndTooltip();
}

int32_t mk_imgui_selectable(void* handle, const char* label, int32_t selected) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::Selectable(textOr(label), selected != 0) ? 1 : 0;
}

// --- text and buttons -------------------------------------------------------

void mk_imgui_text(void* handle, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::TextUnformatted(textOr(text));
}

void mk_imgui_text_colored(void* handle, float r, float g, float b, float a, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::TextColored(ImVec4(r, g, b, a), "%s", textOr(text));
}

void mk_imgui_text_wrapped(void* handle, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::TextWrapped("%s", textOr(text));
}

void mk_imgui_bullet_text(void* handle, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::BulletText("%s", textOr(text));
}

void mk_imgui_label_text(void* handle, const char* label, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::LabelText(textOr(label), "%s", textOr(text));
}

void mk_imgui_separator_text(void* handle, const char* text) {
    if (uiOf(handle) != nullptr) ImGui::SeparatorText(textOr(text));
}

int32_t mk_imgui_button(void* handle, const char* label) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::Button(textOr(label)) ? 1 : 0;
}

int32_t mk_imgui_small_button(void* handle, const char* label) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::SmallButton(textOr(label)) ? 1 : 0;
}

int32_t mk_imgui_button_size(void* handle, const char* label, float width, float height) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    return ImGui::Button(textOr(label), ImVec2(width, height)) ? 1 : 0;
}

// --- checkboxes, radio buttons, sliders and drag fields ---------------------

int32_t mk_imgui_checkbox(void* handle, const char* label, int32_t* value) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    bool on = *value != 0;
    const bool changed = ImGui::Checkbox(textOr(label), &on);
    *value = on ? 1 : 0;
    return changed ? 1 : 0;
}

int32_t mk_imgui_radio(void* handle, const char* label, int32_t* value, int32_t option) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::RadioButton(textOr(label), value, option) ? 1 : 0;
}

int32_t mk_imgui_slider_i32(void* handle, const char* label, int32_t* value, int32_t low,
                            int32_t high) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::SliderInt(textOr(label), value, low, high) ? 1 : 0;
}

int32_t mk_imgui_slider_f32(void* handle, const char* label, float* value, float low, float high) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::SliderFloat(textOr(label), value, low, high) ? 1 : 0;
}

int32_t mk_imgui_drag_i32(void* handle, const char* label, int32_t* value, float speed) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::DragInt(textOr(label), value, speed) ? 1 : 0;
}

int32_t mk_imgui_drag_f32(void* handle, const char* label, float* value, float speed) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::DragFloat(textOr(label), value, speed) ? 1 : 0;
}

int32_t mk_imgui_input_i32(void* handle, const char* label, int32_t* value) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::InputInt(textOr(label), value) ? 1 : 0;
}

int32_t mk_imgui_input_f32(void* handle, const char* label, float* value) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || value == nullptr) return 0;
    return ImGui::InputFloat(textOr(label), value) ? 1 : 0;
}

// Text input: the value of the MKOD string is copied into a buffer Dear ImGui
// can edit and copied back afterwards, so nothing points into a temporary.
int32_t mk_imgui_input_text(void* handle, const char* label, void* text) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || text == nullptr) return 0;
    std::string& value = *static_cast<std::string*>(text);
    char buffer[512];
    const size_t length = value.size() < sizeof(buffer) - 1 ? value.size() : sizeof(buffer) - 1;
    std::memcpy(buffer, value.data(), length);
    buffer[length] = '\0';
    const bool changed = ImGui::InputText(textOr(label), buffer, sizeof(buffer));
    value.assign(buffer);
    return changed ? 1 : 0;
}

// --- combo, list box, colours, progress bar, images and plots ---------------

int32_t mk_imgui_combo(void* handle, const char* label, int32_t* index, void* items) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || index == nullptr) return 0;
    std::vector<std::string>& list = strings(items);
    std::vector<const char*> pointers;
    pointers.reserve(list.size());
    for (const std::string& item : list) pointers.push_back(item.c_str());
    if (pointers.empty()) return 0;
    return ImGui::Combo(textOr(label), index, pointers.data(),
                        static_cast<int>(pointers.size()))
               ? 1
               : 0;
}

int32_t mk_imgui_listbox(void* handle, const char* label, int32_t* index, void* items,
                         int32_t height) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || index == nullptr) return 0;
    std::vector<std::string>& list = strings(items);
    std::vector<const char*> pointers;
    pointers.reserve(list.size());
    for (const std::string& item : list) pointers.push_back(item.c_str());
    if (pointers.empty()) return 0;
    return ImGui::ListBox(textOr(label), index, pointers.data(),
                          static_cast<int>(pointers.size()), height)
               ? 1
               : 0;
}

// Colours are passed as a `[f32]` of four numbers (red, green, blue, alpha).
int32_t mk_imgui_color_edit(void* handle, const char* label, void* rgba) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || rgba == nullptr) return 0;
    std::vector<float>& color = floats(rgba);
    if (color.size() < 4) return 0;
    return ImGui::ColorEdit4(textOr(label), color.data()) ? 1 : 0;
}

int32_t mk_imgui_color_picker(void* handle, const char* label, void* rgba) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || rgba == nullptr) return 0;
    std::vector<float>& color = floats(rgba);
    if (color.size() < 4) return 0;
    return ImGui::ColorPicker4(textOr(label), color.data()) ? 1 : 0;
}

void mk_imgui_progress_bar(void* handle, float fraction, float width, float height,
                           const char* overlay) {
    if (uiOf(handle) == nullptr) return;
    ImGui::ProgressBar(fraction, ImVec2(width, height),
                       overlay != nullptr && overlay[0] != '\0' ? overlay : nullptr);
}

// An image is a std.gfx3d texture drawn by the same renderer the scene uses.
int32_t mk_imgui_image(void* handle, void* texture, float width, float height) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || texture == nullptr) return 0;
    const uint64_t id = mk_g3d_imgui_texture_id(ui->device, texture);
    if (id == 0) {
        ui->error = "imgui: the texture cannot be drawn by the attached backend";
        return 0;
    }
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(id)), ImVec2(width, height));
    return 1;
}

int32_t mk_imgui_image_uv(void* handle, void* texture, float width, float height, float u0, float v0,
                          float u1, float v1) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || texture == nullptr) return 0;
    const uint64_t id = mk_g3d_imgui_texture_id(ui->device, texture);
    if (id == 0) {
        ui->error = "imgui: the texture cannot be drawn by the attached backend";
        return 0;
    }
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(id)), ImVec2(width, height), ImVec2(u0, v0),
                 ImVec2(u1, v1));
    return 1;
}

void mk_imgui_plot_lines(void* handle, const char* label, void* values, int32_t count,
                         const char* overlay) {
    if (uiOf(handle) == nullptr) return;
    std::vector<float>& data = floats(values);
    const int32_t size = count < static_cast<int32_t>(data.size()) ? count
                                                                   : static_cast<int32_t>(data.size());
    if (size <= 0) return;
    ImGui::PlotLines(textOr(label), data.data(), static_cast<int>(size), 0,
                     overlay != nullptr && overlay[0] != '\0' ? overlay : nullptr);
}

void mk_imgui_plot_histogram(void* handle, const char* label, void* values, int32_t count,
                             const char* overlay) {
    if (uiOf(handle) == nullptr) return;
    std::vector<float>& data = floats(values);
    const int32_t size = count < static_cast<int32_t>(data.size()) ? count
                                                                   : static_cast<int32_t>(data.size());
    if (size <= 0) return;
    ImGui::PlotHistogram(textOr(label), data.data(), static_cast<int>(size), 0,
                         overlay != nullptr && overlay[0] != '\0' ? overlay : nullptr);
}

// --- style ------------------------------------------------------------------

void mk_imgui_style_dark(void* handle) {
    if (uiOf(handle) == nullptr) return;
    ImGui::StyleColorsDark();
}

void mk_imgui_style_light(void* handle) {
    if (uiOf(handle) == nullptr) return;
    ImGui::StyleColorsLight();
}

// A colour index of the theme is valid when ImGuiCol_* has a name for it.
static bool validColor(int32_t index) {
    return index >= 0 && index < ImGuiCol_COUNT;
}

void mk_imgui_push_color(void* handle, int32_t index, float r, float g, float b, float a) {
    if (uiOf(handle) == nullptr || !validColor(index)) return;
    ImGui::PushStyleColor(static_cast<ImGuiCol>(index), ImVec4(r, g, b, a));
}

void mk_imgui_pop_color(void* handle, int32_t count) {
    if (uiOf(handle) == nullptr || count <= 0) return;
    ImGui::PopStyleColor(count);
}

void mk_imgui_set_style_color(void* handle, int32_t index, float r, float g, float b, float a) {
    if (uiOf(handle) == nullptr || !validColor(index)) return;
    ImGui::GetStyle().Colors[index] = ImVec4(r, g, b, a);
}

void mk_imgui_get_style_color(void* handle, int32_t index, void* rgba) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || rgba == nullptr) return;
    std::vector<float>& color = floats(rgba);
    if (color.size() < 4) return;
    const ImVec4 value =
        validColor(index) ? ImGui::GetStyle().Colors[index] : ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    color[0] = value.x;
    color[1] = value.y;
    color[2] = value.z;
    color[3] = value.w;
}

void mk_imgui_push_var(void* handle, int32_t index, float value) {
    if (uiOf(handle) == nullptr || index < 0 || index >= ImGuiStyleVar_COUNT) return;
    ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(index), value);
}

void mk_imgui_push_var_vec2(void* handle, int32_t index, float x, float y) {
    if (uiOf(handle) == nullptr || index < 0 || index >= ImGuiStyleVar_COUNT) return;
    ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(index), ImVec2(x, y));
}

void mk_imgui_pop_var(void* handle, int32_t count) {
    if (uiOf(handle) == nullptr || count <= 0) return;
    ImGui::PopStyleVar(count);
}

void mk_imgui_set_style_var(void* handle, int32_t index, float value) {
    if (uiOf(handle) == nullptr) return;
    ImGuiStyle& style = ImGui::GetStyle();
    switch (static_cast<ImGuiStyleVar>(index)) {
        case ImGuiStyleVar_Alpha: style.Alpha = value; break;
        case ImGuiStyleVar_DisabledAlpha: style.DisabledAlpha = value; break;
        case ImGuiStyleVar_WindowRounding: style.WindowRounding = value; break;
        case ImGuiStyleVar_WindowBorderSize: style.WindowBorderSize = value; break;
        case ImGuiStyleVar_ChildRounding: style.ChildRounding = value; break;
        case ImGuiStyleVar_ChildBorderSize: style.ChildBorderSize = value; break;
        case ImGuiStyleVar_PopupRounding: style.PopupRounding = value; break;
        case ImGuiStyleVar_PopupBorderSize: style.PopupBorderSize = value; break;
        case ImGuiStyleVar_FrameRounding: style.FrameRounding = value; break;
        case ImGuiStyleVar_FrameBorderSize: style.FrameBorderSize = value; break;
        case ImGuiStyleVar_IndentSpacing: style.IndentSpacing = value; break;
        case ImGuiStyleVar_ScrollbarSize: style.ScrollbarSize = value; break;
        case ImGuiStyleVar_ScrollbarRounding: style.ScrollbarRounding = value; break;
        case ImGuiStyleVar_GrabMinSize: style.GrabMinSize = value; break;
        case ImGuiStyleVar_GrabRounding: style.GrabRounding = value; break;
        case ImGuiStyleVar_TabRounding: style.TabRounding = value; break;
        case ImGuiStyleVar_TabBorderSize: style.TabBorderSize = value; break;
        default: break;
    }
}

// --- fonts ------------------------------------------------------------------

void mk_imgui_set_font_scale(void* handle, float scale) {
    if (uiOf(handle) == nullptr || scale <= 0.0f) return;
    ImGui::GetStyle().FontScaleMain = scale;
}

float mk_imgui_font_scale(void* handle) {
    return uiOf(handle) != nullptr ? ImGui::GetStyle().FontScaleMain : 1.0f;
}

// Loads a TrueType font from a file and makes it the font of the following
// widgets. `cyrillic` adds the Cyrillic block (U+0400..U+04FF) and the
// typographic dashes and quotes to the ranges Dear ImGui uses by default.
int32_t mk_imgui_load_font(void* handle, const char* path, float size, int32_t cyrillic) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || path == nullptr || path[0] == '\0') return 0;
    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = nullptr;
    const float pixels = size > 0.0f ? size : 16.0f;
    if (cyrillic != 0) {
        static const ImWchar kExtra[] = {0x0400, 0x045F, 0x0490, 0x0491, 0x2010, 0x2027, 0};
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
        builder.AddRanges(kExtra);
        ImVector<ImWchar> built;
        builder.BuildRanges(&built);
        ui->ranges.emplace_back(built.Data, built.Data + built.Size);
        font = io.Fonts->AddFontFromFileTTF(path, pixels, nullptr, ui->ranges.back().data());
    } else {
        font = io.Fonts->AddFontFromFileTTF(path, pixels);
    }
    if (font == nullptr) {
        ui->error = std::string("imgui: the font could not be loaded: ") + path;
        return 0;
    }
    io.FontDefault = font;
    return 1;
}

// Goes back to the built-in font of Dear ImGui - the first font of the atlas,
// added when the context was created.
int32_t mk_imgui_default_font(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr) return 0;
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts->Fonts.Size == 0) io.Fonts->AddFontDefault();
    io.FontDefault = io.Fonts->Fonts[0];
    return 1;
}

// The height of the current font in pixels - the size a widget's text takes.
float mk_imgui_font_size(void* handle) {
    UiContext* ui = uiOf(handle);
    if (ui == nullptr || ImGui::GetCurrentContext() == nullptr) return 0.0f;
    return ImGui::GetFontSize();
}

}  // extern "C"

// rt_gfx3d.cpp calls this just before the backend of a device is shut down, so
// the Dear ImGui context attached to it is released with it.
extern "C" void mk_imgui_device_closing(void* device) {
    if (g_ui != nullptr && g_ui->device == device) mk_imgui_destroy(g_ui);
}
