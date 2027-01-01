// rt_gfx3d.cpp - MKOD runtime: the 3D pipeline behind std.gfx3d (MKOD 1.0.7).
//
// One API, four backends, tried in this order: Direct3D 11, Direct3D 12,
// Vulkan, OpenGL. Every backend renders the same scene into an offscreen colour
// target with a depth buffer; a visible window shows the result (a swap chain
// for Direct3D 11/12 and Vulkan, an FBO blit for OpenGL) and `mk_g3d_read_pixel`
// reads the target back on the CPU - that is what the tests compare, so the four
// backends are checked against the same numbers.
//
// On a laptop with two GPUs the backends pick the discrete one (`g3d.use_gpu`,
// or MKOD_GPU, selects another), so a program renders on the fast adapter
// without being told which one that is.
//
// The shaders are runtime/src/gfx3d_shaders.hpp: the single HLSL source
// tools/shader/scene.hlsl translated at build time into DXBC (D3DCompile in
// d3dcompiler_47.dll), SPIR-V (dxc) and GLSL 330 (spirv-cross) by
// tools/shader/translate_shaders.ps1.
//
// Vulkan and OpenGL are loaded at run time (vulkan-1.dll, opengl32.dll), so a
// machine without them simply reports the backend as unavailable and falls back
// to Direct3D 11.
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wincodec.h>
#include <gl/GL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "gfx3d_imgui.hpp"
#include "gfx3d_shaders.hpp"
// vulkan_core.h for the API and vulkan_win32.h for the window surface
// (VK_KHR_win32_surface) a visible device presents through; both are the
// upstream Khronos headers, and windows.h is already included above.
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_win32.h"

// MKOD 1.0.7: std.imgui is Dear ImGui (runtime/third_party/imgui) drawing
// through this device's own objects - the Win32 platform backend for the window
// and the renderer backend of whichever of the four backends is running.
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_dx12.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_vulkan.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"

// The Win32 platform backend leaves this one line to the application (see
// imgui_impl_win32.h): the message handler the window procedure forwards to.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT message, WPARAM wparam,
                                                             LPARAM lparam);

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

std::wstring toWide(const char* utf8) {
    if (utf8 == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return std::string();
    std::string utf8(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), length, nullptr, nullptr);
    return utf8;
}

const char* kBackendNames[4] = {"dx11", "dx12", "vulkan", "opengl"};

// A vertex of the default layout: position, normal, texture coordinates.
struct Vertex {
    float position[3];
    float normal[3];
    float uv[2];
};
static_assert(sizeof(Vertex) == 32, "the shader layout expects a 32 byte vertex");

// MKOD 1.0.7: a skinned vertex adds four bone indices and four weights, the
// layout of the `VSSkin` entry point (BLENDINDICES0 / BLENDWEIGHT0).
struct SkinVertex {
    float position[3];
    float normal[3];
    float uv[2];
    uint32_t bones[4];
    float weights[4];
};
static_assert(sizeof(SkinVertex) == 64, "the shader layout expects a 64 byte skinned vertex");

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<SkinVertex> skin;   // non-empty for a skinned mesh
    std::vector<uint32_t> indices;
    void* gpu = nullptr;
    bool skinned() const { return !skin.empty(); }
};

struct Texture {
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint8_t> rgba;  // width * height * 4
    void* gpu = nullptr;
};

struct RawBuffer {
    int32_t kind = 0;  // 0 vertex, 1 index, 2 constant, 3 raw
    std::vector<uint8_t> data;
    void* gpu = nullptr;
};

struct ShaderProgram {
    std::vector<uint8_t> dxbcVs;
    std::vector<uint8_t> dxbcPs;
    std::vector<uint8_t> spvVs;
    std::vector<uint8_t> spvPs;
    std::string glslVs;
    std::string glslPs;
    bool defaults = false;
    void* gpu = nullptr;
};

struct Device;
struct ImguiBridge;
struct BackendApi {
    bool (*init)(Device& device, std::string& info, std::string& error);
    void (*shutdown)(Device& device);
    bool (*resize)(Device& device, int32_t width, int32_t height);
    bool (*begin)(Device& device, uint32_t clear);
    bool (*end)(Device& device);
    bool (*readPixel)(Device& device, int32_t x, int32_t y, uint32_t& color);
    void* (*createMesh)(Device& device, Mesh& mesh);
    void (*destroyMesh)(Device& device, Mesh& mesh);
    void* (*createTexture)(Device& device, Texture& texture);
    void (*destroyTexture)(Device& device, Texture& texture);
    void* (*createBuffer)(Device& device, RawBuffer& buffer);
    void (*destroyBuffer)(Device& device, RawBuffer& buffer);
    bool (*updateBuffer)(Device& device, RawBuffer& buffer);
    void* (*createShader)(Device& device, ShaderProgram& shader);
    void (*destroyShader)(Device& device, ShaderProgram& shader);
    bool (*drawMesh)(Device& device, Mesh& mesh, Texture* texture);
    bool (*drawRaw)(Device& device, RawBuffer& buffer, uint32_t first, uint32_t count);
    // --- MKOD 1.0.7: shadows, skybox and post-processing ---------------------
    // `beginShadow` binds the shadow map (depth only) and clears it; `drawShadow`
    // draws one caster into it with the current constants; `endShadow` goes back
    // to the scene target. `drawSky` covers the scene target with the skybox and
    // `postChain` turns the HDR scene target into the final LDR image.
    bool (*beginShadow)(Device& device);
    bool (*drawShadow)(Device& device, Mesh& mesh);
    bool (*endShadow)(Device& device);
    bool (*drawSky)(Device& device, Texture* atlas);
    bool (*postChain)(Device& device);
};

struct Device {
    const BackendApi* api = nullptr;
    void* impl = nullptr;
    int32_t backend = 0;       // the backend that is actually used
    int32_t requested = 0;     // the backend the program asked for
    bool fallback = false;     // true when `requested` was unavailable
    bool visible = false;
    bool closed = false;
    HWND hwnd = nullptr;
    int32_t width = 0;
    int32_t height = 0;
    std::string info;
    std::string error;
    bool inFrame = false;
    uint32_t clearColor = 0xFF000000u;  // 0xAARRGGBB
    // The default shader state, written into the constant buffers on every draw.
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float viewProj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float lightDir[4] = {0.0f, 0.0f, -1.0f, 0.25f};   // xyz direction to the light, w ambient
    float lightColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};   // rgb colour, a intensity
    float tint[4] = {1.0f, 1.0f, 1.0f, 0.0f};         // rgb tint, a = 1 with a texture
    // MKOD 1.0.7: the PBR path and the point lights.
    float material[4] = {0.0f, 1.0f, 0.0f, 0.0f};  // x metallic, y roughness, z PBR on
    float emissive[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // rgb emissive colour
    float cameraPos[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // xyz eye position
    float pointPos[8][4] = {};                     // xyz position, w radius
    float pointColor[8][4] = {};                   // rgb colour, a intensity
    int32_t pointCount = 0;
    // MKOD 1.0.7: the keyboard and the mouse of the window (for std.engine's
    // action map). `keyDown` is the state right now, `keyPressed` the keys that
    // went down since the last frame ended.
    bool keyDown[256] = {};
    bool keyPressed[256] = {};
    bool mouseDown[3] = {};
    bool mousePressed[3] = {};
    int32_t mouseX = 0;
    int32_t mouseY = 0;
    ShaderProgram* shader = nullptr;
    RawBuffer* boundVertexBuffer = nullptr;
    // MKOD 1.0.7: std.imgui - the Dear ImGui backends attached to this device,
    // null until `imgui.create(device)` attaches them.
    ImguiBridge* imgui = nullptr;
    // --- MKOD 1.0.7: shadows, skinning, skybox, post-processing ---------------
    bool shadows = false;              // a shadow map for the directional light
    int32_t shadowSize = 1024;
    float shadowFocus[3] = {0.0f, 0.0f, 0.0f};
    float shadowRadius = 10.0f;
    float shadowBias = 0.004f;
    float shadowStrength = 1.0f;
    float shadowMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float lightViewProj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Skinning: one matrix per bone; a mesh with weights blends four of them.
    float bones[64][16] = {};
    int32_t boneCount = 0;
    // The camera basis the skybox turns a pixel into a ray with.
    float camFwd[3] = {0.0f, 0.0f, -1.0f};
    float camRight[3] = {1.0f, 0.0f, 0.0f};
    float camUp[3] = {0.0f, 1.0f, 0.0f};
    float camTanX = 1.0f;
    float camTanY = 1.0f;
    // Post-processing: HDR target, bloom, tonemapping, FXAA.
    bool post = false;
    float exposure = 1.0f;
    float bloomThreshold = 1.0f;
    float bloomStrength = 0.5f;
    bool tonemap = true;
    bool fxaa = true;
    // The scalars of the effect pass being drawn (Object.uParams).
    float objParams[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    // The meshes drawn last frame: the shadow pass replays them from the light.
    struct Caster {
        Mesh* mesh = nullptr;
        float model[16] = {};
    };
    std::vector<Caster> casters;
    std::vector<Caster> nextCasters;
};

void setError(Device& device, const std::string& message) {
    device.error = message;
    mk_rt_set_last_error(message.c_str());
}

// Matrix helpers defined further down (the constant fillers below use them).
void identityMatrix(float out[16]);
void multiplyMatrix(const float left[16], const float right[16], float out[16]);

// The Frame and Object constant buffers, filled from the device state.
struct FrameConstants {
    float model[16];
    float viewProj[16];
    float lightDir[4];
    float lightColor[4];
    // MKOD 1.0.7: appended - the first 160 bytes keep the old layout.
    float material[4];
    float emissive[4];
    float cameraPos[4];
    float pointPos[8][4];
    float pointColor[8][4];
    float pointCount[4];
    // MKOD 1.0.7: shadows, skinning and the skybox (see tools/shader/scene.hlsl).
    float shadowMat[16];
    float shadowParams[4];
    float flip[4];
    float bones[64][16];
    float skin[4];
    float camFwd[4];
    float camRight[4];
    float camUp[4];
    float skyParams[4];
};
static_assert(sizeof(FrameConstants) == mkod_gfx3d_shaders::kFrameSize, "Frame constant size");
struct ObjectConstants {
    float tint[4];
    float params[4];
};
static_assert(sizeof(ObjectConstants) == mkod_gfx3d_shaders::kObjectSize, "Object constant size");

void fillFrame(const Device& device, FrameConstants& frame) {
    std::memcpy(frame.model, device.model, sizeof(frame.model));
    std::memcpy(frame.viewProj, device.viewProj, sizeof(frame.viewProj));
    std::memcpy(frame.lightDir, device.lightDir, sizeof(frame.lightDir));
    std::memcpy(frame.lightColor, device.lightColor, sizeof(frame.lightColor));
    std::memcpy(frame.material, device.material, sizeof(frame.material));
    std::memcpy(frame.emissive, device.emissive, sizeof(frame.emissive));
    std::memcpy(frame.cameraPos, device.cameraPos, sizeof(frame.cameraPos));
    std::memcpy(frame.pointPos, device.pointPos, sizeof(frame.pointPos));
    std::memcpy(frame.pointColor, device.pointColor, sizeof(frame.pointColor));
    for (int i = 0; i < 4; ++i) frame.pointCount[i] = 0.0f;
    frame.pointCount[0] = static_cast<float>(device.pointCount);
    std::memcpy(frame.shadowMat, device.shadowMat, sizeof(frame.shadowMat));
    frame.shadowParams[0] = device.shadows ? 1.0f : 0.0f;
    frame.shadowParams[1] = 1.0f / static_cast<float>(device.shadowSize > 0 ? device.shadowSize : 1);
    frame.shadowParams[2] = device.shadowBias;
    frame.shadowParams[3] = device.shadowStrength;
    // OpenGL keeps the first row of a render target at the bottom, so the
    // fullscreen passes flip v there and nowhere else.
    frame.flip[0] = device.backend == 3 ? -1.0f : 1.0f;
    frame.flip[1] = 0.0f;
    frame.flip[2] = 0.0f;
    frame.flip[3] = 0.0f;
    for (int bone = 0; bone < 64; ++bone) {
        if (bone < device.boneCount) {
            std::memcpy(frame.bones[bone], device.bones[bone], sizeof(frame.bones[bone]));
        } else {
            identityMatrix(frame.bones[bone]);
        }
    }
    frame.skin[0] = device.boneCount > 0 ? 1.0f : 0.0f;
    frame.skin[1] = 0.0f;
    frame.skin[2] = 0.0f;
    frame.skin[3] = 0.0f;
    frame.camFwd[0] = device.camFwd[0];
    frame.camFwd[1] = device.camFwd[1];
    frame.camFwd[2] = device.camFwd[2];
    frame.camFwd[3] = device.camTanY;
    frame.camRight[0] = device.camRight[0];
    frame.camRight[1] = device.camRight[1];
    frame.camRight[2] = device.camRight[2];
    frame.camRight[3] = device.camTanX;
    frame.camUp[0] = device.camUp[0];
    frame.camUp[1] = device.camUp[1];
    frame.camUp[2] = device.camUp[2];
    frame.camUp[3] = 0.0f;
    frame.skyParams[0] = 0.01f;   // half a texel of a 64 pixel face, keeps the filter inside the cell
    frame.skyParams[1] = 3.0f;
    frame.skyParams[2] = 2.0f;
    frame.skyParams[3] = 0.0f;
}

// The colour a `clear` value produces as an RGBA float tuple, for the backends
// whose render target is RGBA instead of BGRA.
void clearToRgba(uint32_t argb, float out[4]) {
    out[0] = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;
    out[1] = static_cast<float>((argb >> 8) & 0xFFu) / 255.0f;
    out[2] = static_cast<float>(argb & 0xFFu) / 255.0f;
    out[3] = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;
}

uint32_t packArgb(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

// ---------------------------------------------------------------------------
// Which GPU: on a laptop with two adapters the discrete one is the fast one
// ---------------------------------------------------------------------------

// The adapter the program picked with `g3d.use_gpu`, or empty for "automatic".
// MKOD_GPU holds the same thing (a name, or an index into the DXGI list) so a
// program that was not written for two GPUs can still be told which one to use.
std::string g_gpuChoice;

std::string toLowerAscii(const std::string& text) {
    std::string lower(text);
    for (char& character : lower) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + 32);
    }
    return lower;
}

bool containsNoCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return false;
    return toLowerAscii(haystack).find(toLowerAscii(needle)) != std::string::npos;
}

// Every adapter DXGI knows about, in system order (integrated first on most
// laptops, the discrete one after it; software adapters last).
std::vector<std::string> gpuNames() {
    std::vector<std::string> names;
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory != nullptr) {
        for (UINT index = 0; index < 16; ++index) {
            IDXGIAdapter1* adapter = nullptr;
            if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND ||
                adapter == nullptr) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) names.push_back(toUtf8(desc.Description));
            adapter->Release();
        }
        factory->Release();
    }
    return names;
}

// The name the program asked for: `g3d.use_gpu`, else MKOD_GPU (a name or an
// index into `gpuNames()`), else empty - the backends then prefer the discrete
// adapter, which is what a laptop needs.
std::string gpuChoiceName() {
    if (!g_gpuChoice.empty()) return g_gpuChoice;
    char buffer[260];
    const DWORD count = GetEnvironmentVariableA("MKOD_GPU", buffer, sizeof(buffer));
    if (count == 0 || count >= sizeof(buffer)) return std::string();
    std::string value(buffer, count);
    bool digits = !value.empty();
    for (const char character : value) {
        if (character < '0' || character > '9') digits = false;
    }
    if (digits) {
        const std::vector<std::string> names = gpuNames();
        const size_t index = static_cast<size_t>(std::strtoul(value.c_str(), nullptr, 10));
        return index < names.size() ? names[index] : std::string();
    }
    return value;
}

// True when `adapter` is the one the program asked for.
bool adapterChosen(const std::string& adapter) {
    const std::string wanted = gpuChoiceName();
    if (wanted.empty()) return false;
    if (_stricmp(adapter.c_str(), wanted.c_str()) == 0) return true;
    return containsNoCase(adapter, wanted);
}

// The Direct3D adapters in the order the backends try them: the one the program
// asked for, then the discrete GPU (the most dedicated memory), then the rest,
// software adapters last. The caller releases every adapter of the result.
std::vector<IDXGIAdapter1*> orderedAdapters(IDXGIFactory1* factory) {
    struct Entry {
        IDXGIAdapter1* adapter;
        std::string name;
        bool software;
        size_t dedicated;
        bool chosen;
        size_t order;
    };
    std::vector<Entry> entries;
    for (UINT index = 0; index < 16; ++index) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND || adapter == nullptr) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        const std::string name = toUtf8(desc.Description);
        entries.push_back(Entry{adapter, name, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0,
                                static_cast<size_t>(desc.DedicatedVideoMemory),
                                adapterChosen(name), entries.size()});
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& left, const Entry& right) {
        if (left.chosen != right.chosen) return left.chosen;
        if (left.software != right.software) return !left.software;
        if (left.dedicated != right.dedicated) return left.dedicated > right.dedicated;
        return left.order < right.order;
    });
    std::vector<IDXGIAdapter1*> result;
    result.reserve(entries.size());
    for (Entry& entry : entries) result.push_back(entry.adapter);
    return result;
}

// ---------------------------------------------------------------------------
// The window every backend draws into
// ---------------------------------------------------------------------------

const wchar_t* kWindowClass = L"MKODGfx3dWindow";

LRESULT CALLBACK gfx3dWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Device* device = reinterpret_cast<Device*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    // MKOD 1.0.7: when std.imgui is attached the window messages the platform
    // backend understands (mouse, wheel, keys, text - including characters typed
    // with an IME or produced by AltGr - and DPI changes) go to Dear ImGui first.
    if (device != nullptr && device->imgui != nullptr) {
        if (ImGui_ImplWin32_WndProcHandler(hwnd, message, wparam, lparam) != 0) return 0;
    }
    switch (message) {
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (device != nullptr) device->closed = true;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        // MKOD 1.0.7: the keyboard and the mouse, for std.engine's action map.
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (device != nullptr && wparam < 256) {
                if (!device->keyDown[wparam]) device->keyPressed[wparam] = true;
                device->keyDown[wparam] = true;
            }
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (device != nullptr && wparam < 256) device->keyDown[wparam] = false;
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            if (device != nullptr) {
                const int button = message == WM_LBUTTONDOWN ? 0 : (message == WM_RBUTTONDOWN ? 1 : 2);
                if (!device->mouseDown[button]) device->mousePressed[button] = true;
                device->mouseDown[button] = true;
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: {
            if (device != nullptr) {
                const int button = message == WM_LBUTTONUP ? 0 : (message == WM_RBUTTONUP ? 1 : 2);
                device->mouseDown[button] = false;
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (device != nullptr) {
                device->mouseX = static_cast<int32_t>(static_cast<short>(LOWORD(lparam)));
                device->mouseY = static_cast<int32_t>(static_cast<short>(HIWORD(lparam)));
            }
            return 0;
        case WM_SIZE:
            if (device != nullptr && LOWORD(lparam) > 0 && HIWORD(lparam) > 0) {
                const int32_t width = LOWORD(lparam);
                const int32_t height = HIWORD(lparam);
                device->width = width;
                device->height = height;
                // Keep the colour and depth targets in step with the window, so
                // a drag-resize does not leave the picture stretched or stale.
                if (device->api != nullptr && device->api->resize != nullptr) {
                    device->api->resize(*device, width, height);
                }
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void registerWindowClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSW cls{};
    cls.lpfnWndProc = gfx3dWindowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kWindowClass;
    cls.style = CS_OWNDC;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&cls);
    registered = true;
}

HWND createGfxWindow(Device* device, const char* title, int32_t width, int32_t height,
                     bool visible) {
    registerWindowClass();
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, style, FALSE);
    HWND hwnd = CreateWindowExW(0, kWindowClass, toWide(title).c_str(), style, CW_USEDEFAULT,
                                CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hwnd != nullptr) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(device));
    }
    if (hwnd != nullptr && visible) {
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
    }
    return hwnd;
}

// ---------------------------------------------------------------------------
// OBJ meshes
// ---------------------------------------------------------------------------

int32_t resolveObjIndex(int32_t value, size_t count) {
    if (value > 0) return value - 1;
    if (value < 0) return static_cast<int32_t>(count) + value;
    return -1;
}

// Parses the subset of Wavefront OBJ the loader needs: `v`, `vn`, `vt` and `f`
// with `v`, `v/vt`, `v//vn` and `v/vt/vn` corners, negative indices and polygons
// of any size (triangulated as a fan). Normals are computed from the geometry
// when the file carries none.
bool parseObj(const char* text, Mesh& mesh, std::string& error) {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    struct Corner {
        int32_t position;
        int32_t normal;
        int32_t uv;
    };
    std::vector<Corner> corners;

    const char* cursor = text;
    while (*cursor != '\0') {
        const char* lineEnd = std::strchr(cursor, '\n');
        const size_t length = lineEnd != nullptr ? static_cast<size_t>(lineEnd - cursor)
                                                 : std::strlen(cursor);
        std::string line(cursor, length);
        cursor = lineEnd != nullptr ? lineEnd + 1 : cursor + length;
        line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
        if (line.empty() || line[0] == '#') continue;
        char kind[16] = {0};
        if (std::sscanf(line.c_str(), "%15s", kind) != 1) continue;
        const char* rest = std::strchr(line.c_str(), ' ');
        if (rest == nullptr) rest = "";
        if (std::strcmp(kind, "v") == 0) {
            float x = 0, y = 0, z = 0;
            if (std::sscanf(rest, "%f %f %f", &x, &y, &z) == 3) {
                positions.push_back(x);
                positions.push_back(y);
                positions.push_back(z);
            }
        } else if (std::strcmp(kind, "vn") == 0) {
            float x = 0, y = 0, z = 0;
            if (std::sscanf(rest, "%f %f %f", &x, &y, &z) == 3) {
                normals.push_back(x);
                normals.push_back(y);
                normals.push_back(z);
            }
        } else if (std::strcmp(kind, "vt") == 0) {
            float u = 0, v = 0;
            if (std::sscanf(rest, "%f %f", &u, &v) >= 1) {
                uvs.push_back(u);
                uvs.push_back(v);
            }
        } else if (std::strcmp(kind, "f") == 0) {
            std::vector<Corner> face;
            const char* token = rest;
            while (*token != '\0') {
                while (*token == ' ' || *token == '\t') ++token;
                if (*token == '\0') break;
                const char* end = token;
                while (*end != '\0' && *end != ' ' && *end != '\t') ++end;
                const std::string item(token, static_cast<size_t>(end - token));
                token = end;
                int32_t p = 0, t = 0, n = 0;
                int fields = std::sscanf(item.c_str(), "%d/%d/%d", &p, &t, &n);
                if (fields < 2) {
                    t = 0;
                    fields = std::sscanf(item.c_str(), "%d//%d", &p, &n);
                    if (fields < 1) fields = std::sscanf(item.c_str(), "%d", &p);
                    n = fields >= 2 ? n : 0;
                    fields = fields >= 2 ? 3 : 1;
                }
                Corner corner{};
                corner.position = resolveObjIndex(p, positions.size() / 3);
                corner.normal = fields >= 3 ? resolveObjIndex(n, normals.size() / 3) : -1;
                corner.uv = fields >= 2 ? resolveObjIndex(t, uvs.size() / 2) : -1;
                if (corner.position < 0) continue;
                face.push_back(corner);
            }
            for (size_t i = 1; i + 1 < face.size(); ++i) {
                corners.push_back(face[0]);
                corners.push_back(face[i]);
                corners.push_back(face[i + 1]);
            }
        }
    }
    if (corners.empty()) {
        error = "the OBJ file has no faces";
        return false;
    }
    for (size_t i = 0; i + 2 < corners.size(); i += 3) {
        const float* a = &positions[static_cast<size_t>(corners[i].position) * 3];
        const float* b = &positions[static_cast<size_t>(corners[i + 1].position) * 3];
        const float* c = &positions[static_cast<size_t>(corners[i + 2].position) * 3];
        const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float normal[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                           e1[0] * e2[1] - e1[1] * e2[0]};
        const float length =
            std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        if (length > 1e-8f) {
            normal[0] /= length;
            normal[1] /= length;
            normal[2] /= length;
        } else {
            normal[0] = 0.0f;
            normal[1] = 1.0f;
            normal[2] = 0.0f;
        }
        for (int k = 0; k < 3; ++k) {
            Vertex vertex{};
            const Corner& corner = corners[i + static_cast<size_t>(k)];
            vertex.position[0] = positions[static_cast<size_t>(corner.position) * 3];
            vertex.position[1] = positions[static_cast<size_t>(corner.position) * 3 + 1];
            vertex.position[2] = positions[static_cast<size_t>(corner.position) * 3 + 2];
            if (corner.normal >= 0) {
                vertex.normal[0] = normals[static_cast<size_t>(corner.normal) * 3];
                vertex.normal[1] = normals[static_cast<size_t>(corner.normal) * 3 + 1];
                vertex.normal[2] = normals[static_cast<size_t>(corner.normal) * 3 + 2];
            } else {
                std::memcpy(vertex.normal, normal, sizeof(normal));
            }
            if (corner.uv >= 0) {
                vertex.uv[0] = uvs[static_cast<size_t>(corner.uv) * 2];
                vertex.uv[1] = uvs[static_cast<size_t>(corner.uv) * 2 + 1];
            }
            mesh.indices.push_back(static_cast<uint32_t>(mesh.vertices.size()));
            mesh.vertices.push_back(vertex);
        }
    }
    return true;
}

// Reads a whole file into memory; false when it cannot be opened.
bool readFileBytes(const char* path, std::vector<uint8_t>& data) {
    FILE* file = nullptr;
    if (fopen_s(&file, path, "rb") != 0 || file == nullptr) return false;
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size < 0) {
        fclose(file);
        return false;
    }
    data.resize(static_cast<size_t>(size));
    const size_t read = size > 0 ? fread(data.data(), 1, static_cast<size_t>(size), file) : 0;
    fclose(file);
    return read == static_cast<size_t>(size);
}

// Decodes an image (PNG, BMP, JPEG, ...) through Windows Imaging Component into
// RGBA8 pixels.
bool loadTextureFile(const char* path, Texture& texture, std::string& error) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr) || factory == nullptr) {
        error = "the image decoder (WIC) is unavailable";
        return false;
    }
    IWICBitmapDecoder* decoder = nullptr;
    hr = factory->CreateDecoderFromFilename(toWide(path).c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    IWICBitmapFrameDecode* frame = nullptr;
    if (SUCCEEDED(hr) && decoder != nullptr) hr = decoder->GetFrame(0, &frame);
    IWICFormatConverter* converter = nullptr;
    if (SUCCEEDED(hr) && frame != nullptr) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr) && converter != nullptr) {
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    UINT width = 0, height = 0;
    if (SUCCEEDED(hr) && frame != nullptr) frame->GetSize(&width, &height);
    if (SUCCEEDED(hr) && converter != nullptr && width > 0 && height > 0) {
        texture.width = static_cast<int32_t>(width);
        texture.height = static_cast<int32_t>(height);
        texture.rgba.resize(static_cast<size_t>(width) * height * 4);
        hr = converter->CopyPixels(nullptr, width * 4, width * height * 4, texture.rgba.data());
        if (FAILED(hr)) {
            texture.rgba.clear();
            error = "the image pixels could not be read";
        }
    } else if (error.empty()) {
        error = "the image could not be decoded";
    }
    if (converter != nullptr) converter->Release();
    if (frame != nullptr) frame->Release();
    if (decoder != nullptr) decoder->Release();
    factory->Release();
    return !texture.rgba.empty();
}

// Reads a .g3dpack written by `tools\shader\translate_shaders.ps1 -Pack`.
bool loadShaderPack(const char* path, ShaderProgram& shader, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readFileBytes(path, bytes)) {
        error = std::string("cannot read the shader pack: ") + (path != nullptr ? path : "");
        return false;
    }
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "MK3D", 4) != 0) {
        error = "the shader pack has no MK3D header";
        return false;
    }
    auto readU32 = [&bytes](size_t offset) {
        uint32_t value = 0;
        std::memcpy(&value, bytes.data() + offset, 4);
        return value;
    };
    const uint32_t version = readU32(4);
    if (version != 1) {
        error = "unsupported shader pack version";
        return false;
    }
    const uint32_t count = readU32(8);
    size_t offset = 12;
    bool haveVs = false, havePs = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (offset + 8 > bytes.size()) {
            error = "truncated shader pack";
            return false;
        }
        const uint32_t kind = readU32(offset);
        const uint32_t size = readU32(offset + 4);
        offset += 8;
        if (offset + size > bytes.size()) {
            error = "truncated shader pack";
            return false;
        }
        const uint8_t* data = bytes.data() + offset;
        offset += size;
        switch (kind) {
            case 1: shader.dxbcVs.assign(data, data + size); haveVs = true; break;
            case 2: shader.dxbcPs.assign(data, data + size); havePs = true; break;
            case 3: shader.spvVs.assign(data, data + size); haveVs = true; break;
            case 4: shader.spvPs.assign(data, data + size); havePs = true; break;
            case 5: shader.glslVs.assign(reinterpret_cast<const char*>(data), size); haveVs = true; break;
            case 6: shader.glslPs.assign(reinterpret_cast<const char*>(data), size); havePs = true; break;
            default: break;
        }
    }
    if (!haveVs || !havePs) {
        error = "the shader pack has no vertex or pixel shader";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Direct3D 11
// ---------------------------------------------------------------------------

struct Dx11Mesh {
    ID3D11Buffer* vertexBuffer = nullptr;
    ID3D11Buffer* indexBuffer = nullptr;
    uint32_t indexCount = 0;
    uint32_t stride = sizeof(Vertex);
};

struct Dx11Texture {
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
};

struct Dx11Buffer {
    ID3D11Buffer* buffer = nullptr;
    uint32_t size = 0;
};

struct Dx11Shader {
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11InputLayout* layout = nullptr;
};

struct Dx11State {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;
    ID3D11Texture2D* color = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* depth = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11Texture2D* staging = nullptr;
    ID3D11Buffer* frameCb = nullptr;
    ID3D11Buffer* objectCb = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11DepthStencilState* depthState = nullptr;
    ID3D11RasterizerState* rasterState = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11InputLayout* layout = nullptr;
    // MKOD 1.0.7: the shadow map, the HDR scene target and the two bloom targets.
    ID3D11Texture2D* shadowTex = nullptr;
    ID3D11DepthStencilView* shadowDsv = nullptr;
    ID3D11ShaderResourceView* shadowSrv = nullptr;
    ID3D11Texture2D* hdrTex = nullptr;
    ID3D11RenderTargetView* hdrRtv = nullptr;
    ID3D11ShaderResourceView* hdrSrv = nullptr;
    ID3D11Texture2D* bloomTex[2] = {nullptr, nullptr};
    ID3D11RenderTargetView* bloomRtv[2] = {nullptr, nullptr};
    ID3D11ShaderResourceView* bloomSrv[2] = {nullptr, nullptr};
    int32_t bloomWidth = 0;
    int32_t bloomHeight = 0;
    // The effect programs (see tools/shader/scene.hlsl).
    ID3D11VertexShader* skinVs = nullptr;
    ID3D11PixelShader* skinPs = nullptr;
    ID3D11InputLayout* skinLayout = nullptr;
    ID3D11VertexShader* shadowVs = nullptr;
    ID3D11PixelShader* shadowPs = nullptr;
    ID3D11InputLayout* shadowLayout = nullptr;
    ID3D11VertexShader* skyVs = nullptr;
    ID3D11PixelShader* skyPs = nullptr;
    ID3D11VertexShader* postVs = nullptr;
    ID3D11PixelShader* brightPs = nullptr;
    ID3D11PixelShader* blurPs = nullptr;
    ID3D11PixelShader* compositePs = nullptr;
    ID3D11DepthStencilState* skyDepthState = nullptr;
    ID3D11DepthStencilState* noDepthState = nullptr;
};

const D3D11_INPUT_ELEMENT_DESC kDx11Layout[3] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
};

// MKOD 1.0.7: the skinned vertex of `VSSkin`: the same three attributes plus
// four bone indices and four weights (64 bytes).
const D3D11_INPUT_ELEMENT_DESC kDx11SkinLayout[5] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
};

bool dx11UpdateBuffer(Device& device, RawBuffer& buffer);
bool dx11BindConstants(Device& device, Dx11State& state);

void dx11ReleaseTargets(Dx11State& state) {
    if (state.rtv != nullptr) state.rtv->Release();
    if (state.color != nullptr) state.color->Release();
    if (state.dsv != nullptr) state.dsv->Release();
    if (state.depth != nullptr) state.depth->Release();
    if (state.staging != nullptr) state.staging->Release();
    state.rtv = nullptr;
    state.color = nullptr;
    state.dsv = nullptr;
    state.depth = nullptr;
    state.staging = nullptr;
    // MKOD 1.0.7: the shadow map and the HDR chain go with the scene targets.
    if (state.shadowSrv != nullptr) state.shadowSrv->Release();
    if (state.shadowDsv != nullptr) state.shadowDsv->Release();
    if (state.shadowTex != nullptr) state.shadowTex->Release();
    if (state.hdrRtv != nullptr) state.hdrRtv->Release();
    if (state.hdrSrv != nullptr) state.hdrSrv->Release();
    if (state.hdrTex != nullptr) state.hdrTex->Release();
    for (int i = 0; i < 2; ++i) {
        if (state.bloomRtv[i] != nullptr) state.bloomRtv[i]->Release();
        if (state.bloomSrv[i] != nullptr) state.bloomSrv[i]->Release();
        if (state.bloomTex[i] != nullptr) state.bloomTex[i]->Release();
        state.bloomRtv[i] = nullptr;
        state.bloomSrv[i] = nullptr;
        state.bloomTex[i] = nullptr;
    }
    state.shadowSrv = nullptr;
    state.shadowDsv = nullptr;
    state.shadowTex = nullptr;
    state.hdrRtv = nullptr;
    state.hdrSrv = nullptr;
    state.hdrTex = nullptr;
}

// A 2D target the backend can render into and sample afterwards: `format` is
// the pixel format, `depth` adds a depth buffer (the shadow map is depth only).
bool dx11CreateEffectTarget(ID3D11Device* device, int32_t width, int32_t height,
                            DXGI_FORMAT format, bool depth, ID3D11Texture2D** texture,
                            ID3D11RenderTargetView** rtv, ID3D11ShaderResourceView** srv,
                            ID3D11DepthStencilView** dsv) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = (rtv != nullptr ? D3D11_BIND_RENDER_TARGET : 0) |
                     (srv != nullptr ? D3D11_BIND_SHADER_RESOURCE : 0) |
                     (dsv != nullptr ? D3D11_BIND_DEPTH_STENCIL : 0);
    if (FAILED(device->CreateTexture2D(&desc, nullptr, texture))) return false;
    if (rtv != nullptr && FAILED(device->CreateRenderTargetView(*texture, nullptr, rtv))) {
        return false;
    }
    if (srv != nullptr) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        // A typeless depth texture is read as R32_FLOAT by the shader.
        view.Format = format == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_R32_FLOAT : format;
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(*texture, &view, srv))) return false;
    }
    if (dsv != nullptr) {
        D3D11_DEPTH_STENCIL_VIEW_DESC view{};
        view.Format = format == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_D32_FLOAT : format;
        view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateDepthStencilView(*texture, &view, dsv))) return false;
    }
    (void)depth;
    return true;
}

bool dx11CreateTargets(Device& device, Dx11State& state, int32_t width, int32_t height) {
    dx11ReleaseTargets(state);
    D3D11_TEXTURE2D_DESC colorDesc{};
    colorDesc.Width = static_cast<UINT>(width);
    colorDesc.Height = static_cast<UINT>(height);
    colorDesc.MipLevels = 1;
    colorDesc.ArraySize = 1;
    colorDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    colorDesc.SampleDesc.Count = 1;
    colorDesc.Usage = D3D11_USAGE_DEFAULT;
    colorDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(state.device->CreateTexture2D(&colorDesc, nullptr, &state.color))) {
        setError(device, "D3D11 colour target creation failed");
        return false;
    }
    if (FAILED(state.device->CreateRenderTargetView(state.color, nullptr, &state.rtv))) {
        setError(device, "D3D11 render target view creation failed");
        return false;
    }
    D3D11_TEXTURE2D_DESC depthDesc{};
    depthDesc.Width = static_cast<UINT>(width);
    depthDesc.Height = static_cast<UINT>(height);
    depthDesc.MipLevels = 1;
    depthDesc.ArraySize = 1;
    depthDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Usage = D3D11_USAGE_DEFAULT;
    depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(state.device->CreateTexture2D(&depthDesc, nullptr, &state.depth))) {
        setError(device, "D3D11 depth buffer creation failed");
        return false;
    }
    if (FAILED(state.device->CreateDepthStencilView(state.depth, nullptr, &state.dsv))) {
        setError(device, "D3D11 depth stencil view creation failed");
        return false;
    }
    D3D11_TEXTURE2D_DESC stagingDesc = colorDesc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(state.device->CreateTexture2D(&stagingDesc, nullptr, &state.staging))) {
        setError(device, "D3D11 read-back texture creation failed");
        return false;
    }
    // MKOD 1.0.7: the shadow map (depth only), the HDR scene target and the two
    // half size bloom targets of the post-processing chain.
    const int32_t shadowSize = device.shadowSize > 0 ? device.shadowSize : 1024;
    if (!dx11CreateEffectTarget(state.device, shadowSize, shadowSize, DXGI_FORMAT_R32_TYPELESS,
                                true, &state.shadowTex, nullptr, &state.shadowSrv,
                                &state.shadowDsv)) {
        setError(device, "D3D11 shadow map creation failed");
        return false;
    }
    if (!dx11CreateEffectTarget(state.device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, false,
                                &state.hdrTex, &state.hdrRtv, &state.hdrSrv, nullptr)) {
        setError(device, "D3D11 HDR target creation failed");
        return false;
    }
    state.bloomWidth = width > 1 ? width / 2 : 1;
    state.bloomHeight = height > 1 ? height / 2 : 1;
    for (int i = 0; i < 2; ++i) {
        if (!dx11CreateEffectTarget(state.device, state.bloomWidth, state.bloomHeight,
                                    DXGI_FORMAT_R16G16B16A16_FLOAT, false, &state.bloomTex[i],
                                    &state.bloomRtv[i], &state.bloomSrv[i], nullptr)) {
            setError(device, "D3D11 bloom target creation failed");
            return false;
        }
    }
    return true;
}

bool dx11CreateConstantBuffer(ID3D11Device* device, uint32_t size, ID3D11Buffer** out) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = (size + 15u) & ~15u;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device->CreateBuffer(&desc, nullptr, out));
}

bool dx11Init(Device& device, std::string& info, std::string& error) {
    Dx11State* state = new Dx11State();
    device.impl = state;
    const D3D_DRIVER_TYPE drivers[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP,
                                       D3D_DRIVER_TYPE_REFERENCE};
    HRESULT hr = E_FAIL;
    DXGI_SWAP_CHAIN_DESC swapDesc{};
    if (device.visible) {
        swapDesc.BufferCount = 1;
        swapDesc.BufferDesc.Width = static_cast<UINT>(device.width);
        swapDesc.BufferDesc.Height = static_cast<UINT>(device.height);
        swapDesc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swapDesc.OutputWindow = device.hwnd;
        swapDesc.SampleDesc.Count = 1;
        swapDesc.Windowed = TRUE;
        swapDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    }
    // A laptop has two adapters and the first one is usually the integrated GPU:
    // `orderedAdapters` puts the one the program asked for first, then the
    // discrete GPU, so the device is created on the fast adapter.
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory != nullptr) {
        const std::vector<IDXGIAdapter1*> adapters = orderedAdapters(factory);
        for (IDXGIAdapter1* adapter : adapters) {
            if (FAILED(hr)) {
                if (device.visible) {
                    hr = D3D11CreateDeviceAndSwapChain(
                        adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                        D3D11_SDK_VERSION, &swapDesc, &state->swapChain, &state->device, nullptr,
                        &state->context);
                } else {
                    hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &state->device, nullptr,
                                           &state->context);
                }
            }
            adapter->Release();
        }
        factory->Release();
    }
    if (FAILED(hr)) {
        // No adapter worked (or DXGI would not enumerate one): let Direct3D pick
        // the driver type, ending with the software rasteriser.
        for (const D3D_DRIVER_TYPE type : drivers) {
            if (device.visible) {
                hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, nullptr, 0,
                                                   D3D11_SDK_VERSION, &swapDesc, &state->swapChain,
                                                   &state->device, nullptr, &state->context);
            } else {
                hr = D3D11CreateDevice(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                       &state->device, nullptr, &state->context);
            }
            if (SUCCEEDED(hr)) break;
        }
    }
    if (FAILED(hr) || state->device == nullptr || state->context == nullptr) {
        error = "D3D11 device creation failed";
        return false;
    }
    IDXGIDevice* dxgiDevice = nullptr;
    if (SUCCEEDED(state->device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) info = toUtf8(desc.Description);
            adapter->Release();
        }
        dxgiDevice->Release();
    }
    if (!dx11CreateTargets(device, *state, device.width, device.height)) return false;
    if (!dx11CreateConstantBuffer(state->device, mkod_gfx3d_shaders::kFrameSize, &state->frameCb) ||
        !dx11CreateConstantBuffer(state->device, mkod_gfx3d_shaders::kObjectSize, &state->objectCb)) {
        error = "D3D11 constant buffer creation failed";
        return false;
    }
    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(state->device->CreateSamplerState(&samplerDesc, &state->sampler))) {
        error = "D3D11 sampler creation failed";
        return false;
    }
    D3D11_DEPTH_STENCIL_DESC depthDesc{};
    depthDesc.DepthEnable = TRUE;
    depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    depthDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(state->device->CreateDepthStencilState(&depthDesc, &state->depthState))) {
        error = "D3D11 depth state creation failed";
        return false;
    }
    D3D11_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D11_FILL_SOLID;
    rasterDesc.CullMode = D3D11_CULL_NONE;
    rasterDesc.DepthClipEnable = TRUE;
    if (FAILED(state->device->CreateRasterizerState(&rasterDesc, &state->rasterState))) {
        error = "D3D11 rasterizer state creation failed";
        return false;
    }
    if (FAILED(state->device->CreateVertexShader(mkod_gfx3d_shaders::kVsDxbc,
                                                 mkod_gfx3d_shaders::kVsDxbcSize, nullptr,
                                                 &state->vs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kPsDxbc,
                                                mkod_gfx3d_shaders::kPsDxbcSize, nullptr,
                                                &state->ps)) ||
        FAILED(state->device->CreateInputLayout(kDx11Layout, 3, mkod_gfx3d_shaders::kVsDxbc,
                                                mkod_gfx3d_shaders::kVsDxbcSize, &state->layout))) {
        error = "D3D11 shader creation failed";
        return false;
    }
    // MKOD 1.0.7: the skinned scene, the shadow pass, the skybox and the three
    // post-processing passes (see tools/shader/scene.hlsl).
    if (FAILED(state->device->CreateVertexShader(mkod_gfx3d_shaders::kSkinVsDxbc,
                                                 mkod_gfx3d_shaders::kSkinVsDxbcSize, nullptr,
                                                 &state->skinVs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kSkinPsDxbc,
                                                mkod_gfx3d_shaders::kSkinPsDxbcSize, nullptr,
                                                &state->skinPs)) ||
        FAILED(state->device->CreateInputLayout(kDx11SkinLayout, 5,
                                                mkod_gfx3d_shaders::kSkinVsDxbc,
                                                mkod_gfx3d_shaders::kSkinVsDxbcSize,
                                                &state->skinLayout)) ||
        FAILED(state->device->CreateVertexShader(mkod_gfx3d_shaders::kShadowVsDxbc,
                                                 mkod_gfx3d_shaders::kShadowVsDxbcSize, nullptr,
                                                 &state->shadowVs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kShadowPsDxbc,
                                                mkod_gfx3d_shaders::kShadowPsDxbcSize, nullptr,
                                                &state->shadowPs)) ||
        FAILED(state->device->CreateInputLayout(kDx11Layout, 3,
                                                mkod_gfx3d_shaders::kShadowVsDxbc,
                                                mkod_gfx3d_shaders::kShadowVsDxbcSize,
                                                &state->shadowLayout)) ||
        FAILED(state->device->CreateVertexShader(mkod_gfx3d_shaders::kSkyVsDxbc,
                                                 mkod_gfx3d_shaders::kSkyVsDxbcSize, nullptr,
                                                 &state->skyVs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kSkyPsDxbc,
                                                mkod_gfx3d_shaders::kSkyPsDxbcSize, nullptr,
                                                &state->skyPs)) ||
        FAILED(state->device->CreateVertexShader(mkod_gfx3d_shaders::kBrightVsDxbc,
                                                 mkod_gfx3d_shaders::kBrightVsDxbcSize, nullptr,
                                                 &state->postVs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kBrightPsDxbc,
                                                mkod_gfx3d_shaders::kBrightPsDxbcSize, nullptr,
                                                &state->brightPs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kBlurPsDxbc,
                                                mkod_gfx3d_shaders::kBlurPsDxbcSize, nullptr,
                                                &state->blurPs)) ||
        FAILED(state->device->CreatePixelShader(mkod_gfx3d_shaders::kCompositePsDxbc,
                                                mkod_gfx3d_shaders::kCompositePsDxbcSize, nullptr,
                                                &state->compositePs))) {
        error = "D3D11 effect shader creation failed";
        return false;
    }
    // The skybox keeps the depth it finds (only what nothing drew shows the
    // sky); the post passes ignore the depth buffer altogether.
    D3D11_DEPTH_STENCIL_DESC skyDesc{};
    skyDesc.DepthEnable = TRUE;
    skyDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    skyDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(state->device->CreateDepthStencilState(&skyDesc, &state->skyDepthState))) {
        error = "D3D11 depth state creation failed";
        return false;
    }
    D3D11_DEPTH_STENCIL_DESC noDepthDesc{};
    noDepthDesc.DepthEnable = FALSE;
    noDepthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(state->device->CreateDepthStencilState(&noDepthDesc, &state->noDepthState))) {
        error = "D3D11 depth state creation failed";
        return false;
    }
    return true;
}

void dx11Shutdown(Device& device) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return;
    dx11ReleaseTargets(*state);
    if (state->frameCb != nullptr) state->frameCb->Release();
    if (state->objectCb != nullptr) state->objectCb->Release();
    if (state->sampler != nullptr) state->sampler->Release();
    if (state->depthState != nullptr) state->depthState->Release();
    if (state->rasterState != nullptr) state->rasterState->Release();
    if (state->vs != nullptr) state->vs->Release();
    if (state->ps != nullptr) state->ps->Release();
    if (state->layout != nullptr) state->layout->Release();
    if (state->skinVs != nullptr) state->skinVs->Release();
    if (state->skinPs != nullptr) state->skinPs->Release();
    if (state->skinLayout != nullptr) state->skinLayout->Release();
    if (state->shadowVs != nullptr) state->shadowVs->Release();
    if (state->shadowPs != nullptr) state->shadowPs->Release();
    if (state->shadowLayout != nullptr) state->shadowLayout->Release();
    if (state->skyVs != nullptr) state->skyVs->Release();
    if (state->skyPs != nullptr) state->skyPs->Release();
    if (state->postVs != nullptr) state->postVs->Release();
    if (state->brightPs != nullptr) state->brightPs->Release();
    if (state->blurPs != nullptr) state->blurPs->Release();
    if (state->compositePs != nullptr) state->compositePs->Release();
    if (state->skyDepthState != nullptr) state->skyDepthState->Release();
    if (state->noDepthState != nullptr) state->noDepthState->Release();
    if (state->swapChain != nullptr) state->swapChain->Release();
    if (state->context != nullptr) state->context->Release();
    if (state->device != nullptr) state->device->Release();
    delete state;
    device.impl = nullptr;
}

bool dx11Resize(Device& device, int32_t width, int32_t height) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return false;
    if (state->swapChain != nullptr) {
        state->swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                        DXGI_FORMAT_UNKNOWN, 0);
    }
    return dx11CreateTargets(device, *state, width, height);
}

bool dx11Begin(Device& device, uint32_t clear) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return false;
    const float color[4] = {static_cast<float>((clear >> 16) & 0xFFu) / 255.0f,
                            static_cast<float>((clear >> 8) & 0xFFu) / 255.0f,
                            static_cast<float>(clear & 0xFFu) / 255.0f,
                            static_cast<float>((clear >> 24) & 0xFFu) / 255.0f};
    // With post-processing on, the scene renders into the HDR target and the
    // chain at the end of the frame turns it into the 8-bit image.
    ID3D11RenderTargetView* scene = device.post ? state->hdrRtv : state->rtv;
    state->context->ClearRenderTargetView(scene, color);
    state->context->ClearDepthStencilView(state->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f,
                                          0);
    ID3D11RenderTargetView* targets[1] = {scene};
    state->context->OMSetRenderTargets(1, targets, state->dsv);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<FLOAT>(device.width);
    viewport.Height = static_cast<FLOAT>(device.height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    state->context->RSSetViewports(1, &viewport);
    state->context->RSSetState(state->rasterState);
    state->context->OMSetDepthStencilState(state->depthState, 0);
    state->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    return true;
}

// --- MKOD 1.0.7: the shadow pass, the skybox and the post-processing chain ----

// Switches the output to the shadow map (depth only) and clears it.
bool dx11BeginShadow(Device& device) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr || state->shadowDsv == nullptr) return false;
    const int32_t size = device.shadowSize > 0 ? device.shadowSize : 1024;
    state->context->OMSetRenderTargets(0, nullptr, state->shadowDsv);
    state->context->ClearDepthStencilView(state->shadowDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<FLOAT>(size);
    viewport.Height = static_cast<FLOAT>(size);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    state->context->RSSetViewports(1, &viewport);
    return true;
}

// One caster into the shadow map: the default vertex layout, the shadow pixel
// shader, no colour target.
bool dx11DrawShadow(Device& device, Mesh& mesh) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Mesh* gpu = static_cast<Dx11Mesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    state->context->VSSetShader(state->shadowVs, nullptr, 0);
    state->context->PSSetShader(state->shadowPs, nullptr, 0);
    state->context->IASetInputLayout(state->shadowLayout);
    if (!dx11BindConstants(device, *state)) return false;
    const UINT stride = sizeof(Vertex);
    const UINT offset = 0;
    state->context->IASetVertexBuffers(0, 1, &gpu->vertexBuffer, &stride, &offset);
    state->context->IASetIndexBuffer(gpu->indexBuffer, DXGI_FORMAT_R32_UINT, 0);
    state->context->DrawIndexed(gpu->indexCount, 0, 0);
    return true;
}

// Back to the scene target, with the viewport of the whole frame again.
bool dx11EndShadow(Device& device) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return false;
    ID3D11RenderTargetView* scene = device.post ? state->hdrRtv : state->rtv;
    state->context->OMSetRenderTargets(1, &scene, state->dsv);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<FLOAT>(device.width);
    viewport.Height = static_cast<FLOAT>(device.height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    state->context->RSSetViewports(1, &viewport);
    return true;
}

// The skybox: one triangle over the screen, the depth test keeps what the scene
// already drew in front of it.
bool dx11DrawSky(Device& device, Texture* atlas) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr || atlas == nullptr || atlas->gpu == nullptr) return false;
    Dx11Texture* texture = static_cast<Dx11Texture*>(atlas->gpu);
    state->context->VSSetShader(state->skyVs, nullptr, 0);
    state->context->PSSetShader(state->skyPs, nullptr, 0);
    state->context->IASetInputLayout(nullptr);
    state->context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    state->context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
    state->context->OMSetDepthStencilState(state->skyDepthState, 0);
    if (!dx11BindConstants(device, *state)) return false;
    ID3D11ShaderResourceView* views[2] = {texture->view, state->shadowSrv};
    state->context->PSSetShaderResources(0, 2, views);
    state->context->PSSetSamplers(0, 1, &state->sampler);
    state->context->Draw(3, 0);
    state->context->OMSetDepthStencilState(state->depthState, 0);
    return true;
}

bool dx11End(Device& device) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return false;
    if (state->swapChain != nullptr) {
        ID3D11Texture2D* backBuffer = nullptr;
        if (SUCCEEDED(state->swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) &&
            backBuffer != nullptr) {
            state->context->CopyResource(backBuffer, state->color);
            backBuffer->Release();
        }
        state->swapChain->Present(1, 0);
    }
    return true;
}

bool dx11ReadPixel(Device& device, int32_t x, int32_t y, uint32_t& color) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr) return false;
    if (x < 0 || y < 0 || x >= device.width || y >= device.height) return false;
    state->context->CopyResource(state->staging, state->color);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(state->context->Map(state->staging, 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const uint8_t* row = static_cast<const uint8_t*>(mapped.pData) +
                         static_cast<size_t>(y) * mapped.RowPitch +
                         static_cast<size_t>(x) * 4;
    color = packArgb(row[2], row[1], row[0], row[3]);  // the target is BGRA
    state->context->Unmap(state->staging, 0);
    return true;
}

// One fullscreen pass of the post-processing chain: `source` is sampled at t0,
// `extra` at t1 and the result lands in `target`.
bool dx11EffectPass(Device& device, Dx11State& state, ID3D11PixelShader* pixel,
                    ID3D11ShaderResourceView* source, ID3D11ShaderResourceView* extra,
                    ID3D11RenderTargetView* target, int32_t width, int32_t height,
                    const float tint[4], const float params[4]) {
    state.context->OMSetRenderTargets(1, &target, nullptr);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<FLOAT>(width);
    viewport.Height = static_cast<FLOAT>(height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    state.context->RSSetViewports(1, &viewport);
    state.context->OMSetDepthStencilState(state.noDepthState, 0);
    state.context->VSSetShader(state.postVs, nullptr, 0);
    state.context->PSSetShader(pixel, nullptr, 0);
    state.context->IASetInputLayout(nullptr);
    state.context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    // The scalars of the pass go through the Object constant buffer.
    D3D11_MAPPED_SUBRESOURCE mapped{};
    FrameConstants frame{};
    fillFrame(device, frame);
    if (FAILED(state.context->Map(state.frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    std::memcpy(mapped.pData, &frame, sizeof(frame));
    state.context->Unmap(state.frameCb, 0);
    ObjectConstants object{};
    std::memcpy(object.tint, tint, sizeof(object.tint));
    std::memcpy(object.params, params, sizeof(object.params));
    if (FAILED(state.context->Map(state.objectCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    std::memcpy(mapped.pData, &object, sizeof(object));
    state.context->Unmap(state.objectCb, 0);
    ID3D11Buffer* buffers[2] = {state.frameCb, state.objectCb};
    state.context->VSSetConstantBuffers(0, 2, buffers);
    state.context->PSSetConstantBuffers(0, 2, buffers);
    ID3D11ShaderResourceView* views[2] = {source, extra};
    state.context->PSSetShaderResources(0, 2, views);
    state.context->PSSetSamplers(0, 1, &state.sampler);
    state.context->Draw(3, 0);
    // The views of this pass must be unbound before the next pass writes them.
    ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
    state.context->PSSetShaderResources(0, 2, none);
    state.context->OMSetDepthStencilState(state.depthState, 0);
    return true;
}

// The HDR chain: bright pass, blur across and back, then the composite into
// the 8-bit target the window and `read_pixel` see.
bool dx11PostChain(Device& device) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    if (state == nullptr || state->hdrSrv == nullptr) return false;
    const float texelX = device.width > 0 ? 1.0f / static_cast<float>(device.width) : 0.0f;
    const float texelY = device.height > 0 ? 1.0f / static_cast<float>(device.height) : 0.0f;
    const float bright[4] = {device.bloomThreshold, 0.5f, 0.0f, 0.0f};
    const float blurX[4] = {1.0f / static_cast<float>(state->bloomWidth), 0.0f, 0.0f, 0.0f};
    const float blurY[4] = {0.0f, 1.0f / static_cast<float>(state->bloomHeight), 0.0f, 0.0f};
    const float composite[4] = {device.exposure, device.bloomStrength,
                                device.tonemap ? 1.0f : 0.0f, device.fxaa ? 1.0f : 0.0f};
    const float compositeParams[4] = {texelX, texelY, 0.0f, 0.0f};
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    dx11EffectPass(device, *state, state->brightPs, state->hdrSrv, nullptr, state->bloomRtv[0],
                   state->bloomWidth, state->bloomHeight, bright, none);
    dx11EffectPass(device, *state, state->blurPs, state->bloomSrv[0], nullptr, state->bloomRtv[1],
                   state->bloomWidth, state->bloomHeight, blurX, none);
    dx11EffectPass(device, *state, state->blurPs, state->bloomSrv[1], nullptr, state->bloomRtv[0],
                   state->bloomWidth, state->bloomHeight, blurY, none);
    dx11EffectPass(device, *state, state->compositePs, state->hdrSrv, state->bloomSrv[0],
                   state->rtv, device.width, device.height, composite, compositeParams);
    return true;
}

void* dx11CreateMesh(Device& device, Mesh& mesh) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Mesh* result = new Dx11Mesh();
    result->indexCount = static_cast<uint32_t>(mesh.indices.size());
    const bool skinned = mesh.skinned();
    result->stride = skinned ? sizeof(SkinVertex) : sizeof(Vertex);
    const void* vertexBytes = skinned ? static_cast<const void*>(mesh.skin.data())
                                      : static_cast<const void*>(mesh.vertices.data());
    D3D11_BUFFER_DESC vertexDesc{};
    vertexDesc.ByteWidth = static_cast<UINT>(skinned ? mesh.skin.size() * sizeof(SkinVertex)
                                                     : mesh.vertices.size() * sizeof(Vertex));
    vertexDesc.Usage = D3D11_USAGE_IMMUTABLE;
    vertexDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vertexData{vertexBytes, 0, 0};
    D3D11_BUFFER_DESC indexDesc{};
    indexDesc.ByteWidth = static_cast<UINT>(mesh.indices.size() * sizeof(uint32_t));
    indexDesc.Usage = D3D11_USAGE_IMMUTABLE;
    indexDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA indexData{mesh.indices.data(), 0, 0};
    if (FAILED(state->device->CreateBuffer(&vertexDesc, &vertexData, &result->vertexBuffer)) ||
        FAILED(state->device->CreateBuffer(&indexDesc, &indexData, &result->indexBuffer))) {
        setError(device, "D3D11 mesh upload failed");
        if (result->vertexBuffer != nullptr) result->vertexBuffer->Release();
        if (result->indexBuffer != nullptr) result->indexBuffer->Release();
        delete result;
        return nullptr;
    }
    return result;
}

void dx11DestroyMesh(Device& device, Mesh& mesh) {
    (void)device;
    Dx11Mesh* gpu = static_cast<Dx11Mesh*>(mesh.gpu);
    if (gpu == nullptr) return;
    if (gpu->vertexBuffer != nullptr) gpu->vertexBuffer->Release();
    if (gpu->indexBuffer != nullptr) gpu->indexBuffer->Release();
    delete gpu;
    mesh.gpu = nullptr;
}

void* dx11CreateTexture(Device& device, Texture& texture) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Texture* result = new Dx11Texture();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(texture.width);
    desc.Height = static_cast<UINT>(texture.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{texture.rgba.data(), static_cast<UINT>(texture.width * 4), 0};
    if (FAILED(state->device->CreateTexture2D(&desc, &data, &result->texture)) ||
        FAILED(state->device->CreateShaderResourceView(result->texture, nullptr, &result->view))) {
        setError(device, "D3D11 texture upload failed");
        if (result->texture != nullptr) result->texture->Release();
        delete result;
        return nullptr;
    }
    return result;
}

void dx11DestroyTexture(Device& device, Texture& texture) {
    (void)device;
    Dx11Texture* gpu = static_cast<Dx11Texture*>(texture.gpu);
    if (gpu == nullptr) return;
    if (gpu->view != nullptr) gpu->view->Release();
    if (gpu->texture != nullptr) gpu->texture->Release();
    delete gpu;
    texture.gpu = nullptr;
}

void* dx11CreateBuffer(Device& device, RawBuffer& buffer) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Buffer* result = new Dx11Buffer();
    result->size = static_cast<uint32_t>(buffer.data.size());
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>((buffer.data.size() + 15) & ~static_cast<size_t>(15));
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = buffer.kind == 2 ? D3D11_BIND_CONSTANT_BUFFER
                                      : (buffer.kind == 1 ? D3D11_BIND_INDEX_BUFFER
                                                          : D3D11_BIND_VERTEX_BUFFER);
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(state->device->CreateBuffer(&desc, nullptr, &result->buffer))) {
        setError(device, "D3D11 buffer creation failed");
        delete result;
        return nullptr;
    }
    buffer.gpu = result;
    dx11UpdateBuffer(device, buffer);
    return result;
}

void dx11DestroyBuffer(Device& device, RawBuffer& buffer) {
    (void)device;
    Dx11Buffer* gpu = static_cast<Dx11Buffer*>(buffer.gpu);
    if (gpu == nullptr) return;
    if (gpu->buffer != nullptr) gpu->buffer->Release();
    delete gpu;
    buffer.gpu = nullptr;
}

bool dx11UpdateBuffer(Device& device, RawBuffer& buffer) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Buffer* gpu = static_cast<Dx11Buffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(state->context->Map(gpu->buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    const size_t bytes = std::min(buffer.data.size(), static_cast<size_t>(gpu->size));
    if (bytes > 0) std::memcpy(mapped.pData, buffer.data.data(), bytes);
    state->context->Unmap(gpu->buffer, 0);
    return true;
}

void* dx11CreateShader(Device& device, ShaderProgram& shader) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Shader* result = new Dx11Shader();
    const unsigned char* vsBytes = shader.defaults ? mkod_gfx3d_shaders::kVsDxbc
                                                   : shader.dxbcVs.data();
    const size_t vsSize = shader.defaults ? mkod_gfx3d_shaders::kVsDxbcSize : shader.dxbcVs.size();
    const unsigned char* psBytes = shader.defaults ? mkod_gfx3d_shaders::kPsDxbc
                                                   : shader.dxbcPs.data();
    const size_t psSize = shader.defaults ? mkod_gfx3d_shaders::kPsDxbcSize : shader.dxbcPs.size();
    if (vsSize == 0 || psSize == 0 ||
        FAILED(state->device->CreateVertexShader(vsBytes, vsSize, nullptr, &result->vs)) ||
        FAILED(state->device->CreatePixelShader(psBytes, psSize, nullptr, &result->ps)) ||
        FAILED(state->device->CreateInputLayout(kDx11Layout, 3, vsBytes, vsSize, &result->layout))) {
        setError(device, "D3D11 shader program creation failed");
        if (result->vs != nullptr) result->vs->Release();
        if (result->ps != nullptr) result->ps->Release();
        if (result->layout != nullptr) result->layout->Release();
        delete result;
        return nullptr;
    }
    return result;
}

void dx11DestroyShader(Device& device, ShaderProgram& shader) {
    (void)device;
    Dx11Shader* gpu = static_cast<Dx11Shader*>(shader.gpu);
    if (gpu == nullptr) return;
    if (gpu->vs != nullptr) gpu->vs->Release();
    if (gpu->ps != nullptr) gpu->ps->Release();
    if (gpu->layout != nullptr) gpu->layout->Release();
    delete gpu;
    shader.gpu = nullptr;
}

bool dx11BindConstants(Device& device, Dx11State& state) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    FrameConstants frame{};
    fillFrame(device, frame);
    if (FAILED(state.context->Map(state.frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    std::memcpy(mapped.pData, &frame, sizeof(frame));
    state.context->Unmap(state.frameCb, 0);
    ObjectConstants object{};
    std::memcpy(object.tint, device.tint, sizeof(object.tint));
    std::memcpy(object.params, device.objParams, sizeof(object.params));
    if (FAILED(state.context->Map(state.objectCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    std::memcpy(mapped.pData, &object, sizeof(object));
    state.context->Unmap(state.objectCb, 0);
    ID3D11Buffer* buffers[2] = {state.frameCb, state.objectCb};
    state.context->VSSetConstantBuffers(0, 2, buffers);
    state.context->PSSetConstantBuffers(0, 2, buffers);
    return true;
}

bool dx11DrawMesh(Device& device, Mesh& mesh, Texture* texture) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Mesh* gpu = static_cast<Dx11Mesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    Dx11Shader* shader =
        device.shader != nullptr ? static_cast<Dx11Shader*>(device.shader->gpu) : nullptr;
    // MKOD 1.0.7: a skinned mesh draws with the bone-blending vertex shader.
    const bool skinned = mesh.skinned() && shader == nullptr;
    state->context->VSSetShader(shader != nullptr ? shader->vs
                                                  : (skinned ? state->skinVs : state->vs),
                                nullptr, 0);
    state->context->PSSetShader(shader != nullptr ? shader->ps
                                                  : (skinned ? state->skinPs : state->ps),
                                nullptr, 0);
    state->context->IASetInputLayout(
        shader != nullptr ? shader->layout : (skinned ? state->skinLayout : state->layout));
    if (!dx11BindConstants(device, *state)) return false;
    ID3D11ShaderResourceView* views[2] = {nullptr, state->shadowSrv};
    if (texture != nullptr && texture->gpu != nullptr) {
        views[0] = static_cast<Dx11Texture*>(texture->gpu)->view;
    }
    state->context->PSSetShaderResources(0, 2, views);
    state->context->PSSetSamplers(0, 1, &state->sampler);
    const UINT stride = gpu->stride;
    const UINT offset = 0;
    state->context->IASetVertexBuffers(0, 1, &gpu->vertexBuffer, &stride, &offset);
    state->context->IASetIndexBuffer(gpu->indexBuffer, DXGI_FORMAT_R32_UINT, 0);
    state->context->DrawIndexed(gpu->indexCount, 0, 0);
    return true;
}

bool dx11DrawRaw(Device& device, RawBuffer& buffer, uint32_t first, uint32_t count) {
    Dx11State* state = static_cast<Dx11State*>(device.impl);
    Dx11Buffer* gpu = static_cast<Dx11Buffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    Dx11Shader* shader =
        device.shader != nullptr ? static_cast<Dx11Shader*>(device.shader->gpu) : nullptr;
    state->context->VSSetShader(shader != nullptr ? shader->vs : state->vs, nullptr, 0);
    state->context->PSSetShader(shader != nullptr ? shader->ps : state->ps, nullptr, 0);
    state->context->IASetInputLayout(shader != nullptr ? shader->layout : state->layout);
    if (!dx11BindConstants(device, *state)) return false;
    const UINT stride = sizeof(Vertex);
    const UINT offset = 0;
    state->context->IASetVertexBuffers(0, 1, &gpu->buffer, &stride, &offset);
    state->context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
    state->context->Draw(count, first);
    return true;
}

const BackendApi kDx11Api = {dx11Init,
                             dx11Shutdown,
                             dx11Resize,
                             dx11Begin,
                             dx11End,
                             dx11ReadPixel,
                             dx11CreateMesh,
                             dx11DestroyMesh,
                             dx11CreateTexture,
                             dx11DestroyTexture,
                             dx11CreateBuffer,
                             dx11DestroyBuffer,
                             dx11UpdateBuffer,
                             dx11CreateShader,
                             dx11DestroyShader,
                             dx11DrawMesh,
                             dx11DrawRaw,
                             dx11BeginShadow,
                             dx11DrawShadow,
                             dx11EndShadow,
                             dx11DrawSky,
                             dx11PostChain};

// ---------------------------------------------------------------------------
// Direct3D 12
// ---------------------------------------------------------------------------

struct Dx12Mesh {
    ID3D12Resource* vertexBuffer = nullptr;
    ID3D12Resource* indexBuffer = nullptr;
    D3D12_VERTEX_BUFFER_VIEW vertexView{};
    D3D12_INDEX_BUFFER_VIEW indexView{};
    uint32_t indexCount = 0;
};

struct Dx12Texture {
    ID3D12Resource* texture = nullptr;
    uint32_t srvIndex = 0;
};

struct Dx12Buffer {
    ID3D12Resource* resource = nullptr;
    uint32_t size = 0;
};

struct Dx12Shader {
    ID3D12PipelineState* pso = nullptr;
};

// MKOD 1.0.7: the first 64 shader resource views belong to the resources (the
// textures and the internal targets; slot 0 is the null view); the rest is a
// ring the draws of one frame take their (t0, t1) pairs from. A descriptor the
// command list points at must not be rewritten before the GPU has run the draw,
// so every draw gets its own pair instead of sharing one.
const uint32_t kDx12SrvSlots = 4096;
const uint32_t kDx12SrvResources = 64;
const uint32_t kDx12SrvRingBase = 64;

struct Dx12State {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    IDXGISwapChain3* swapChain = nullptr;
    ID3D12DescriptorHeap* rtvHeap = nullptr;
    uint32_t rtvSize = 0;
    ID3D12DescriptorHeap* dsvHeap = nullptr;
    ID3D12DescriptorHeap* srvHeap = nullptr;
    uint32_t srvSize = 0;
    uint32_t srvNext = 0;
    uint32_t srvRing = kDx12SrvRingBase;
    ID3D12RootSignature* rootSignature = nullptr;
    ID3D12Resource* color = nullptr;
    ID3D12Resource* depth = nullptr;
    ID3D12Resource* readback = nullptr;
    ID3D12Resource* arena = nullptr;       // per-frame upload arena for the constant buffers
    uint8_t* arenaPtr = nullptr;
    size_t arenaSize = 0;
    size_t arenaOffset = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
    D3D12_RESOURCE_STATES colorState = D3D12_RESOURCE_STATE_COMMON;
    bool recording = false;
    bool firstFrame = true;
    ID3D12PipelineState* defaultPso = nullptr;
    // --- MKOD 1.0.7: the shadow map, the HDR chain and the effect pipelines ---
    ID3D12Resource* shadow = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE shadowDsv{};
    uint32_t shadowSrv = 0;
    D3D12_RESOURCE_STATES shadowState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    ID3D12Resource* hdr = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv{};
    uint32_t hdrSrv = 0;
    D3D12_RESOURCE_STATES hdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    ID3D12Resource* bloom[2] = {nullptr, nullptr};
    D3D12_CPU_DESCRIPTOR_HANDLE bloomRtv[2]{};
    uint32_t bloomSrv[2] = {0, 0};
    D3D12_RESOURCE_STATES bloomState[2] = {D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           D3D12_RESOURCE_STATE_RENDER_TARGET};
    int32_t bloomWidth = 0;
    int32_t bloomHeight = 0;
    ID3D12PipelineState* skinPso = nullptr;
    ID3D12PipelineState* shadowPso = nullptr;
    ID3D12PipelineState* skyPso = nullptr;
    ID3D12PipelineState* brightPso = nullptr;
    ID3D12PipelineState* blurPso = nullptr;
    ID3D12PipelineState* compositePso = nullptr;
};

uint32_t dx12NextSrv(Dx12State& state) {
    const uint32_t slot = state.srvNext;
    state.srvNext = 1 + (slot % (kDx12SrvResources - 1));
    return slot;
}

void dx12WaitIdle(Dx12State& state) {
    const UINT64 value = ++state.fenceValue;
    state.queue->Signal(state.fence, value);
    if (state.fence->GetCompletedValue() < value) {
        state.fence->SetEventOnCompletion(value, state.fenceEvent);
        WaitForSingleObject(state.fenceEvent, INFINITE);
    }
}

void dx12Transition(Dx12State& state, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after) {
    if (resource == nullptr || before == after) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    state.list->ResourceBarrier(1, &barrier);
}

// Closes and executes the current command list, then waits for the GPU.
void dx12Flush(Dx12State& state) {
    if (!state.recording) return;
    state.list->Close();
    ID3D12CommandList* lists[1] = {state.list};
    state.queue->ExecuteCommandLists(1, lists);
    dx12WaitIdle(state);
    state.recording = false;
}

ID3D12Resource* dx12CreateUpload(ID3D12Device* device, size_t size, size_t* readbackSize = nullptr) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Alignment = 0;
    desc.Width = (size + 255u) & ~static_cast<size_t>(255u);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    ID3D12Resource* resource = nullptr;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&resource)))) {
        return nullptr;
    }
    if (readbackSize != nullptr) *readbackSize = static_cast<size_t>(desc.Width);
    return resource;
}

const D3D12_INPUT_ELEMENT_DESC kDx12Layout[3] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
};

// MKOD 1.0.7: the skinned vertex of `VSSkin`: three attributes plus four bone
// indices and four weights.
const D3D12_INPUT_ELEMENT_DESC kDx12SkinLayout[5] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
};

// MKOD 1.0.7: the general pipeline builder - the vertex layout, the colour
// target format (or none), the depth format and the depth state.
ID3D12PipelineState* dx12CreatePipelineEx(Dx12State& state, const unsigned char* vsBytes,
                                          size_t vsSize, const unsigned char* psBytes,
                                          size_t psSize, const D3D12_INPUT_ELEMENT_DESC* layout,
                                          UINT layoutCount, UINT renderTargets,
                                          DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat,
                                          bool depthTest, bool depthWrite) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = state.rootSignature;
    desc.VS = {vsBytes, vsSize};
    desc.PS = {psBytes, psSize};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.BlendState.RenderTarget[0].BlendEnable = FALSE;
    desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
    desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
    desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    desc.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
    desc.SampleMask = 0xFFFFFFFFu;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.FrontCounterClockwise = FALSE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthEnable = depthTest ? TRUE : FALSE;
    desc.DepthStencilState.DepthWriteMask =
        depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    desc.DepthStencilState.StencilEnable = FALSE;
    desc.InputLayout = {layout, layoutCount};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = renderTargets;
    if (renderTargets > 0) desc.RTVFormats[0] = rtvFormat;
    desc.DSVFormat = dsvFormat;
    desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pso = nullptr;
    if (FAILED(state.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)))) {
        return nullptr;
    }
    return pso;
}

ID3D12PipelineState* dx12CreatePipeline(Dx12State& state, const unsigned char* vsBytes,
                                        size_t vsSize, const unsigned char* psBytes,
                                        size_t psSize) {
    // MKOD 1.0.7: what a pipeline differs in - the vertex layout, the target
    // format (8-bit, HDR, or none for the shadow pass) and the depth state.
    struct Options {
        const D3D12_INPUT_ELEMENT_DESC* layout = kDx12Layout;
        UINT layoutCount = 3;
        UINT renderTargets = 1;
        DXGI_FORMAT rtvFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
        DXGI_FORMAT dsvFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
        bool depthTest = true;
        bool depthWrite = true;
    };
    Options options;
    return dx12CreatePipelineEx(state, vsBytes, vsSize, psBytes, psSize, options.layout,
                                options.layoutCount, options.renderTargets, options.rtvFormat,
                                options.dsvFormat, options.depthTest, options.depthWrite);
}

bool dx12CreateRootSignature(Device& device, Dx12State& state) {
    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    // MKOD 1.0.7: two textures - t0 is the surface (or the HDR scene) and t1 the
    // shadow map (or the bloom).
    srvRange.NumDescriptors = 2;
    srvRange.BaseShaderRegister = 0;
    srvRange.RegisterSpace = 0;
    srvRange.OffsetInDescriptorsFromTableStart = 0;
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    params[1].Descriptor.RegisterSpace = 0;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1;
    params[2].DescriptorTable.pDescriptorRanges = &srvRange;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (int index = 0; index < 2; ++index) {
        D3D12_STATIC_SAMPLER_DESC& sampler = samplers[index];
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MipLODBias = 0.0f;
        sampler.MaxAnisotropy = 1;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        sampler.MinLOD = 0.0f;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = static_cast<UINT>(index);
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 3;
    desc.pParameters = params;
    desc.NumStaticSamplers = 2;
    desc.pStaticSamplers = samplers;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    ID3DBlob* error = nullptr;
    const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob,
                                                   &error);
    if (FAILED(hr) || blob == nullptr) {
        setError(device, "D3D12 root signature serialisation failed");
        if (error != nullptr) error->Release();
        return false;
    }
    const HRESULT created = state.device->CreateRootSignature(
        0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&state.rootSignature));
    blob->Release();
    if (error != nullptr) error->Release();
    if (FAILED(created)) {
        setError(device, "D3D12 root signature creation failed");
        return false;
    }
    return true;
}

void dx12ReleaseTargets(Dx12State& state) {
    if (state.color != nullptr) state.color->Release();
    if (state.depth != nullptr) state.depth->Release();
    if (state.readback != nullptr) state.readback->Release();
    state.color = nullptr;
    state.depth = nullptr;
    state.readback = nullptr;
    // MKOD 1.0.7: the shadow map and the HDR chain.
    if (state.shadow != nullptr) state.shadow->Release();
    if (state.hdr != nullptr) state.hdr->Release();
    for (int i = 0; i < 2; ++i) {
        if (state.bloom[i] != nullptr) state.bloom[i]->Release();
        state.bloom[i] = nullptr;
    }
    state.shadow = nullptr;
    state.hdr = nullptr;
    state.shadowState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    state.hdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.bloomState[0] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.bloomState[1] = D3D12_RESOURCE_STATE_RENDER_TARGET;
}

bool dx12CreateTargets(Device& device, Dx12State& state, int32_t width, int32_t height) {
    dx12ReleaseTargets(state);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = static_cast<UINT64>(width);
    desc.Height = static_cast<UINT>(height);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (FAILED(state.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                     D3D12_RESOURCE_STATE_COMMON, &clear,
                                                     IID_PPV_ARGS(&state.color)))) {
        setError(device, "D3D12 colour target creation failed");
        return false;
    }
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    state.device->CreateRenderTargetView(state.color, &rtvDesc, state.rtv);
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    clear.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    clear.DepthStencil.Depth = 1.0f;
    clear.DepthStencil.Stencil = 0;
    if (FAILED(state.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                     D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                                     IID_PPV_ARGS(&state.depth)))) {
        setError(device, "D3D12 depth buffer creation failed");
        return false;
    }
    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    state.device->CreateDepthStencilView(state.depth, &dsvDesc, state.dsv);
    // The read-back buffer: one row per scanline, 256 byte aligned rows.
    const size_t rowPitch = (static_cast<size_t>(width) * 4 + 255u) & ~static_cast<size_t>(255u);
    D3D12_HEAP_PROPERTIES readHeap{};
    readHeap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC readDesc{};
    readDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readDesc.Width = rowPitch * static_cast<size_t>(height);
    readDesc.Height = 1;
    readDesc.DepthOrArraySize = 1;
    readDesc.MipLevels = 1;
    readDesc.SampleDesc.Count = 1;
    readDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(state.device->CreateCommittedResource(&readHeap, D3D12_HEAP_FLAG_NONE, &readDesc,
                                                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&state.readback)))) {
        setError(device, "D3D12 read-back buffer creation failed");
        return false;
    }
    state.colorState = D3D12_RESOURCE_STATE_COMMON;
    state.firstFrame = true;
    // MKOD 1.0.7: the shadow map (D32, depth only), the HDR scene target and the
    // two half size bloom targets.
    D3D12_HEAP_PROPERTIES effectHeap{};
    effectHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    const int32_t shadowSize = device.shadowSize > 0 ? device.shadowSize : 1024;
    D3D12_RESOURCE_DESC shadowDesc{};
    shadowDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    shadowDesc.Width = static_cast<UINT64>(shadowSize);
    shadowDesc.Height = static_cast<UINT>(shadowSize);
    shadowDesc.DepthOrArraySize = 1;
    shadowDesc.MipLevels = 1;
    shadowDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    shadowDesc.SampleDesc.Count = 1;
    shadowDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    shadowDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE shadowClear{};
    shadowClear.Format = DXGI_FORMAT_D32_FLOAT;
    shadowClear.DepthStencil.Depth = 1.0f;
    if (FAILED(state.device->CreateCommittedResource(&effectHeap, D3D12_HEAP_FLAG_NONE,
                                                     &shadowDesc,
                                                     D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                     &shadowClear, IID_PPV_ARGS(&state.shadow)))) {
        setError(device, "D3D12 shadow map creation failed");
        return false;
    }
    state.shadowDsv = state.dsv;
    state.shadowDsv.ptr += static_cast<SIZE_T>(state.device->GetDescriptorHandleIncrementSize(
                              D3D12_DESCRIPTOR_HEAP_TYPE_DSV));
    D3D12_DEPTH_STENCIL_VIEW_DESC shadowDsvDesc{};
    shadowDsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    shadowDsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    state.device->CreateDepthStencilView(state.shadow, &shadowDsvDesc, state.shadowDsv);
    // The HDR and bloom targets share one descriptor shape: RGBA16F colour.
    ID3D12Resource** targets[3] = {&state.hdr, &state.bloom[0], &state.bloom[1]};
    D3D12_CPU_DESCRIPTOR_HANDLE* views[3] = {&state.hdrRtv, &state.bloomRtv[0],
                                             &state.bloomRtv[1]};
    uint32_t* srvSlots[3] = {&state.hdrSrv, &state.bloomSrv[0], &state.bloomSrv[1]};
    state.bloomWidth = width > 1 ? width / 2 : 1;
    state.bloomHeight = height > 1 ? height / 2 : 1;
    const int32_t widths[3] = {width, state.bloomWidth, state.bloomWidth};
    const int32_t heights[3] = {height, state.bloomHeight, state.bloomHeight};
    for (int index = 0; index < 3; ++index) {
        D3D12_RESOURCE_DESC colorDesc{};
        colorDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        colorDesc.Width = static_cast<UINT64>(widths[index]);
        colorDesc.Height = static_cast<UINT>(heights[index]);
        colorDesc.DepthOrArraySize = 1;
        colorDesc.MipLevels = 1;
        colorDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        colorDesc.SampleDesc.Count = 1;
        colorDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        colorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE colorClear{};
        colorClear.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (FAILED(state.device->CreateCommittedResource(&effectHeap, D3D12_HEAP_FLAG_NONE,
                                                         &colorDesc,
                                                         D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                         &colorClear, IID_PPV_ARGS(targets[index])))) {
            setError(device, "D3D12 HDR target creation failed");
            return false;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE handle = state.rtv;
        handle.ptr += static_cast<SIZE_T>(index + 1) * state.rtvSize;
        *views[index] = handle;
        D3D12_RENDER_TARGET_VIEW_DESC targetView{};
        targetView.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        targetView.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        state.device->CreateRenderTargetView(*targets[index], &targetView, handle);
        *srvSlots[index] = dx12NextSrv(state);
        D3D12_CPU_DESCRIPTOR_HANDLE srv = state.srvHeap->GetCPUDescriptorHandleForHeapStart();
        srv.ptr += static_cast<SIZE_T>(*srvSlots[index]) * state.srvSize;
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        state.device->CreateShaderResourceView(*targets[index], &srvDesc, srv);
    }
    state.shadowSrv = dx12NextSrv(state);
    {
        D3D12_CPU_DESCRIPTOR_HANDLE srv = state.srvHeap->GetCPUDescriptorHandleForHeapStart();
        srv.ptr += static_cast<SIZE_T>(state.shadowSrv) * state.srvSize;
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        state.device->CreateShaderResourceView(state.shadow, &srvDesc, srv);
    }
    state.shadowState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    state.hdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.bloomState[0] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.bloomState[1] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    return true;
}

bool dx12Init(Device& device, std::string& info, std::string& error) {
    Dx12State* state = new Dx12State();
    device.impl = state;
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || factory == nullptr) {
        error = "DXGI factory unavailable";
        return false;
    }
    IDXGIAdapter1* chosen = nullptr;
    // The adapter the program asked for, then the discrete GPU (the most
    // dedicated memory), then the rest - a laptop renders on its fast GPU.
    const std::vector<IDXGIAdapter1*> adapters = orderedAdapters(factory);
    for (IDXGIAdapter1* adapter : adapters) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
        ID3D12Device* probe = nullptr;
        if (chosen == nullptr && !software &&
            SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&probe))) &&
            probe != nullptr) {
            probe->Release();
            chosen = adapter;
            info = toUtf8(desc.Description);
            continue;
        }
        adapter->Release();
    }
    if (chosen == nullptr) {
        // No hardware adapter: try the software adapter (WARP).
        IDXGIAdapter* warp = nullptr;
        if (SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) && warp != nullptr) {
            IDXGIAdapter1* warp1 = nullptr;
            if (SUCCEEDED(warp->QueryInterface(IID_PPV_ARGS(&warp1))) && warp1 != nullptr) {
                chosen = warp1;
                info = "Microsoft Basic Render Driver";
            }
            warp->Release();
        }
    }
    if (chosen == nullptr) {
        factory->Release();
        error = "no Direct3D 12 adapter";
        return false;
    }
    if (FAILED(D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&state->device))) ||
        state->device == nullptr) {
        chosen->Release();
        factory->Release();
        error = "D3D12 device creation failed";
        return false;
    }
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(state->device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&state->queue))) ||
        FAILED(state->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      IID_PPV_ARGS(&state->allocator))) ||
        FAILED(state->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, state->allocator,
                                                nullptr, IID_PPV_ARGS(&state->list))) ||
        FAILED(state->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state->fence)))) {
        chosen->Release();
        factory->Release();
        error = "D3D12 command objects creation failed";
        return false;
    }
    state->list->Close();
    state->fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    rtvHeapDesc.NumDescriptors = 4;   // colour, HDR scene, two bloom targets
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc{};
    dsvHeapDesc.NumDescriptors = 2;   // the scene depth and the shadow map
    dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
    srvHeapDesc.NumDescriptors = kDx12SrvSlots;
    srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(state->device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&state->rtvHeap))) ||
        FAILED(state->device->CreateDescriptorHeap(&dsvHeapDesc, IID_PPV_ARGS(&state->dsvHeap))) ||
        FAILED(state->device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&state->srvHeap)))) {
        chosen->Release();
        factory->Release();
        error = "D3D12 descriptor heap creation failed";
        return false;
    }
    state->rtvSize = state->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    state->srvSize =
        state->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    state->rtv = state->rtvHeap->GetCPUDescriptorHandleForHeapStart();
    state->dsv = state->dsvHeap->GetCPUDescriptorHandleForHeapStart();
    // Every shader resource slot starts as a null view so a draw without a
    // texture never points the descriptor table at uninitialised memory.
    D3D12_SHADER_RESOURCE_VIEW_DESC nullView{};
    nullView.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    nullView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nullView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    for (uint32_t slot = 0; slot < kDx12SrvSlots; ++slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE handle = state->srvHeap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(slot) * state->srvSize;
        state->device->CreateShaderResourceView(nullptr, &nullView, handle);
    }
    if (!dx12CreateRootSignature(device, *state)) {
        chosen->Release();
        factory->Release();
        return false;
    }
    state->defaultPso = dx12CreatePipeline(*state, mkod_gfx3d_shaders::kVsDxbc,
                                           mkod_gfx3d_shaders::kVsDxbcSize,
                                           mkod_gfx3d_shaders::kPsDxbc,
                                           mkod_gfx3d_shaders::kPsDxbcSize);
    if (state->defaultPso == nullptr) {
        chosen->Release();
        factory->Release();
        error = "D3D12 pipeline state creation failed";
        return false;
    }
    // MKOD 1.0.7: the shadow map, the HDR scene target, the two bloom targets and
    // the effect pipelines.
    state->srvNext = 1;
    if (!dx12CreateTargets(device, *state, device.width, device.height)) {
        chosen->Release();
        factory->Release();
        return false;
    }
    state->skinPso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kSkinVsDxbc,
                                          mkod_gfx3d_shaders::kSkinVsDxbcSize,
                                          mkod_gfx3d_shaders::kSkinPsDxbc,
                                          mkod_gfx3d_shaders::kSkinPsDxbcSize, kDx12SkinLayout, 5,
                                          1, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          DXGI_FORMAT_D24_UNORM_S8_UINT, true, true);
    state->shadowPso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kShadowVsDxbc,
                                            mkod_gfx3d_shaders::kShadowVsDxbcSize,
                                            mkod_gfx3d_shaders::kShadowPsDxbc,
                                            mkod_gfx3d_shaders::kShadowPsDxbcSize, kDx12Layout, 3,
                                            0, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_D32_FLOAT, true,
                                            true);
    state->skyPso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kSkyVsDxbc,
                                         mkod_gfx3d_shaders::kSkyVsDxbcSize,
                                         mkod_gfx3d_shaders::kSkyPsDxbc,
                                         mkod_gfx3d_shaders::kSkyPsDxbcSize, nullptr, 0, 1,
                                         DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT,
                                         true, false);
    state->brightPso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kBrightVsDxbc,
                                            mkod_gfx3d_shaders::kBrightVsDxbcSize,
                                            mkod_gfx3d_shaders::kBrightPsDxbc,
                                            mkod_gfx3d_shaders::kBrightPsDxbcSize, nullptr, 0, 1,
                                            DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_UNKNOWN,
                                            false, false);
    state->blurPso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kBlurVsDxbc,
                                          mkod_gfx3d_shaders::kBlurVsDxbcSize,
                                          mkod_gfx3d_shaders::kBlurPsDxbc,
                                          mkod_gfx3d_shaders::kBlurPsDxbcSize, nullptr, 0, 1,
                                          DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_UNKNOWN, false,
                                          false);
    state->compositePso = dx12CreatePipelineEx(*state, mkod_gfx3d_shaders::kCompositeVsDxbc,
                                               mkod_gfx3d_shaders::kCompositeVsDxbcSize,
                                               mkod_gfx3d_shaders::kCompositePsDxbc,
                                               mkod_gfx3d_shaders::kCompositePsDxbcSize, nullptr,
                                               0, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
                                               DXGI_FORMAT_UNKNOWN, false, false);
    if (state->skinPso == nullptr || state->shadowPso == nullptr || state->skyPso == nullptr ||
        state->brightPso == nullptr || state->blurPso == nullptr ||
        state->compositePso == nullptr) {
        chosen->Release();
        factory->Release();
        error = "D3D12 effect pipeline creation failed";
        return false;
    }
    // The arena holds the Frame and Object constants of every draw of a frame;
    // the Frame buffer is about 4.7 KB now that it carries 64 bone matrices, so
    // the arena is large enough for a few thousand draws.
    state->arenaSize = 8 * 1024 * 1024;
    state->arena = dx12CreateUpload(state->device, state->arenaSize);
    if (state->arena == nullptr ||
        FAILED(state->arena->Map(0, nullptr, reinterpret_cast<void**>(&state->arenaPtr)))) {
        chosen->Release();
        factory->Release();
        error = "D3D12 constant buffer arena creation failed";
        return false;
    }
    if (device.visible) {
        DXGI_SWAP_CHAIN_DESC1 swapDesc{};
        swapDesc.Width = static_cast<UINT>(device.width);
        swapDesc.Height = static_cast<UINT>(device.height);
        swapDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        swapDesc.SampleDesc.Count = 1;
        swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swapDesc.BufferCount = 2;
        swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1* swapChain1 = nullptr;
        if (SUCCEEDED(factory->CreateSwapChainForHwnd(state->queue, device.hwnd, &swapDesc,
                                                      nullptr, nullptr, &swapChain1)) &&
            swapChain1 != nullptr) {
            swapChain1->QueryInterface(IID_PPV_ARGS(&state->swapChain));
            swapChain1->Release();
        }
    }
    chosen->Release();
    factory->Release();
    return true;
}

void dx12Shutdown(Device& device) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr) return;
    if (state->queue != nullptr) dx12WaitIdle(*state);
    dx12ReleaseTargets(*state);
    if (state->arena != nullptr) state->arena->Release();
    if (state->defaultPso != nullptr) state->defaultPso->Release();
    if (state->skinPso != nullptr) state->skinPso->Release();
    if (state->shadowPso != nullptr) state->shadowPso->Release();
    if (state->skyPso != nullptr) state->skyPso->Release();
    if (state->brightPso != nullptr) state->brightPso->Release();
    if (state->blurPso != nullptr) state->blurPso->Release();
    if (state->compositePso != nullptr) state->compositePso->Release();
    if (state->rootSignature != nullptr) state->rootSignature->Release();
    if (state->srvHeap != nullptr) state->srvHeap->Release();
    if (state->dsvHeap != nullptr) state->dsvHeap->Release();
    if (state->rtvHeap != nullptr) state->rtvHeap->Release();
    if (state->swapChain != nullptr) state->swapChain->Release();
    if (state->list != nullptr) state->list->Release();
    if (state->allocator != nullptr) state->allocator->Release();
    if (state->fence != nullptr) state->fence->Release();
    if (state->fenceEvent != nullptr) CloseHandle(state->fenceEvent);
    if (state->queue != nullptr) state->queue->Release();
    if (state->device != nullptr) state->device->Release();
    delete state;
    device.impl = nullptr;
}

bool dx12Resize(Device& device, int32_t width, int32_t height) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr) return false;
    dx12WaitIdle(*state);
    if (state->swapChain != nullptr) {
        state->swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                        DXGI_FORMAT_UNKNOWN, 0);
    }
    return dx12CreateTargets(device, *state, width, height);
}

bool dx12Begin(Device& device, uint32_t clear) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr) return false;
    state->allocator->Reset();
    if (FAILED(state->list->Reset(state->allocator, nullptr))) {
        setError(device, "D3D12 command list reset failed");
        return false;
    }
    state->recording = true;
    // The previous frame is finished (dx12Flush waits for the GPU), so the
    // descriptor ring starts over.
    state->srvRing = kDx12SrvRingBase;
    const float color[4] = {static_cast<float>((clear >> 16) & 0xFFu) / 255.0f,
                            static_cast<float>((clear >> 8) & 0xFFu) / 255.0f,
                            static_cast<float>(clear & 0xFFu) / 255.0f,
                            static_cast<float>((clear >> 24) & 0xFFu) / 255.0f};
    // MKOD 1.0.7: with post-processing on the scene renders into the HDR target
    // and the chain at the end of the frame writes the 8-bit image.
    if (device.post) {
        dx12Transition(*state, state->hdr, state->hdrState,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->hdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        state->list->ClearRenderTargetView(state->hdrRtv, color, 0, nullptr);
        state->list->ClearDepthStencilView(state->dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0,
                                           nullptr);
        state->list->OMSetRenderTargets(1, &state->hdrRtv, FALSE, &state->dsv);
    } else {
        dx12Transition(*state, state->color, state->colorState,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->colorState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        state->list->ClearRenderTargetView(state->rtv, color, 0, nullptr);
        state->list->ClearDepthStencilView(state->dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0,
                                           nullptr);
        state->list->OMSetRenderTargets(1, &state->rtv, FALSE, &state->dsv);
    }
    D3D12_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(device.width);
    viewport.Height = static_cast<float>(device.height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    D3D12_RECT scissor{0, 0, device.width, device.height};
    state->list->RSSetViewports(1, &viewport);
    state->list->RSSetScissorRects(1, &scissor);
    ID3D12DescriptorHeap* heaps[1] = {state->srvHeap};
    state->list->SetDescriptorHeaps(1, heaps);
    state->list->SetGraphicsRootSignature(state->rootSignature);
    state->list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    state->arenaOffset = 0;
    return true;
}

bool dx12End(Device& device) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr) return false;
    dx12Transition(*state, state->color, state->colorState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    state->colorState = D3D12_RESOURCE_STATE_COPY_SOURCE;
    dx12Flush(*state);
    if (state->swapChain != nullptr) {
        state->allocator->Reset();
        if (SUCCEEDED(state->list->Reset(state->allocator, nullptr))) {
            state->recording = true;
            const UINT index = state->swapChain->GetCurrentBackBufferIndex();
            ID3D12Resource* backBuffer = nullptr;
            if (SUCCEEDED(state->swapChain->GetBuffer(index, IID_PPV_ARGS(&backBuffer))) &&
                backBuffer != nullptr) {
                dx12Transition(*state, backBuffer, D3D12_RESOURCE_STATE_PRESENT,
                               D3D12_RESOURCE_STATE_COPY_DEST);
                D3D12_TEXTURE_COPY_LOCATION source{};
                source.pResource = state->color;
                source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                source.SubresourceIndex = 0;
                D3D12_TEXTURE_COPY_LOCATION destination{};
                destination.pResource = backBuffer;
                destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                destination.SubresourceIndex = 0;
                state->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
                dx12Transition(*state, backBuffer, D3D12_RESOURCE_STATE_COPY_DEST,
                               D3D12_RESOURCE_STATE_PRESENT);
                dx12Flush(*state);
                backBuffer->Release();
                state->swapChain->Present(1, 0);
            } else {
                dx12Flush(*state);
            }
        }
    }
    return true;
}

bool dx12ReadPixel(Device& device, int32_t x, int32_t y, uint32_t& color) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->recording) return false;
    if (x < 0 || y < 0 || x >= device.width || y >= device.height) return false;
    const size_t rowPitch =
        (static_cast<size_t>(device.width) * 4 + 255u) & ~static_cast<size_t>(255u);
    state->allocator->Reset();
    if (FAILED(state->list->Reset(state->allocator, nullptr))) return false;
    state->recording = true;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = state->color;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    source.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = state->readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = 0;
    destination.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    destination.PlacedFootprint.Footprint.Width = static_cast<UINT>(device.width);
    destination.PlacedFootprint.Footprint.Height = static_cast<UINT>(device.height);
    destination.PlacedFootprint.Footprint.Depth = 1;
    destination.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(rowPitch);
    state->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    dx12Flush(*state);
    void* mapped = nullptr;
    if (FAILED(state->readback->Map(0, nullptr, &mapped)) || mapped == nullptr) return false;
    const uint8_t* row = static_cast<const uint8_t*>(mapped) + static_cast<size_t>(y) * rowPitch +
                         static_cast<size_t>(x) * 4;
    color = packArgb(row[2], row[1], row[0], row[3]);
    state->readback->Unmap(0, nullptr);
    return true;
}

// Copies the Frame and Object constants into the per-frame upload arena and
// points root parameters 0 and 1 at the fresh copies.
bool dx12BindConstants(Device& device, Dx12State& state) {
    const size_t frameSize = (mkod_gfx3d_shaders::kFrameSize + 255u) & ~static_cast<size_t>(255u);
    const size_t objectSize = (mkod_gfx3d_shaders::kObjectSize + 255u) & ~static_cast<size_t>(255u);
    if (state.arenaOffset + frameSize + objectSize > state.arenaSize) return false;
    const size_t frameOffset = state.arenaOffset;
    state.arenaOffset += frameSize;
    const size_t objectOffset = state.arenaOffset;
    state.arenaOffset += objectSize;
    FrameConstants frame{};
    fillFrame(device, frame);
    std::memcpy(state.arenaPtr + frameOffset, &frame, sizeof(frame));
    ObjectConstants object{};
    std::memcpy(object.tint, device.tint, sizeof(object.tint));
    std::memcpy(object.params, device.objParams, sizeof(object.params));
    std::memcpy(state.arenaPtr + objectOffset, &object, sizeof(object));
    const D3D12_GPU_VIRTUAL_ADDRESS base = state.arena->GetGPUVirtualAddress();
    state.list->SetGraphicsRootConstantBufferView(0, base + frameOffset);
    state.list->SetGraphicsRootConstantBufferView(1, base + objectOffset);
    return true;
}

void* dx12CreateMesh(Device& device, Mesh& mesh) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->recording) return nullptr;
    const bool skinned = mesh.skinned();
    const size_t vertexBytes = skinned ? mesh.skin.size() * sizeof(SkinVertex)
                                       : mesh.vertices.size() * sizeof(Vertex);
    const size_t indexBytes = mesh.indices.size() * sizeof(uint32_t);
    ID3D12Resource* vertexBuffer = dx12CreateUpload(state->device, vertexBytes);
    ID3D12Resource* indexBuffer = dx12CreateUpload(state->device, indexBytes);
    void* mapped = nullptr;
    if (vertexBuffer == nullptr || indexBuffer == nullptr ||
        FAILED(vertexBuffer->Map(0, nullptr, &mapped))) {
        if (vertexBuffer != nullptr) vertexBuffer->Release();
        if (indexBuffer != nullptr) indexBuffer->Release();
        setError(device, "D3D12 mesh upload failed");
        return nullptr;
    }
    std::memcpy(mapped, skinned ? static_cast<const void*>(mesh.skin.data())
                                : static_cast<const void*>(mesh.vertices.data()),
                vertexBytes);
    vertexBuffer->Unmap(0, nullptr);
    if (FAILED(indexBuffer->Map(0, nullptr, &mapped))) {
        vertexBuffer->Release();
        indexBuffer->Release();
        setError(device, "D3D12 mesh upload failed");
        return nullptr;
    }
    std::memcpy(mapped, mesh.indices.data(), indexBytes);
    indexBuffer->Unmap(0, nullptr);
    Dx12Mesh* result = new Dx12Mesh();
    result->vertexBuffer = vertexBuffer;
    result->indexBuffer = indexBuffer;
    result->indexCount = static_cast<uint32_t>(mesh.indices.size());
    result->vertexView.BufferLocation = vertexBuffer->GetGPUVirtualAddress();
    result->vertexView.SizeInBytes = static_cast<UINT>(vertexBytes);
    result->vertexView.StrideInBytes = skinned ? sizeof(SkinVertex) : sizeof(Vertex);
    result->indexView.BufferLocation = indexBuffer->GetGPUVirtualAddress();
    result->indexView.SizeInBytes = static_cast<UINT>(indexBytes);
    result->indexView.Format = DXGI_FORMAT_R32_UINT;
    return result;
}

void dx12DestroyMesh(Device& device, Mesh& mesh) {
    (void)device;
    Dx12Mesh* gpu = static_cast<Dx12Mesh*>(mesh.gpu);
    if (gpu == nullptr) return;
    if (gpu->vertexBuffer != nullptr) gpu->vertexBuffer->Release();
    if (gpu->indexBuffer != nullptr) gpu->indexBuffer->Release();
    delete gpu;
    mesh.gpu = nullptr;
}

void* dx12CreateTexture(Device& device, Texture& texture) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->recording) return nullptr;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = static_cast<UINT64>(texture.width);
    desc.Height = static_cast<UINT>(texture.height);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    ID3D12Resource* resource = nullptr;
    if (FAILED(state->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(&resource)))) {
        setError(device, "D3D12 texture creation failed");
        return nullptr;
    }
    const size_t rowPitch =
        (static_cast<size_t>(texture.width) * 4 + 255u) & ~static_cast<size_t>(255u);
    ID3D12Resource* upload =
        dx12CreateUpload(state->device, rowPitch * static_cast<size_t>(texture.height));
    uint8_t* mapped = nullptr;
    if (upload == nullptr || FAILED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
        if (upload != nullptr) upload->Release();
        resource->Release();
        setError(device, "D3D12 texture upload failed");
        return nullptr;
    }
    for (int32_t row = 0; row < texture.height; ++row) {
        std::memcpy(mapped + static_cast<size_t>(row) * rowPitch,
                    texture.rgba.data() +
                        static_cast<size_t>(row) * static_cast<size_t>(texture.width) * 4,
                    static_cast<size_t>(texture.width) * 4);
    }
    upload->Unmap(0, nullptr);
    state->allocator->Reset();
    if (FAILED(state->list->Reset(state->allocator, nullptr))) {
        upload->Release();
        resource->Release();
        setError(device, "D3D12 texture upload failed");
        return nullptr;
    }
    state->recording = true;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = upload;
    source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    source.PlacedFootprint.Offset = 0;
    source.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    source.PlacedFootprint.Footprint.Width = static_cast<UINT>(texture.width);
    source.PlacedFootprint.Footprint.Height = static_cast<UINT>(texture.height);
    source.PlacedFootprint.Footprint.Depth = 1;
    source.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(rowPitch);
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = resource;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destination.SubresourceIndex = 0;
    state->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    dx12Transition(*state, resource, D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    dx12Flush(*state);
    upload->Release();
    Dx12Texture* result = new Dx12Texture();
    result->texture = resource;
    result->srvIndex = dx12NextSrv(*state);
    D3D12_CPU_DESCRIPTOR_HANDLE handle = state->srvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(result->srvIndex) * state->srvSize;
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    state->device->CreateShaderResourceView(resource, &srvDesc, handle);
    return result;
}

void dx12DestroyTexture(Device& device, Texture& texture) {
    (void)device;
    Dx12Texture* gpu = static_cast<Dx12Texture*>(texture.gpu);
    if (gpu == nullptr) return;
    if (gpu->texture != nullptr) gpu->texture->Release();
    delete gpu;
    texture.gpu = nullptr;
}

void* dx12CreateBuffer(Device& device, RawBuffer& buffer) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->recording || buffer.data.empty()) return nullptr;
    ID3D12Resource* resource = dx12CreateUpload(state->device, buffer.data.size());
    void* mapped = nullptr;
    if (resource == nullptr || FAILED(resource->Map(0, nullptr, &mapped))) {
        if (resource != nullptr) resource->Release();
        setError(device, "D3D12 buffer creation failed");
        return nullptr;
    }
    std::memcpy(mapped, buffer.data.data(), buffer.data.size());
    resource->Unmap(0, nullptr);
    Dx12Buffer* result = new Dx12Buffer();
    result->resource = resource;
    result->size = static_cast<uint32_t>(buffer.data.size());
    buffer.gpu = result;
    return result;
}

void dx12DestroyBuffer(Device& device, RawBuffer& buffer) {
    (void)device;
    Dx12Buffer* gpu = static_cast<Dx12Buffer*>(buffer.gpu);
    if (gpu == nullptr) return;
    if (gpu->resource != nullptr) gpu->resource->Release();
    delete gpu;
    buffer.gpu = nullptr;
}

bool dx12UpdateBuffer(Device& device, RawBuffer& buffer) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    Dx12Buffer* gpu = static_cast<Dx12Buffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    if (state->recording) dx12Flush(*state);
    void* mapped = nullptr;
    if (FAILED(gpu->resource->Map(0, nullptr, &mapped))) return false;
    const size_t bytes = std::min(buffer.data.size(), static_cast<size_t>(gpu->size));
    if (bytes > 0) std::memcpy(mapped, buffer.data.data(), bytes);
    gpu->resource->Unmap(0, nullptr);
    return true;
}

void* dx12CreateShader(Device& device, ShaderProgram& shader) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr) return nullptr;
    const unsigned char* vsBytes =
        shader.defaults ? mkod_gfx3d_shaders::kVsDxbc : shader.dxbcVs.data();
    const size_t vsSize = shader.defaults ? mkod_gfx3d_shaders::kVsDxbcSize : shader.dxbcVs.size();
    const unsigned char* psBytes =
        shader.defaults ? mkod_gfx3d_shaders::kPsDxbc : shader.dxbcPs.data();
    const size_t psSize = shader.defaults ? mkod_gfx3d_shaders::kPsDxbcSize : shader.dxbcPs.size();
    if (vsSize == 0 || psSize == 0) return nullptr;
    Dx12Shader* result = new Dx12Shader();
    result->pso = dx12CreatePipeline(*state, vsBytes, vsSize, psBytes, psSize);
    if (result->pso == nullptr) {
        delete result;
        setError(device, "D3D12 pipeline state creation failed");
        return nullptr;
    }
    return result;
}

void dx12DestroyShader(Device& device, ShaderProgram& shader) {
    (void)device;
    Dx12Shader* gpu = static_cast<Dx12Shader*>(shader.gpu);
    if (gpu == nullptr) return;
    if (gpu->pso != nullptr) gpu->pso->Release();
    delete gpu;
    shader.gpu = nullptr;
}

// Copies two shader resource views into a fresh pair of the ring and points the
// root signature at it: slot `first` becomes t0 and slot `second` t1. Every
// draw takes its own pair, so a later draw never rewrites the descriptors an
// earlier one still has to read.
void dx12BindSrvPair(Dx12State& state, uint32_t first, uint32_t second) {
    if (state.srvRing + 2 > kDx12SrvSlots) state.srvRing = kDx12SrvRingBase;
    const uint32_t slot = state.srvRing;
    state.srvRing += 2;
    const D3D12_CPU_DESCRIPTOR_HANDLE base = state.srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE target = base;
    target.ptr += static_cast<SIZE_T>(slot) * state.srvSize;
    D3D12_CPU_DESCRIPTOR_HANDLE source = base;
    source.ptr += static_cast<SIZE_T>(first) * state.srvSize;
    state.device->CopyDescriptorsSimple(1, target, source,
                                        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    source = base;
    source.ptr += static_cast<SIZE_T>(second) * state.srvSize;
    target.ptr += state.srvSize;
    state.device->CopyDescriptorsSimple(1, target, source,
                                        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = state.srvHeap->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += static_cast<UINT64>(slot) * state.srvSize;
    state.list->SetGraphicsRootDescriptorTable(2, gpu);
}

bool dx12PrepareDraw(Device& device, Dx12State& state, Texture* texture) {
    Dx12Shader* shader =
        device.shader != nullptr ? static_cast<Dx12Shader*>(device.shader->gpu) : nullptr;
    state.list->SetPipelineState(shader != nullptr && shader->pso != nullptr ? shader->pso
                                                                            : state.defaultPso);
    if (!dx12BindConstants(device, state)) return false;
    uint32_t slot = 0;   // the null view
    if (texture != nullptr && texture->gpu != nullptr) {
        slot = static_cast<Dx12Texture*>(texture->gpu)->srvIndex;
    }
    dx12BindSrvPair(state, slot, state.shadowSrv);
    return true;
}

bool dx12DrawMesh(Device& device, Mesh& mesh, Texture* texture) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    Dx12Mesh* gpu = static_cast<Dx12Mesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording) return false;
    if (!dx12PrepareDraw(device, *state, texture)) return false;
    // MKOD 1.0.7: a skinned mesh swaps in the bone-blending pipeline.
    if (mesh.skinned() && device.shader == nullptr && state->skinPso != nullptr) {
        state->list->SetPipelineState(state->skinPso);
    }
    state->list->IASetVertexBuffers(0, 1, &gpu->vertexView);
    state->list->IASetIndexBuffer(&gpu->indexView);
    state->list->DrawIndexedInstanced(gpu->indexCount, 1, 0, 0, 0);
    return true;
}

bool dx12DrawRaw(Device& device, RawBuffer& buffer, uint32_t first, uint32_t count) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    Dx12Buffer* gpu = static_cast<Dx12Buffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording) return false;
    if (!dx12PrepareDraw(device, *state, nullptr)) return false;
    D3D12_VERTEX_BUFFER_VIEW view{};
    view.BufferLocation = gpu->resource->GetGPUVirtualAddress();
    view.SizeInBytes = gpu->size;
    view.StrideInBytes = sizeof(Vertex);
    state->list->IASetVertexBuffers(0, 1, &view);
    state->list->DrawInstanced(count, 1, first, 0);
    return true;
}

// --- MKOD 1.0.7: the shadow pass, the skybox and the post-processing chain ----

// Switches the command list to the shadow map: depth only, no colour target.
bool dx12BeginShadow(Device& device) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->shadow == nullptr || !state->recording) return false;
    dx12Transition(*state, state->shadow, state->shadowState,
                   D3D12_RESOURCE_STATE_DEPTH_WRITE);
    state->shadowState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    state->list->ClearDepthStencilView(state->shadowDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0,
                                       nullptr);
    state->list->OMSetRenderTargets(0, nullptr, FALSE, &state->shadowDsv);
    const int32_t size = device.shadowSize > 0 ? device.shadowSize : 1024;
    D3D12_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(size);
    viewport.Height = static_cast<float>(size);
    viewport.MaxDepth = 1.0f;
    D3D12_RECT scissor{0, 0, size, size};
    state->list->RSSetViewports(1, &viewport);
    state->list->RSSetScissorRects(1, &scissor);
    return true;
}

// One caster into the shadow map.
bool dx12DrawShadow(Device& device, Mesh& mesh) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    Dx12Mesh* gpu = static_cast<Dx12Mesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording || state->shadowPso == nullptr) {
        return false;
    }
    state->list->SetPipelineState(state->shadowPso);
    if (!dx12BindConstants(device, *state)) return false;
    dx12BindSrvPair(*state, 0, 0);
    state->list->IASetVertexBuffers(0, 1, &gpu->vertexView);
    state->list->IASetIndexBuffer(&gpu->indexView);
    state->list->DrawIndexedInstanced(gpu->indexCount, 1, 0, 0, 0);
    return true;
}

// Back to the scene target (the HDR one when post-processing is on).
bool dx12EndShadow(Device& device) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || !state->recording) return false;
    if (state->shadowState == D3D12_RESOURCE_STATE_DEPTH_WRITE) {
        dx12Transition(*state, state->shadow, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        state->shadowState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    if (device.post) {
        dx12Transition(*state, state->hdr, state->hdrState,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->hdrState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        state->list->OMSetRenderTargets(1, &state->hdrRtv, FALSE, &state->dsv);
    } else {
        dx12Transition(*state, state->color, state->colorState,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        state->colorState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        state->list->OMSetRenderTargets(1, &state->rtv, FALSE, &state->dsv);
    }
    D3D12_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(device.width);
    viewport.Height = static_cast<float>(device.height);
    viewport.MaxDepth = 1.0f;
    D3D12_RECT scissor{0, 0, device.width, device.height};
    state->list->RSSetViewports(1, &viewport);
    state->list->RSSetScissorRects(1, &scissor);
    return true;
}

// The skybox: one triangle over the screen, the depth test keeps the scene.
bool dx12DrawSky(Device& device, Texture* atlas) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || atlas == nullptr || atlas->gpu == nullptr || !state->recording ||
        state->skyPso == nullptr) {
        return false;
    }
    state->list->SetPipelineState(state->skyPso);
    if (!dx12BindConstants(device, *state)) return false;
    dx12BindSrvPair(*state, static_cast<Dx12Texture*>(atlas->gpu)->srvIndex, state->shadowSrv);
    state->list->DrawInstanced(3, 1, 0, 0);
    return true;
}

// One fullscreen pass of the post-processing chain: `sourceSrv` is t0 and
// `extraSrv` t1, the result lands in `target`.
bool dx12EffectPass(Device& device, Dx12State& state, ID3D12PipelineState* pso,
                    ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE targetView,
                    D3D12_RESOURCE_STATES& targetState, int32_t width, int32_t height,
                    uint32_t sourceSrv, uint32_t extraSrv, const float tint[4],
                    const float params[4]) {
    if (pso == nullptr) return false;
    dx12Transition(state, target, targetState, D3D12_RESOURCE_STATE_RENDER_TARGET);
    targetState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.list->OMSetRenderTargets(1, &targetView, FALSE, nullptr);
    D3D12_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MaxDepth = 1.0f;
    D3D12_RECT scissor{0, 0, width, height};
    state.list->RSSetViewports(1, &viewport);
    state.list->RSSetScissorRects(1, &scissor);
    state.list->SetPipelineState(pso);
    // The scalars of the pass go through the Object constant buffer.
    const size_t frameSize = (mkod_gfx3d_shaders::kFrameSize + 255u) & ~static_cast<size_t>(255u);
    const size_t objectSize = (mkod_gfx3d_shaders::kObjectSize + 255u) & ~static_cast<size_t>(255u);
    if (state.arenaOffset + frameSize + objectSize > state.arenaSize) return false;
    const size_t frameOffset = state.arenaOffset;
    state.arenaOffset += frameSize;
    const size_t objectOffset = state.arenaOffset;
    state.arenaOffset += objectSize;
    FrameConstants frame{};
    fillFrame(device, frame);
    std::memcpy(state.arenaPtr + frameOffset, &frame, sizeof(frame));
    ObjectConstants object{};
    std::memcpy(object.tint, tint, sizeof(object.tint));
    std::memcpy(object.params, params, sizeof(object.params));
    std::memcpy(state.arenaPtr + objectOffset, &object, sizeof(object));
    const D3D12_GPU_VIRTUAL_ADDRESS base = state.arena->GetGPUVirtualAddress();
    state.list->SetGraphicsRootConstantBufferView(0, base + frameOffset);
    state.list->SetGraphicsRootConstantBufferView(1, base + objectOffset);
    dx12BindSrvPair(state, sourceSrv, extraSrv);
    state.list->DrawInstanced(3, 1, 0, 0);
    // The target has to be readable by the next pass.
    dx12Transition(state, target, D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    targetState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    return true;
}

// The HDR chain: bright pass, blur across and back, then the composite into the
// 8-bit colour target.
bool dx12PostChain(Device& device) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (state == nullptr || state->hdr == nullptr || !state->recording) return false;
    dx12Transition(*state, state->hdr, state->hdrState,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    state->hdrState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const float texelX = device.width > 0 ? 1.0f / static_cast<float>(device.width) : 0.0f;
    const float texelY = device.height > 0 ? 1.0f / static_cast<float>(device.height) : 0.0f;
    const float bright[4] = {device.bloomThreshold, 0.5f, 0.0f, 0.0f};
    const float blurX[4] = {1.0f / static_cast<float>(state->bloomWidth), 0.0f, 0.0f, 0.0f};
    const float blurY[4] = {0.0f, 1.0f / static_cast<float>(state->bloomHeight), 0.0f, 0.0f};
    const float composite[4] = {device.exposure, device.bloomStrength,
                                device.tonemap ? 1.0f : 0.0f, device.fxaa ? 1.0f : 0.0f};
    const float compositeParams[4] = {texelX, texelY, 0.0f, 0.0f};
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    dx12EffectPass(device, *state, state->brightPso, state->bloom[0], state->bloomRtv[0],
                   state->bloomState[0], state->bloomWidth, state->bloomHeight, state->hdrSrv,
                   state->hdrSrv, bright, none);
    dx12EffectPass(device, *state, state->blurPso, state->bloom[1], state->bloomRtv[1],
                   state->bloomState[1], state->bloomWidth, state->bloomHeight,
                   state->bloomSrv[0], state->bloomSrv[0], blurX, none);
    dx12EffectPass(device, *state, state->blurPso, state->bloom[0], state->bloomRtv[0],
                   state->bloomState[0], state->bloomWidth, state->bloomHeight,
                   state->bloomSrv[1], state->bloomSrv[1], blurY, none);
    dx12EffectPass(device, *state, state->compositePso, state->color, state->rtv,
                   state->colorState, device.width, device.height, state->hdrSrv,
                   state->bloomSrv[0], composite, compositeParams);
    return true;
}

const BackendApi kDx12Api = {dx12Init,
                             dx12Shutdown,
                             dx12Resize,
                             dx12Begin,
                             dx12End,
                             dx12ReadPixel,
                             dx12CreateMesh,
                             dx12DestroyMesh,
                             dx12CreateTexture,
                             dx12DestroyTexture,
                             dx12CreateBuffer,
                             dx12DestroyBuffer,
                             dx12UpdateBuffer,
                             dx12CreateShader,
                             dx12DestroyShader,
                             dx12DrawMesh,
                             dx12DrawRaw,
                             dx12BeginShadow,
                             dx12DrawShadow,
                             dx12EndShadow,
                             dx12DrawSky,
                             dx12PostChain};

// ---------------------------------------------------------------------------
// OpenGL 3.3 (loaded at run time from opengl32.dll)
// ---------------------------------------------------------------------------

// GL constants the backend uses (the GL 1.1 header only knows a few of them).
const unsigned int kGlDepthBufferBit = 0x0100;
const unsigned int kGlColorBufferBit = 0x4000;
const unsigned int kGlDepthTest = 0x0B71;
const unsigned int kGlLequal = 0x0203;
const unsigned int kGlTriangles = 0x0004;
const unsigned int kGlUnsignedInt = 0x1405;
const unsigned int kGlFloat = 0x1406;
const unsigned int kGlUnsignedByte = 0x1401;
const unsigned int kGlArrayBuffer = 0x8892;
const unsigned int kGlElementArrayBuffer = 0x8893;
const unsigned int kGlUniformBuffer = 0x8A11;
const unsigned int kGlDynamicDraw = 0x88E8;
const unsigned int kGlStaticDraw = 0x88E4;
const unsigned int kGlVertexShader = 0x8B31;
const unsigned int kGlFragmentShader = 0x8B30;
const unsigned int kGlCompileStatus = 0x8B81;
const unsigned int kGlLinkStatus = 0x8B82;
const unsigned int kGlFramebuffer = 0x8D40;
const unsigned int kGlRenderbuffer = 0x8D41;
const unsigned int kGlColorAttachment0 = 0x8CE0;
const unsigned int kGlDepthAttachment = 0x8D00;
const unsigned int kGlDepthComponent24 = 0x81A6;
const unsigned int kGlFramebufferComplete = 0x8CD5;
const unsigned int kGlTexture0 = 0x84C0;
const unsigned int kGlTexture2D = 0x0DE1;
const unsigned int kGlRgba = 0x1908;
const unsigned int kGlRgba8 = 0x8058;
const unsigned int kGlTextureMinFilter = 0x2801;
const unsigned int kGlTextureMagFilter = 0x2800;
const unsigned int kGlTextureWrapS = 0x2802;
const unsigned int kGlTextureWrapT = 0x2803;
const unsigned int kGlLinear = 0x2601;
const unsigned int kGlClampToEdge = 0x812F;
const unsigned int kGlUnpackAlignment = 0x0CF5;
const unsigned int kGlPackAlignment = 0x0D05;
const unsigned int kGlReadFramebuffer = 0x8CA9;
const unsigned int kGlDrawFramebuffer = 0x8CA6;
// MKOD 1.0.7: the depth texture and HDR targets of the effect chain.
const unsigned int kGlDepthComponent32F = 0x8CAC;
const unsigned int kGlDepthComponent = 0x1902;
const unsigned int kGlNearest = 0x2600;
const unsigned int kGlRgba16F = 0x881A;
const unsigned int kGlNone = 0;
const unsigned int kGlTexture1 = 0x84C1;

// Every GL entry point the backend needs. They are resolved at run time, so no
// import library beyond opengl32.lib is needed and a machine without a context
// simply reports OpenGL as unavailable.
struct GlApi {
    HGLRC(WINAPI* createContext)(HDC) = nullptr;
    BOOL(WINAPI* deleteContext)(HGLRC) = nullptr;
    BOOL(WINAPI* makeCurrent)(HDC, HGLRC) = nullptr;
    const unsigned char*(WINAPI* getString)(unsigned int) = nullptr;
    void(WINAPI* viewport)(int, int, int, int) = nullptr;
    void(WINAPI* clearColor)(float, float, float, float) = nullptr;
    void(WINAPI* clear)(unsigned int) = nullptr;
    void(WINAPI* enable)(unsigned int) = nullptr;
    void(WINAPI* depthFunc)(unsigned int) = nullptr;
    void(WINAPI* readPixels)(int, int, int, int, unsigned int, unsigned int, void*) = nullptr;
    void(WINAPI* finish)(void) = nullptr;
    void(WINAPI* pixelStorei)(unsigned int, int) = nullptr;
    void(WINAPI* genBuffers)(int, unsigned int*) = nullptr;
    void(WINAPI* bindBuffer)(unsigned int, unsigned int) = nullptr;
    void(WINAPI* bufferData)(unsigned int, ptrdiff_t, const void*, unsigned int) = nullptr;
    void(WINAPI* bindBufferBase)(unsigned int, unsigned int, unsigned int) = nullptr;
    void(WINAPI* deleteBuffers)(int, const unsigned int*) = nullptr;
    void(WINAPI* genVertexArrays)(int, unsigned int*) = nullptr;
    void(WINAPI* bindVertexArray)(unsigned int) = nullptr;
    void(WINAPI* deleteVertexArrays)(int, const unsigned int*) = nullptr;
    void(WINAPI* enableVertexAttribArray)(unsigned int) = nullptr;
    void(WINAPI* vertexAttribPointer)(unsigned int, int, unsigned int, unsigned char, int,
                                      const void*) = nullptr;
    void(WINAPI* genTextures)(int, unsigned int*) = nullptr;
    void(WINAPI* bindTexture)(unsigned int, unsigned int) = nullptr;
    void(WINAPI* texImage2D)(unsigned int, int, int, int, int, int, unsigned int, unsigned int,
                             const void*) = nullptr;
    void(WINAPI* texParameteri)(unsigned int, unsigned int, int) = nullptr;
    void(WINAPI* deleteTextures)(int, const unsigned int*) = nullptr;
    void(WINAPI* activeTexture)(unsigned int) = nullptr;
    void(WINAPI* genFramebuffers)(int, unsigned int*) = nullptr;
    void(WINAPI* bindFramebuffer)(unsigned int, unsigned int) = nullptr;
    void(WINAPI* framebufferTexture2D)(unsigned int, unsigned int, unsigned int, unsigned int,
                                       int) = nullptr;
    void(WINAPI* framebufferRenderbuffer)(unsigned int, unsigned int, unsigned int,
                                          unsigned int) = nullptr;
    void(WINAPI* genRenderbuffers)(int, unsigned int*) = nullptr;
    void(WINAPI* bindRenderbuffer)(unsigned int, unsigned int) = nullptr;
    void(WINAPI* renderbufferStorage)(unsigned int, unsigned int, int, int) = nullptr;
    unsigned int(WINAPI* checkFramebufferStatus)(unsigned int) = nullptr;
    void(WINAPI* blitFramebuffer)(int, int, int, int, int, int, int, int, unsigned int,
                                  unsigned int) = nullptr;
    void(WINAPI* deleteFramebuffers)(int, const unsigned int*) = nullptr;
    void(WINAPI* deleteRenderbuffers)(int, const unsigned int*) = nullptr;
    unsigned int(WINAPI* createShader)(unsigned int) = nullptr;
    void(WINAPI* shaderSource)(unsigned int, int, const char* const*, const int*) = nullptr;
    void(WINAPI* compileShader)(unsigned int) = nullptr;
    void(WINAPI* getShaderiv)(unsigned int, unsigned int, int*) = nullptr;
    void(WINAPI* getShaderInfoLog)(unsigned int, int, int*, char*) = nullptr;
    void(WINAPI* deleteShader)(unsigned int) = nullptr;
    unsigned int(WINAPI* createProgram)(void) = nullptr;
    void(WINAPI* attachShader)(unsigned int, unsigned int) = nullptr;
    void(WINAPI* linkProgram)(unsigned int) = nullptr;
    void(WINAPI* getProgramiv)(unsigned int, unsigned int, int*) = nullptr;
    void(WINAPI* getProgramInfoLog)(unsigned int, int, int*, char*) = nullptr;
    void(WINAPI* useProgram)(unsigned int) = nullptr;
    void(WINAPI* deleteProgram)(unsigned int) = nullptr;
    unsigned int(WINAPI* getUniformBlockIndex)(unsigned int, const char*) = nullptr;
    void(WINAPI* uniformBlockBinding)(unsigned int, unsigned int, unsigned int) = nullptr;
    int(WINAPI* getUniformLocation)(unsigned int, const char*) = nullptr;
    void(WINAPI* uniform1i)(int, int) = nullptr;
    void(WINAPI* drawElements)(unsigned int, int, unsigned int, const void*) = nullptr;
    void(WINAPI* drawArrays)(unsigned int, int, int) = nullptr;
    // MKOD 1.0.7: the effect passes - a depth-only target, several colour
    // attachments and the integer attribute of a skinned vertex.
    void(WINAPI* drawBuffers)(int, const unsigned int*) = nullptr;
    void(WINAPI* disable)(unsigned int) = nullptr;
    void(WINAPI* depthMask)(unsigned char) = nullptr;
    void(WINAPI* vertexAttribIPointer)(unsigned int, int, unsigned int, int, const void*) = nullptr;
};

struct GlEntry {
    const char* name;
    size_t offset;
};
#define MK_GL_ENTRY(field, glName) {glName, offsetof(GlApi, field)}

const GlEntry kGlEntries[] = {
    MK_GL_ENTRY(createContext, "wglCreateContext"),
    MK_GL_ENTRY(deleteContext, "wglDeleteContext"),
    MK_GL_ENTRY(makeCurrent, "wglMakeCurrent"),
    MK_GL_ENTRY(getString, "glGetString"),
    MK_GL_ENTRY(viewport, "glViewport"),
    MK_GL_ENTRY(clearColor, "glClearColor"),
    MK_GL_ENTRY(clear, "glClear"),
    MK_GL_ENTRY(enable, "glEnable"),
    MK_GL_ENTRY(depthFunc, "glDepthFunc"),
    MK_GL_ENTRY(readPixels, "glReadPixels"),
    MK_GL_ENTRY(finish, "glFinish"),
    MK_GL_ENTRY(pixelStorei, "glPixelStorei"),
    MK_GL_ENTRY(genBuffers, "glGenBuffers"),
    MK_GL_ENTRY(bindBuffer, "glBindBuffer"),
    MK_GL_ENTRY(bufferData, "glBufferData"),
    MK_GL_ENTRY(bindBufferBase, "glBindBufferBase"),
    MK_GL_ENTRY(deleteBuffers, "glDeleteBuffers"),
    MK_GL_ENTRY(genVertexArrays, "glGenVertexArrays"),
    MK_GL_ENTRY(bindVertexArray, "glBindVertexArray"),
    MK_GL_ENTRY(deleteVertexArrays, "glDeleteVertexArrays"),
    MK_GL_ENTRY(enableVertexAttribArray, "glEnableVertexAttribArray"),
    MK_GL_ENTRY(vertexAttribPointer, "glVertexAttribPointer"),
    MK_GL_ENTRY(genTextures, "glGenTextures"),
    MK_GL_ENTRY(bindTexture, "glBindTexture"),
    MK_GL_ENTRY(texImage2D, "glTexImage2D"),
    MK_GL_ENTRY(texParameteri, "glTexParameteri"),
    MK_GL_ENTRY(deleteTextures, "glDeleteTextures"),
    MK_GL_ENTRY(activeTexture, "glActiveTexture"),
    MK_GL_ENTRY(genFramebuffers, "glGenFramebuffers"),
    MK_GL_ENTRY(bindFramebuffer, "glBindFramebuffer"),
    MK_GL_ENTRY(framebufferTexture2D, "glFramebufferTexture2D"),
    MK_GL_ENTRY(framebufferRenderbuffer, "glFramebufferRenderbuffer"),
    MK_GL_ENTRY(genRenderbuffers, "glGenRenderbuffers"),
    MK_GL_ENTRY(bindRenderbuffer, "glBindRenderbuffer"),
    MK_GL_ENTRY(renderbufferStorage, "glRenderbufferStorage"),
    MK_GL_ENTRY(checkFramebufferStatus, "glCheckFramebufferStatus"),
    MK_GL_ENTRY(blitFramebuffer, "glBlitFramebuffer"),
    MK_GL_ENTRY(deleteFramebuffers, "glDeleteFramebuffers"),
    MK_GL_ENTRY(deleteRenderbuffers, "glDeleteRenderbuffers"),
    MK_GL_ENTRY(createShader, "glCreateShader"),
    MK_GL_ENTRY(shaderSource, "glShaderSource"),
    MK_GL_ENTRY(compileShader, "glCompileShader"),
    MK_GL_ENTRY(getShaderiv, "glGetShaderiv"),
    MK_GL_ENTRY(getShaderInfoLog, "glGetShaderInfoLog"),
    MK_GL_ENTRY(deleteShader, "glDeleteShader"),
    MK_GL_ENTRY(createProgram, "glCreateProgram"),
    MK_GL_ENTRY(attachShader, "glAttachShader"),
    MK_GL_ENTRY(linkProgram, "glLinkProgram"),
    MK_GL_ENTRY(getProgramiv, "glGetProgramiv"),
    MK_GL_ENTRY(getProgramInfoLog, "glGetProgramInfoLog"),
    MK_GL_ENTRY(useProgram, "glUseProgram"),
    MK_GL_ENTRY(deleteProgram, "glDeleteProgram"),
    MK_GL_ENTRY(getUniformBlockIndex, "glGetUniformBlockIndex"),
    MK_GL_ENTRY(uniformBlockBinding, "glUniformBlockBinding"),
    MK_GL_ENTRY(getUniformLocation, "glGetUniformLocation"),
    MK_GL_ENTRY(uniform1i, "glUniform1i"),
    MK_GL_ENTRY(drawElements, "glDrawElements"),
    MK_GL_ENTRY(drawArrays, "glDrawArrays"),
    MK_GL_ENTRY(drawBuffers, "glDrawBuffers"),
    MK_GL_ENTRY(disable, "glDisable"),
    MK_GL_ENTRY(depthMask, "glDepthMask"),
    MK_GL_ENTRY(vertexAttribIPointer, "glVertexAttribIPointer"),
};
#undef MK_GL_ENTRY

bool glLoadApi(GlApi& api, HMODULE module) {
    auto getProc =
        reinterpret_cast<PROC(WINAPI*)(LPCSTR)>(GetProcAddress(module, "wglGetProcAddress"));
    if (getProc == nullptr) return false;
    for (const GlEntry& entry : kGlEntries) {
        PROC proc = getProc(entry.name);
        if (proc == nullptr) proc = GetProcAddress(module, entry.name);
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(&api) + entry.offset) =
            reinterpret_cast<void*>(proc);
    }
    return api.createContext != nullptr && api.makeCurrent != nullptr && api.getString != nullptr &&
           api.createShader != nullptr && api.genFramebuffers != nullptr &&
           api.genVertexArrays != nullptr && api.blitFramebuffer != nullptr;
}

struct GlMesh {
    unsigned int vao = 0;
    unsigned int vertexBuffer = 0;
    unsigned int indexBuffer = 0;
    uint32_t indexCount = 0;
    bool skinned = false;
};

struct GlTexture {
    unsigned int id = 0;
};

struct GlBuffer {
    unsigned int id = 0;
    uint32_t size = 0;
};

struct GlShader {
    unsigned int program = 0;
};

struct GlState {
    HMODULE module = nullptr;
    GlApi api;
    HDC dc = nullptr;
    HGLRC context = nullptr;
    unsigned int fbo = 0;
    unsigned int colorTexture = 0;
    unsigned int depthBuffer = 0;
    unsigned int frameUbo = 0;
    unsigned int objectUbo = 0;
    unsigned int defaultProgram = 0;
    // --- MKOD 1.0.7: the shadow map, the HDR chain and the effect programs ----
    unsigned int shadowFbo = 0;
    unsigned int shadowTexture = 0;
    unsigned int hdrFbo = 0;
    unsigned int hdrTexture = 0;
    unsigned int hdrDepth = 0;
    unsigned int bloomFbo[2] = {0, 0};
    unsigned int bloomTexture[2] = {0, 0};
    int32_t bloomWidth = 0;
    int32_t bloomHeight = 0;
    unsigned int skinProgram = 0;
    unsigned int shadowProgram = 0;
    unsigned int skyProgram = 0;
    unsigned int brightProgram = 0;
    unsigned int blurProgram = 0;
    unsigned int compositeProgram = 0;
};

// Defined further down; `glEnd` uses it to copy the finished image to the window.
bool glEffectPass(Device& device, GlState& state, unsigned int program, unsigned int source,
                  unsigned int extra, unsigned int targetFbo, int32_t width, int32_t height,
                  const float tint[4], const float params[4]);

unsigned int glCompileProgram(Device& device, GlState& state, const char* vsSource,
                              const char* fsSource) {
    const unsigned int vs = state.api.createShader(kGlVertexShader);
    const unsigned int fs = state.api.createShader(kGlFragmentShader);
    const char* vsText = vsSource;
    const char* fsText = fsSource;
    state.api.shaderSource(vs, 1, &vsText, nullptr);
    state.api.shaderSource(fs, 1, &fsText, nullptr);
    state.api.compileShader(vs);
    state.api.compileShader(fs);
    int status = 0;
    state.api.getShaderiv(vs, kGlCompileStatus, &status);
    if (status == 0) {
        char log[1024] = {0};
        state.api.getShaderInfoLog(vs, sizeof(log) - 1, nullptr, log);
        setError(device, std::string("OpenGL vertex shader: ") + log);
        state.api.deleteShader(vs);
        state.api.deleteShader(fs);
        return 0;
    }
    state.api.getShaderiv(fs, kGlCompileStatus, &status);
    if (status == 0) {
        char log[1024] = {0};
        state.api.getShaderInfoLog(fs, sizeof(log) - 1, nullptr, log);
        setError(device, std::string("OpenGL fragment shader: ") + log);
        state.api.deleteShader(vs);
        state.api.deleteShader(fs);
        return 0;
    }
    const unsigned int program = state.api.createProgram();
    state.api.attachShader(program, vs);
    state.api.attachShader(program, fs);
    state.api.linkProgram(program);
    state.api.deleteShader(vs);
    state.api.deleteShader(fs);
    state.api.getProgramiv(program, kGlLinkStatus, &status);
    if (status == 0) {
        char log[1024] = {0};
        state.api.getProgramInfoLog(program, sizeof(log) - 1, nullptr, log);
        setError(device, std::string("OpenGL program link: ") + log);
        state.api.deleteProgram(program);
        return 0;
    }
    // The uniform blocks and the sampler are bound by name, so the GLSL text
    // does not need a binding layout (see tools/shader/translate_shaders.ps1).
    const unsigned int frameBlock =
        state.api.getUniformBlockIndex(program, mkod_gfx3d_shaders::kGlFrameBlock);
    if (frameBlock != 0xFFFFFFFFu) {
        state.api.uniformBlockBinding(program, frameBlock, mkod_gfx3d_shaders::kGlFrameBinding);
    }
    const unsigned int objectBlock =
        state.api.getUniformBlockIndex(program, mkod_gfx3d_shaders::kGlObjectBlock);
    if (objectBlock != 0xFFFFFFFFu) {
        state.api.uniformBlockBinding(program, objectBlock, mkod_gfx3d_shaders::kGlObjectBinding);
    }
    const int sampler = state.api.getUniformLocation(program, mkod_gfx3d_shaders::kGlSamplerName);
    if (sampler >= 0) {
        state.api.useProgram(program);
        state.api.uniform1i(sampler, 0);
    }
    // MKOD 1.0.7: the second texture (the shadow map, the bloom) is texture unit 1.
    const int sampler2 = state.api.getUniformLocation(program, mkod_gfx3d_shaders::kGlSampler2Name);
    if (sampler2 >= 0) {
        state.api.useProgram(program);
        state.api.uniform1i(sampler2, 1);
    }
    return program;
}

bool glCreateTargets(Device& device, GlState& state, int32_t width, int32_t height) {
    GlApi& gl = state.api;
    if (state.fbo != 0) gl.deleteFramebuffers(1, &state.fbo);
    if (state.colorTexture != 0) gl.deleteTextures(1, &state.colorTexture);
    if (state.depthBuffer != 0) gl.deleteRenderbuffers(1, &state.depthBuffer);
    state.fbo = 0;
    state.colorTexture = 0;
    state.depthBuffer = 0;
    // MKOD 1.0.7: the shadow map, the HDR target and the two bloom targets.
    if (state.shadowFbo != 0) gl.deleteFramebuffers(1, &state.shadowFbo);
    if (state.shadowTexture != 0) gl.deleteTextures(1, &state.shadowTexture);
    if (state.hdrFbo != 0) gl.deleteFramebuffers(1, &state.hdrFbo);
    if (state.hdrTexture != 0) gl.deleteTextures(1, &state.hdrTexture);
    if (state.hdrDepth != 0) gl.deleteRenderbuffers(1, &state.hdrDepth);
    state.hdrDepth = 0;
    for (int i = 0; i < 2; ++i) {
        if (state.bloomFbo[i] != 0) gl.deleteFramebuffers(1, &state.bloomFbo[i]);
        if (state.bloomTexture[i] != 0) gl.deleteTextures(1, &state.bloomTexture[i]);
        state.bloomFbo[i] = 0;
        state.bloomTexture[i] = 0;
    }
    state.shadowFbo = 0;
    state.shadowTexture = 0;
    state.hdrFbo = 0;
    state.hdrTexture = 0;
    gl.genTextures(1, &state.colorTexture);
    gl.bindTexture(kGlTexture2D, state.colorTexture);
    gl.texImage2D(kGlTexture2D, 0, static_cast<int>(kGlRgba8), width, height, 0, kGlRgba,
                  kGlUnsignedByte, nullptr);
    gl.texParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<int>(kGlLinear));
    gl.texParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<int>(kGlLinear));
    gl.genRenderbuffers(1, &state.depthBuffer);
    gl.bindRenderbuffer(kGlRenderbuffer, state.depthBuffer);
    gl.renderbufferStorage(kGlRenderbuffer, kGlDepthComponent24, width, height);
    gl.genFramebuffers(1, &state.fbo);
    gl.bindFramebuffer(kGlFramebuffer, state.fbo);
    gl.framebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, state.colorTexture,
                            0);
    gl.framebufferRenderbuffer(kGlFramebuffer, kGlDepthAttachment, kGlRenderbuffer,
                               state.depthBuffer);
    if (gl.checkFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
        setError(device, "OpenGL framebuffer is incomplete");
        return false;
    }
    // MKOD 1.0.7: the shadow map (a depth texture, no colour), the HDR scene
    // target and the two half size bloom targets.
    const int32_t shadowSize = device.shadowSize > 0 ? device.shadowSize : 1024;
    gl.genTextures(1, &state.shadowTexture);
    gl.bindTexture(kGlTexture2D, state.shadowTexture);
    gl.texImage2D(kGlTexture2D, 0, static_cast<int>(kGlDepthComponent32F), shadowSize, shadowSize,
                  0, kGlDepthComponent, kGlFloat, nullptr);
    gl.texParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<int>(kGlNearest));
    gl.texParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<int>(kGlNearest));
    gl.texParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<int>(kGlClampToEdge));
    gl.texParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<int>(kGlClampToEdge));
    gl.genFramebuffers(1, &state.shadowFbo);
    gl.bindFramebuffer(kGlFramebuffer, state.shadowFbo);
    gl.framebufferTexture2D(kGlFramebuffer, kGlDepthAttachment, kGlTexture2D,
                            state.shadowTexture, 0);
    const unsigned int noColor = kGlNone;
    gl.drawBuffers(1, &noColor);
    if (gl.checkFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
        setError(device, "OpenGL shadow framebuffer is incomplete");
        return false;
    }
    state.bloomWidth = width > 1 ? width / 2 : 1;
    state.bloomHeight = height > 1 ? height / 2 : 1;
    unsigned int* fbos[3] = {&state.hdrFbo, &state.bloomFbo[0], &state.bloomFbo[1]};
    unsigned int* textures[3] = {&state.hdrTexture, &state.bloomTexture[0],
                                 &state.bloomTexture[1]};
    const int32_t widths[3] = {width, state.bloomWidth, state.bloomWidth};
    const int32_t heights[3] = {height, state.bloomHeight, state.bloomHeight};
    for (int index = 0; index < 3; ++index) {
        gl.genTextures(1, textures[index]);
        gl.bindTexture(kGlTexture2D, *textures[index]);
        gl.texImage2D(kGlTexture2D, 0, static_cast<int>(kGlRgba16F), widths[index],
                      heights[index], 0, kGlRgba, kGlFloat, nullptr);
        gl.texParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<int>(kGlLinear));
        gl.texParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<int>(kGlLinear));
        gl.texParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<int>(kGlClampToEdge));
        gl.texParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<int>(kGlClampToEdge));
        gl.genFramebuffers(1, fbos[index]);
        gl.bindFramebuffer(kGlFramebuffer, *fbos[index]);
        gl.framebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D,
                                *textures[index], 0);
        // The scene target needs a depth buffer; the bloom targets are only
        // written by the depth-less fullscreen passes.
        if (index == 0) {
            gl.genRenderbuffers(1, &state.hdrDepth);
            gl.bindRenderbuffer(kGlRenderbuffer, state.hdrDepth);
            gl.renderbufferStorage(kGlRenderbuffer, kGlDepthComponent24, widths[index],
                                   heights[index]);
            gl.framebufferRenderbuffer(kGlFramebuffer, kGlDepthAttachment, kGlRenderbuffer,
                                       state.hdrDepth);
        }
        if (gl.checkFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
            setError(device, "OpenGL HDR framebuffer is incomplete");
            return false;
        }
    }
    gl.bindFramebuffer(kGlFramebuffer, 0);
    return true;
}

bool glInit(Device& device, std::string& info, std::string& error) {
    GlState* state = new GlState();
    device.impl = state;
    state->module = LoadLibraryA("opengl32.dll");
    if (state->module == nullptr) {
        error = "opengl32.dll not found";
        return false;
    }
    state->dc = GetDC(device.hwnd);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_TYPE_RGBA |
                     (device.visible ? PFD_DOUBLEBUFFER : 0);
    format.cColorBits = 32;
    format.cDepthBits = 24;
    format.iLayerType = PFD_MAIN_PLANE;
    const int pixelFormat = ChoosePixelFormat(state->dc, &format);
    if (pixelFormat == 0 || !SetPixelFormat(state->dc, pixelFormat, &format)) {
        error = "OpenGL pixel format unavailable";
        return false;
    }
    // wglCreateContext and wglMakeCurrent are plain opengl32.dll exports; the
    // rest of the entry points are resolved once a context is current.
    auto createContext =
        reinterpret_cast<HGLRC(WINAPI*)(HDC)>(GetProcAddress(state->module, "wglCreateContext"));
    auto makeCurrent = reinterpret_cast<BOOL(WINAPI*)(HDC, HGLRC)>(
        GetProcAddress(state->module, "wglMakeCurrent"));
    if (createContext == nullptr || makeCurrent == nullptr) {
        error = "OpenGL context entry points missing";
        return false;
    }
    state->context = createContext(state->dc);
    if (state->context == nullptr || !makeCurrent(state->dc, state->context)) {
        error = "OpenGL context creation failed";
        return false;
    }
    if (!glLoadApi(state->api, state->module)) {
        error = "OpenGL entry points missing";
        return false;
    }
    const char* version = reinterpret_cast<const char*>(state->api.getString(0x1F02));
    const char* renderer = reinterpret_cast<const char*>(state->api.getString(0x1F01));
    info = std::string("OpenGL ") + (version != nullptr ? version : "?") + " | " +
           (renderer != nullptr ? renderer : "unknown renderer");
    state->api.enable(kGlDepthTest);
    state->api.depthFunc(kGlLequal);
    state->api.pixelStorei(kGlPackAlignment, 1);
    state->api.pixelStorei(kGlUnpackAlignment, 1);
    state->defaultProgram = glCompileProgram(device, *state, mkod_gfx3d_shaders::kVsGlsl,
                                             mkod_gfx3d_shaders::kPsGlsl);
    if (state->defaultProgram == 0) {
        error = device.error;
        return false;
    }
    // MKOD 1.0.7: the skinned scene, the shadow pass, the skybox and the three
    // post-processing passes (see tools/shader/scene.hlsl).
    state->skinProgram = glCompileProgram(device, *state,
                                          mkod_gfx3d_shaders::kSkinVsGlsl,
                                          mkod_gfx3d_shaders::kSkinPsGlsl);
    state->shadowProgram = glCompileProgram(device, *state,
                                            mkod_gfx3d_shaders::kShadowVsGlsl,
                                            mkod_gfx3d_shaders::kShadowPsGlsl);
    state->skyProgram = glCompileProgram(device, *state,
                                         mkod_gfx3d_shaders::kSkyVsGlsl,
                                         mkod_gfx3d_shaders::kSkyPsGlsl);
    state->brightProgram = glCompileProgram(device, *state,
                                            mkod_gfx3d_shaders::kBrightVsGlsl,
                                            mkod_gfx3d_shaders::kBrightPsGlsl);
    state->blurProgram = glCompileProgram(device, *state,
                                          mkod_gfx3d_shaders::kBlurVsGlsl,
                                          mkod_gfx3d_shaders::kBlurPsGlsl);
    state->compositeProgram = glCompileProgram(device, *state,
                                               mkod_gfx3d_shaders::kCompositeVsGlsl,
                                               mkod_gfx3d_shaders::kCompositePsGlsl);
    if (state->skinProgram == 0 || state->shadowProgram == 0 ||
        state->skyProgram == 0 || state->brightProgram == 0 ||
        state->blurProgram == 0 || state->compositeProgram == 0) {
        error = device.error.empty() ? "OpenGL effect program creation failed"
                                     : device.error;
        return false;
    }
    if (!glCreateTargets(device, *state, device.width, device.height)) {
        error = device.error;
        return false;
    }
    state->api.genBuffers(1, &state->frameUbo);
    state->api.genBuffers(1, &state->objectUbo);
    state->api.bindBuffer(kGlUniformBuffer, state->frameUbo);
    state->api.bufferData(kGlUniformBuffer, mkod_gfx3d_shaders::kFrameSize, nullptr, kGlDynamicDraw);
    state->api.bindBuffer(kGlUniformBuffer, state->objectUbo);
    state->api.bufferData(kGlUniformBuffer, mkod_gfx3d_shaders::kObjectSize, nullptr, kGlDynamicDraw);
    state->api.bindBuffer(kGlUniformBuffer, 0);
    return true;
}

void glShutdown(Device& device) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return;
    GlApi& gl = state->api;
    if (state->context != nullptr && gl.makeCurrent != nullptr) gl.makeCurrent(state->dc, state->context);
    if (state->fbo != 0) gl.deleteFramebuffers(1, &state->fbo);
    if (state->colorTexture != 0) gl.deleteTextures(1, &state->colorTexture);
    if (state->depthBuffer != 0) gl.deleteRenderbuffers(1, &state->depthBuffer);
    if (state->shadowFbo != 0) gl.deleteFramebuffers(1, &state->shadowFbo);
    if (state->shadowTexture != 0) gl.deleteTextures(1, &state->shadowTexture);
    if (state->hdrFbo != 0) gl.deleteFramebuffers(1, &state->hdrFbo);
    if (state->hdrTexture != 0) gl.deleteTextures(1, &state->hdrTexture);
    if (state->hdrDepth != 0) gl.deleteRenderbuffers(1, &state->hdrDepth);
    for (int i = 0; i < 2; ++i) {
        if (state->bloomFbo[i] != 0) gl.deleteFramebuffers(1, &state->bloomFbo[i]);
        if (state->bloomTexture[i] != 0) gl.deleteTextures(1, &state->bloomTexture[i]);
    }
    if (state->frameUbo != 0) gl.deleteBuffers(1, &state->frameUbo);
    if (state->objectUbo != 0) gl.deleteBuffers(1, &state->objectUbo);
    if (state->defaultProgram != 0) gl.deleteProgram(state->defaultProgram);
    if (state->skinProgram != 0) gl.deleteProgram(state->skinProgram);
    if (state->shadowProgram != 0) gl.deleteProgram(state->shadowProgram);
    if (state->skyProgram != 0) gl.deleteProgram(state->skyProgram);
    if (state->brightProgram != 0) gl.deleteProgram(state->brightProgram);
    if (state->blurProgram != 0) gl.deleteProgram(state->blurProgram);
    if (state->compositeProgram != 0) gl.deleteProgram(state->compositeProgram);
    if (state->context != nullptr) {
        gl.makeCurrent(state->dc, nullptr);
        gl.deleteContext(state->context);
    }
    if (state->dc != nullptr) ReleaseDC(device.hwnd, state->dc);
    if (state->module != nullptr) FreeLibrary(state->module);
    delete state;
    device.impl = nullptr;
}

bool glResize(Device& device, int32_t width, int32_t height) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return false;
    return glCreateTargets(device, *state, width, height);
}

bool glBegin(Device& device, uint32_t clear) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return false;
    GlApi& gl = state->api;
    // With post-processing on, the scene renders into the HDR target and the
    // chain at the end of the frame turns it into the 8-bit `fbo` image.
    gl.bindFramebuffer(kGlFramebuffer, device.post ? state->hdrFbo : state->fbo);
    gl.viewport(0, 0, device.width, device.height);
    gl.enable(kGlDepthTest);
    gl.depthFunc(kGlLequal);
    gl.depthMask(1);
    float color[4];
    clearToRgba(clear, color);
    gl.clearColor(color[0], color[1], color[2], color[3]);
    gl.clear(kGlColorBufferBit | kGlDepthBufferBit);
    return true;
}

bool glEnd(Device& device) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return false;
    GlApi& gl = state->api;
    if (device.visible) {
        // MKOD 1.0.7: copy the finished colour image to the window with a
        // fullscreen pass instead of glBlitFramebuffer. A blit from the RGBA8
        // target fails when the window's pixel format has a different
        // component count (the Intel driver picks a 24-bit window), which left
        // the OpenGL window empty; the shader copy converts the format.
        gl.disable(kGlDepthTest);
        const float copyTint[4] = {1.0f, 0.0f, 0.0f, 0.0f};  // exposure 1, no bloom/tonemap/fxaa
        const float copyParams[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glEffectPass(device, *state, state->compositeProgram, state->colorTexture, 0, 0,
                     device.width, device.height, copyTint, copyParams);
        gl.bindFramebuffer(kGlFramebuffer, 0);
        SwapBuffers(state->dc);
    }
    gl.finish();
    return true;
}

bool glReadPixel(Device& device, int32_t x, int32_t y, uint32_t& color) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return false;
    if (x < 0 || y < 0 || x >= device.width || y >= device.height) return false;
    state->api.bindFramebuffer(kGlReadFramebuffer, state->fbo);
    uint8_t pixel[4] = {0, 0, 0, 0};
    state->api.readPixels(x, device.height - 1 - y, 1, 1, kGlRgba, kGlUnsignedByte, pixel);
    state->api.bindFramebuffer(kGlFramebuffer, state->fbo);
    color = packArgb(pixel[0], pixel[1], pixel[2], pixel[3]);
    return true;
}

bool glBindConstants(Device& device, GlState& state) {
    FrameConstants frame{};
    fillFrame(device, frame);
    ObjectConstants object{};
    std::memcpy(object.tint, device.tint, sizeof(object.tint));
    std::memcpy(object.params, device.objParams, sizeof(object.params));
    state.api.bindBuffer(kGlUniformBuffer, state.frameUbo);
    state.api.bufferData(kGlUniformBuffer, mkod_gfx3d_shaders::kFrameSize, &frame, kGlDynamicDraw);
    state.api.bindBuffer(kGlUniformBuffer, state.objectUbo);
    state.api.bufferData(kGlUniformBuffer, mkod_gfx3d_shaders::kObjectSize, &object, kGlDynamicDraw);
    state.api.bindBufferBase(kGlUniformBuffer, mkod_gfx3d_shaders::kGlFrameBinding, state.frameUbo);
    state.api.bindBufferBase(kGlUniformBuffer, mkod_gfx3d_shaders::kGlObjectBinding,
                             state.objectUbo);
    return true;
}

void* glCreateMesh(Device& device, Mesh& mesh) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return nullptr;
    GlApi& gl = state->api;
    GlMesh* result = new GlMesh();
    result->indexCount = static_cast<uint32_t>(mesh.indices.size());
    result->skinned = mesh.skinned();
    gl.genVertexArrays(1, &result->vao);
    gl.bindVertexArray(result->vao);
    gl.genBuffers(1, &result->vertexBuffer);
    gl.bindBuffer(kGlArrayBuffer, result->vertexBuffer);
    if (result->skinned) {
        gl.bufferData(kGlArrayBuffer,
                      static_cast<ptrdiff_t>(mesh.skin.size() * sizeof(SkinVertex)),
                      mesh.skin.data(), kGlStaticDraw);
    } else {
        gl.bufferData(kGlArrayBuffer,
                      static_cast<ptrdiff_t>(mesh.vertices.size() * sizeof(Vertex)),
                      mesh.vertices.data(), kGlStaticDraw);
    }
    gl.genBuffers(1, &result->indexBuffer);
    gl.bindBuffer(kGlElementArrayBuffer, result->indexBuffer);
    gl.bufferData(kGlElementArrayBuffer,
                  static_cast<ptrdiff_t>(mesh.indices.size() * sizeof(uint32_t)),
                  mesh.indices.data(), kGlStaticDraw);
    // The vertex shader declares layout(location = 0/1/2): position, normal, uv.
    const int stride = result->skinned ? static_cast<int>(sizeof(SkinVertex))
                                       : static_cast<int>(sizeof(Vertex));
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, kGlFloat, 0, stride, reinterpret_cast<const void*>(0));
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 3, kGlFloat, 0, stride, reinterpret_cast<const void*>(12));
    gl.enableVertexAttribArray(2);
    gl.vertexAttribPointer(2, 2, kGlFloat, 0, stride, reinterpret_cast<const void*>(24));
    // A skinned vertex adds the bone indices (location 3, integer) and weights
    // (location 4), the layout of `VSSkin`.
    if (result->skinned) {
        gl.enableVertexAttribArray(3);
        gl.vertexAttribIPointer(3, 4, kGlUnsignedInt, stride, reinterpret_cast<const void*>(32));
        gl.enableVertexAttribArray(4);
        gl.vertexAttribPointer(4, 4, kGlFloat, 0, stride, reinterpret_cast<const void*>(48));
    }
    gl.bindVertexArray(0);
    return result;
}

void glDestroyMesh(Device& device, Mesh& mesh) {
    (void)device;
    GlMesh* gpu = static_cast<GlMesh*>(mesh.gpu);
    if (gpu == nullptr) return;
    delete gpu;
    mesh.gpu = nullptr;
}

void* glCreateTexture(Device& device, Texture& texture) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return nullptr;
    GlApi& gl = state->api;
    GlTexture* result = new GlTexture();
    gl.genTextures(1, &result->id);
    gl.bindTexture(kGlTexture2D, result->id);
    gl.texImage2D(kGlTexture2D, 0, static_cast<int>(kGlRgba8), texture.width, texture.height, 0,
                  kGlRgba, kGlUnsignedByte, texture.rgba.data());
    gl.texParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<int>(kGlLinear));
    gl.texParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<int>(kGlLinear));
    gl.texParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<int>(kGlClampToEdge));
    gl.texParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<int>(kGlClampToEdge));
    gl.bindTexture(kGlTexture2D, 0);
    return result;
}

void glDestroyTexture(Device& device, Texture& texture) {
    (void)device;
    GlTexture* gpu = static_cast<GlTexture*>(texture.gpu);
    if (gpu == nullptr) return;
    delete gpu;
    texture.gpu = nullptr;
}

void* glCreateBuffer(Device& device, RawBuffer& buffer) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr || buffer.data.empty()) return nullptr;
    GlApi& gl = state->api;
    GlBuffer* result = new GlBuffer();
    result->size = static_cast<uint32_t>(buffer.data.size());
    gl.genBuffers(1, &result->id);
    const unsigned int target = buffer.kind == 1 ? kGlElementArrayBuffer : kGlArrayBuffer;
    gl.bindBuffer(target, result->id);
    gl.bufferData(target, static_cast<ptrdiff_t>(buffer.data.size()), buffer.data.data(),
                  kGlDynamicDraw);
    buffer.gpu = result;
    return result;
}

void glDestroyBuffer(Device& device, RawBuffer& buffer) {
    (void)device;
    GlBuffer* gpu = static_cast<GlBuffer*>(buffer.gpu);
    if (gpu == nullptr) return;
    delete gpu;
    buffer.gpu = nullptr;
}

bool glUpdateBuffer(Device& device, RawBuffer& buffer) {
    GlState* state = static_cast<GlState*>(device.impl);
    GlBuffer* gpu = static_cast<GlBuffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    const unsigned int target = buffer.kind == 1 ? kGlElementArrayBuffer : kGlArrayBuffer;
    state->api.bindBuffer(target, gpu->id);
    state->api.bufferData(target, static_cast<ptrdiff_t>(buffer.data.size()), buffer.data.data(),
                          kGlDynamicDraw);
    return true;
}

void* glCreateShader(Device& device, ShaderProgram& shader) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return nullptr;
    const char* vs = shader.defaults ? mkod_gfx3d_shaders::kVsGlsl : shader.glslVs.c_str();
    const char* fs = shader.defaults ? mkod_gfx3d_shaders::kPsGlsl : shader.glslPs.c_str();
    if (vs == nullptr || fs == nullptr || vs[0] == '\0' || fs[0] == '\0') return nullptr;
    const unsigned int program = glCompileProgram(device, *state, vs, fs);
    if (program == 0) return nullptr;
    GlShader* result = new GlShader();
    result->program = program;
    return result;
}

void glDestroyShader(Device& device, ShaderProgram& shader) {
    (void)device;
    GlShader* gpu = static_cast<GlShader*>(shader.gpu);
    if (gpu == nullptr) return;
    delete gpu;
    shader.gpu = nullptr;
}

// Binds a program, its constants and the two texture units the effect shaders
// read: t0 (the mesh texture, the sky atlas, the post source) and t1 (the shadow
// map in the scene pass, the bloom in the composite pass).
bool glBindProgram(Device& device, GlState& state, unsigned int program, unsigned int tex0,
                   unsigned int tex1) {
    state.api.useProgram(program);
    if (!glBindConstants(device, state)) return false;
    state.api.activeTexture(kGlTexture0);
    state.api.bindTexture(kGlTexture2D, tex0);
    state.api.activeTexture(kGlTexture1);
    state.api.bindTexture(kGlTexture2D, tex1);
    state.api.activeTexture(kGlTexture0);
    return true;
}

bool glPrepareDraw(Device& device, GlState& state, Texture* texture) {
    GlShader* shader =
        device.shader != nullptr ? static_cast<GlShader*>(device.shader->gpu) : nullptr;
    const unsigned int tex0 = texture != nullptr && texture->gpu != nullptr
                                  ? static_cast<GlTexture*>(texture->gpu)->id
                                  : 0;
    return glBindProgram(device, state,
                         shader != nullptr ? shader->program : state.defaultProgram, tex0,
                         state.shadowTexture);
}

bool glDrawMesh(Device& device, Mesh& mesh, Texture* texture) {
    GlState* state = static_cast<GlState*>(device.impl);
    GlMesh* gpu = static_cast<GlMesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    GlShader* shader =
        device.shader != nullptr ? static_cast<GlShader*>(device.shader->gpu) : nullptr;
    // MKOD 1.0.7: a skinned mesh draws with the bone-blending program.
    const bool skinned = gpu->skinned && shader == nullptr;
    const unsigned int program = shader != nullptr
                                     ? shader->program
                                     : (skinned ? state->skinProgram : state->defaultProgram);
    const unsigned int tex0 = texture != nullptr && texture->gpu != nullptr
                                  ? static_cast<GlTexture*>(texture->gpu)->id
                                  : 0;
    if (!glBindProgram(device, *state, program, tex0, state->shadowTexture)) return false;
    state->api.bindVertexArray(gpu->vao);
    state->api.drawElements(kGlTriangles, static_cast<int>(gpu->indexCount), kGlUnsignedInt,
                            nullptr);
    state->api.bindVertexArray(0);
    return true;
}

bool glDrawRaw(Device& device, RawBuffer& buffer, uint32_t first, uint32_t count) {
    GlState* state = static_cast<GlState*>(device.impl);
    GlBuffer* gpu = static_cast<GlBuffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    if (!glPrepareDraw(device, *state, nullptr)) return false;
    state->api.bindVertexArray(0);
    state->api.bindBuffer(kGlArrayBuffer, gpu->id);
    state->api.enableVertexAttribArray(0);
    state->api.vertexAttribPointer(0, 3, kGlFloat, 0, sizeof(Vertex),
                                   reinterpret_cast<const void*>(0));
    state->api.enableVertexAttribArray(1);
    state->api.vertexAttribPointer(1, 3, kGlFloat, 0, sizeof(Vertex),
                                   reinterpret_cast<const void*>(12));
    state->api.enableVertexAttribArray(2);
    state->api.vertexAttribPointer(2, 2, kGlFloat, 0, sizeof(Vertex),
                                   reinterpret_cast<const void*>(24));
    state->api.drawArrays(kGlTriangles, static_cast<int>(first), static_cast<int>(count));
    return true;
}

// --- MKOD 1.0.7: the shadow pass, the skybox and the post-processing chain ----

// Switches the output to the shadow map (depth only) and clears it.
bool glBeginShadow(Device& device) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr || state->shadowFbo == 0) return false;
    GlApi& gl = state->api;
    const int32_t size = device.shadowSize > 0 ? device.shadowSize : 1024;
    gl.bindFramebuffer(kGlFramebuffer, state->shadowFbo);
    gl.viewport(0, 0, size, size);
    gl.enable(kGlDepthTest);
    gl.depthFunc(kGlLequal);
    gl.depthMask(1);
    gl.clear(kGlDepthBufferBit);
    return true;
}

// One caster into the shadow map: the default vertex layout, the shadow program,
// no colour target.
bool glDrawShadow(Device& device, Mesh& mesh) {
    GlState* state = static_cast<GlState*>(device.impl);
    GlMesh* gpu = static_cast<GlMesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr) return false;
    // The shadow pass reads the default vertex layout; a skinned caster is not
    // part of the shadow map.
    if (gpu->skinned) return true;
    if (!glBindProgram(device, *state, state->shadowProgram, 0, 0)) return false;
    state->api.bindVertexArray(gpu->vao);
    state->api.drawElements(kGlTriangles, static_cast<int>(gpu->indexCount), kGlUnsignedInt,
                            nullptr);
    state->api.bindVertexArray(0);
    return true;
}

// Back to the scene target (the HDR one when post-processing is on).
bool glEndShadow(Device& device) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr) return false;
    state->api.bindFramebuffer(kGlFramebuffer, device.post ? state->hdrFbo : state->fbo);
    state->api.viewport(0, 0, device.width, device.height);
    return true;
}

// The skybox: one triangle over the screen, the depth test keeps what the scene
// already drew in front of it.
bool glDrawSky(Device& device, Texture* atlas) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr || atlas == nullptr || atlas->gpu == nullptr) return false;
    GlApi& gl = state->api;
    const unsigned int tex0 = static_cast<GlTexture*>(atlas->gpu)->id;
    if (!glBindProgram(device, *state, state->skyProgram, tex0, state->shadowTexture)) {
        return false;
    }
    // The sky keeps the depth it finds and never writes it.
    gl.depthMask(0);
    gl.bindVertexArray(0);
    gl.drawArrays(kGlTriangles, 0, 3);
    gl.depthMask(1);
    return true;
}

// One fullscreen pass of the post-processing chain: `source` is sampled at t0,
// `extra` at t1 and the result lands in `targetFbo`.
bool glEffectPass(Device& device, GlState& state, unsigned int program, unsigned int source,
                  unsigned int extra, unsigned int targetFbo, int32_t width, int32_t height,
                  const float tint[4], const float params[4]) {
    GlApi& gl = state.api;
    gl.bindFramebuffer(kGlFramebuffer, targetFbo);
    gl.viewport(0, 0, width, height);
    // The scalars of the pass go through the Object constant buffer.
    std::memcpy(device.tint, tint, sizeof(device.tint));
    std::memcpy(device.objParams, params, sizeof(device.objParams));
    if (!glBindProgram(device, state, program, source, extra)) return false;
    gl.bindVertexArray(0);
    gl.drawArrays(kGlTriangles, 0, 3);
    return true;
}

// The HDR chain: bright pass, blur across and back, then the composite into the
// 8-bit `fbo` image the window and `read_pixel` see.
bool glPostChain(Device& device) {
    GlState* state = static_cast<GlState*>(device.impl);
    if (state == nullptr || state->hdrFbo == 0) return false;
    GlApi& gl = state->api;
    const float texelX = device.width > 0 ? 1.0f / static_cast<float>(device.width) : 0.0f;
    const float texelY = device.height > 0 ? 1.0f / static_cast<float>(device.height) : 0.0f;
    float savedTint[4];
    float savedParams[4];
    std::memcpy(savedTint, device.tint, sizeof(savedTint));
    std::memcpy(savedParams, device.objParams, sizeof(savedParams));
    const float bright[4] = {device.bloomThreshold, 0.5f, 0.0f, 0.0f};
    const float blurX[4] = {1.0f / static_cast<float>(state->bloomWidth), 0.0f, 0.0f, 0.0f};
    const float blurY[4] = {0.0f, 1.0f / static_cast<float>(state->bloomHeight), 0.0f, 0.0f};
    const float composite[4] = {device.exposure, device.bloomStrength,
                                device.tonemap ? 1.0f : 0.0f, device.fxaa ? 1.0f : 0.0f};
    const float compositeParams[4] = {texelX, texelY, 0.0f, 0.0f};
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    gl.disable(kGlDepthTest);
    glEffectPass(device, *state, state->brightProgram, state->hdrTexture, 0, state->bloomFbo[0],
                 state->bloomWidth, state->bloomHeight, bright, none);
    glEffectPass(device, *state, state->blurProgram, state->bloomTexture[0], 0,
                 state->bloomFbo[1], state->bloomWidth, state->bloomHeight, blurX, none);
    glEffectPass(device, *state, state->blurProgram, state->bloomTexture[1], 0,
                 state->bloomFbo[0], state->bloomWidth, state->bloomHeight, blurY, none);
    glEffectPass(device, *state, state->compositeProgram, state->hdrTexture,
                 state->bloomTexture[0], state->fbo, device.width, device.height, composite,
                 compositeParams);
    gl.bindFramebuffer(kGlFramebuffer, state->fbo);
    gl.enable(kGlDepthTest);
    std::memcpy(device.tint, savedTint, sizeof(savedTint));
    std::memcpy(device.objParams, savedParams, sizeof(savedParams));
    return true;
}

const BackendApi kGlApi = {glInit,           glShutdown,       glResize,       glBegin,
                           glEnd,            glReadPixel,      glCreateMesh,   glDestroyMesh,
                           glCreateTexture,  glDestroyTexture, glCreateBuffer, glDestroyBuffer,
                           glUpdateBuffer,   glCreateShader,   glDestroyShader, glDrawMesh,
                           glDrawRaw,        glBeginShadow,    glDrawShadow,   glEndShadow,
                           glDrawSky,        glPostChain};

// ---------------------------------------------------------------------------
// Vulkan 1.1 (loaded at run time from vulkan-1.dll, no SDK required)
// ---------------------------------------------------------------------------

struct VkDispatch {
    HMODULE module = nullptr;
    PFN_vkGetInstanceProcAddr getInstanceProc = nullptr;
    PFN_vkCreateInstance createInstance = nullptr;
    PFN_vkEnumerateInstanceVersion enumerateInstanceVersion = nullptr;
    PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamilyProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties = nullptr;
    PFN_vkCreateDevice createDevice = nullptr;
    PFN_vkDestroyDevice destroyDevice = nullptr;
    PFN_vkDestroyInstance destroyInstance = nullptr;
    PFN_vkGetDeviceQueue getDeviceQueue = nullptr;
    PFN_vkCreateCommandPool createCommandPool = nullptr;
    PFN_vkDestroyCommandPool destroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
    PFN_vkResetCommandBuffer resetCommandBuffer = nullptr;
    PFN_vkBeginCommandBuffer beginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer endCommandBuffer = nullptr;
    PFN_vkCmdBeginRenderPass cmdBeginRenderPass = nullptr;
    PFN_vkCmdEndRenderPass cmdEndRenderPass = nullptr;
    PFN_vkCmdBindPipeline cmdBindPipeline = nullptr;
    PFN_vkCmdSetViewport cmdSetViewport = nullptr;
    PFN_vkCmdSetScissor cmdSetScissor = nullptr;
    PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets = nullptr;
    PFN_vkCmdBindVertexBuffers cmdBindVertexBuffers = nullptr;
    PFN_vkCmdBindIndexBuffer cmdBindIndexBuffer = nullptr;
    PFN_vkCmdDrawIndexed cmdDrawIndexed = nullptr;
    PFN_vkCmdDraw cmdDraw = nullptr;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer = nullptr;
    PFN_vkCmdCopyBufferToImage cmdCopyBufferToImage = nullptr;
    PFN_vkQueueSubmit queueSubmit = nullptr;
    PFN_vkQueueWaitIdle queueWaitIdle = nullptr;
    PFN_vkCreateImage createImage = nullptr;
    PFN_vkDestroyImage destroyImage = nullptr;
    PFN_vkCreateImageView createImageView = nullptr;
    PFN_vkDestroyImageView destroyImageView = nullptr;
    PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = nullptr;
    PFN_vkAllocateMemory allocateMemory = nullptr;
    PFN_vkFreeMemory freeMemory = nullptr;
    PFN_vkBindImageMemory bindImageMemory = nullptr;
    PFN_vkCreateBuffer createBuffer = nullptr;
    PFN_vkDestroyBuffer destroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory bindBufferMemory = nullptr;
    PFN_vkMapMemory mapMemory = nullptr;
    PFN_vkUnmapMemory unmapMemory = nullptr;
    PFN_vkCreateRenderPass createRenderPass = nullptr;
    PFN_vkDestroyRenderPass destroyRenderPass = nullptr;
    PFN_vkCreateFramebuffer createFramebuffer = nullptr;
    PFN_vkDestroyFramebuffer destroyFramebuffer = nullptr;
    PFN_vkCreateShaderModule createShaderModule = nullptr;
    PFN_vkDestroyShaderModule destroyShaderModule = nullptr;
    PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout = nullptr;
    PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout = nullptr;
    PFN_vkCreateGraphicsPipelines createGraphicsPipelines = nullptr;
    PFN_vkDestroyPipeline destroyPipeline = nullptr;
    PFN_vkCreateDescriptorPool createDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets allocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets updateDescriptorSets = nullptr;
    PFN_vkCreateSampler createSampler = nullptr;
    PFN_vkDestroySampler destroySampler = nullptr;
    // Presentation of a visible window: a real swap chain, so the frame reaches
    // the screen from the GPU instead of through a read-back and a GDI blit.
    PFN_vkCreateWin32SurfaceKHR createWin32SurfaceKHR = nullptr;
    PFN_vkDestroySurfaceKHR destroySurfaceKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR getPhysicalDeviceSurfaceSupportKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR getPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR getPhysicalDeviceSurfaceFormatsKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR getPhysicalDeviceSurfacePresentModesKHR = nullptr;
    PFN_vkCreateSwapchainKHR createSwapchainKHR = nullptr;
    PFN_vkDestroySwapchainKHR destroySwapchainKHR = nullptr;
    PFN_vkGetSwapchainImagesKHR getSwapchainImagesKHR = nullptr;
    PFN_vkAcquireNextImageKHR acquireNextImageKHR = nullptr;
    PFN_vkQueuePresentKHR queuePresentKHR = nullptr;
    PFN_vkCreateSemaphore createSemaphore = nullptr;
    PFN_vkDestroySemaphore destroySemaphore = nullptr;
    PFN_vkCmdBlitImage cmdBlitImage = nullptr;
    PFN_vkDeviceWaitIdle deviceWaitIdle = nullptr;
};

struct VkEntry {
    const char* name;
    size_t offset;
};
#define MK_VK_ENTRY(field, vkName) {vkName, offsetof(VkDispatch, field)}

const VkEntry kVkEntries[] = {
    MK_VK_ENTRY(createInstance, "vkCreateInstance"),
    MK_VK_ENTRY(enumerateInstanceVersion, "vkEnumerateInstanceVersion"),
    MK_VK_ENTRY(enumeratePhysicalDevices, "vkEnumeratePhysicalDevices"),
    MK_VK_ENTRY(getPhysicalDeviceProperties, "vkGetPhysicalDeviceProperties"),
    MK_VK_ENTRY(getQueueFamilyProperties, "vkGetPhysicalDeviceQueueFamilyProperties"),
    MK_VK_ENTRY(getMemoryProperties, "vkGetPhysicalDeviceMemoryProperties"),
    MK_VK_ENTRY(createDevice, "vkCreateDevice"),
    MK_VK_ENTRY(destroyDevice, "vkDestroyDevice"),
    MK_VK_ENTRY(destroyInstance, "vkDestroyInstance"),
    MK_VK_ENTRY(getDeviceQueue, "vkGetDeviceQueue"),
    MK_VK_ENTRY(createCommandPool, "vkCreateCommandPool"),
    MK_VK_ENTRY(destroyCommandPool, "vkDestroyCommandPool"),
    MK_VK_ENTRY(allocateCommandBuffers, "vkAllocateCommandBuffers"),
    MK_VK_ENTRY(resetCommandBuffer, "vkResetCommandBuffer"),
    MK_VK_ENTRY(beginCommandBuffer, "vkBeginCommandBuffer"),
    MK_VK_ENTRY(endCommandBuffer, "vkEndCommandBuffer"),
    MK_VK_ENTRY(cmdBeginRenderPass, "vkCmdBeginRenderPass"),
    MK_VK_ENTRY(cmdEndRenderPass, "vkCmdEndRenderPass"),
    MK_VK_ENTRY(cmdBindPipeline, "vkCmdBindPipeline"),
    MK_VK_ENTRY(cmdSetViewport, "vkCmdSetViewport"),
    MK_VK_ENTRY(cmdSetScissor, "vkCmdSetScissor"),
    MK_VK_ENTRY(cmdBindDescriptorSets, "vkCmdBindDescriptorSets"),
    MK_VK_ENTRY(cmdBindVertexBuffers, "vkCmdBindVertexBuffers"),
    MK_VK_ENTRY(cmdBindIndexBuffer, "vkCmdBindIndexBuffer"),
    MK_VK_ENTRY(cmdDrawIndexed, "vkCmdDrawIndexed"),
    MK_VK_ENTRY(cmdDraw, "vkCmdDraw"),
    MK_VK_ENTRY(cmdPipelineBarrier, "vkCmdPipelineBarrier"),
    MK_VK_ENTRY(cmdCopyImageToBuffer, "vkCmdCopyImageToBuffer"),
    MK_VK_ENTRY(cmdCopyBufferToImage, "vkCmdCopyBufferToImage"),
    MK_VK_ENTRY(queueSubmit, "vkQueueSubmit"),
    MK_VK_ENTRY(queueWaitIdle, "vkQueueWaitIdle"),
    MK_VK_ENTRY(createImage, "vkCreateImage"),
    MK_VK_ENTRY(destroyImage, "vkDestroyImage"),
    MK_VK_ENTRY(createImageView, "vkCreateImageView"),
    MK_VK_ENTRY(destroyImageView, "vkDestroyImageView"),
    MK_VK_ENTRY(getImageMemoryRequirements, "vkGetImageMemoryRequirements"),
    MK_VK_ENTRY(allocateMemory, "vkAllocateMemory"),
    MK_VK_ENTRY(freeMemory, "vkFreeMemory"),
    MK_VK_ENTRY(bindImageMemory, "vkBindImageMemory"),
    MK_VK_ENTRY(createBuffer, "vkCreateBuffer"),
    MK_VK_ENTRY(destroyBuffer, "vkDestroyBuffer"),
    MK_VK_ENTRY(getBufferMemoryRequirements, "vkGetBufferMemoryRequirements"),
    MK_VK_ENTRY(bindBufferMemory, "vkBindBufferMemory"),
    MK_VK_ENTRY(mapMemory, "vkMapMemory"),
    MK_VK_ENTRY(unmapMemory, "vkUnmapMemory"),
    MK_VK_ENTRY(createRenderPass, "vkCreateRenderPass"),
    MK_VK_ENTRY(destroyRenderPass, "vkDestroyRenderPass"),
    MK_VK_ENTRY(createFramebuffer, "vkCreateFramebuffer"),
    MK_VK_ENTRY(destroyFramebuffer, "vkDestroyFramebuffer"),
    MK_VK_ENTRY(createShaderModule, "vkCreateShaderModule"),
    MK_VK_ENTRY(destroyShaderModule, "vkDestroyShaderModule"),
    MK_VK_ENTRY(createDescriptorSetLayout, "vkCreateDescriptorSetLayout"),
    MK_VK_ENTRY(destroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout"),
    MK_VK_ENTRY(createPipelineLayout, "vkCreatePipelineLayout"),
    MK_VK_ENTRY(destroyPipelineLayout, "vkDestroyPipelineLayout"),
    MK_VK_ENTRY(createGraphicsPipelines, "vkCreateGraphicsPipelines"),
    MK_VK_ENTRY(destroyPipeline, "vkDestroyPipeline"),
    MK_VK_ENTRY(createDescriptorPool, "vkCreateDescriptorPool"),
    MK_VK_ENTRY(destroyDescriptorPool, "vkDestroyDescriptorPool"),
    MK_VK_ENTRY(allocateDescriptorSets, "vkAllocateDescriptorSets"),
    MK_VK_ENTRY(updateDescriptorSets, "vkUpdateDescriptorSets"),
    MK_VK_ENTRY(createSampler, "vkCreateSampler"),
    MK_VK_ENTRY(destroySampler, "vkDestroySampler"),
    MK_VK_ENTRY(createWin32SurfaceKHR, "vkCreateWin32SurfaceKHR"),
    MK_VK_ENTRY(destroySurfaceKHR, "vkDestroySurfaceKHR"),
    MK_VK_ENTRY(getPhysicalDeviceSurfaceSupportKHR, "vkGetPhysicalDeviceSurfaceSupportKHR"),
    MK_VK_ENTRY(getPhysicalDeviceSurfaceCapabilitiesKHR,
                "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"),
    MK_VK_ENTRY(getPhysicalDeviceSurfaceFormatsKHR, "vkGetPhysicalDeviceSurfaceFormatsKHR"),
    MK_VK_ENTRY(getPhysicalDeviceSurfacePresentModesKHR,
                "vkGetPhysicalDeviceSurfacePresentModesKHR"),
    MK_VK_ENTRY(createSwapchainKHR, "vkCreateSwapchainKHR"),
    MK_VK_ENTRY(destroySwapchainKHR, "vkDestroySwapchainKHR"),
    MK_VK_ENTRY(getSwapchainImagesKHR, "vkGetSwapchainImagesKHR"),
    MK_VK_ENTRY(acquireNextImageKHR, "vkAcquireNextImageKHR"),
    MK_VK_ENTRY(queuePresentKHR, "vkQueuePresentKHR"),
    MK_VK_ENTRY(createSemaphore, "vkCreateSemaphore"),
    MK_VK_ENTRY(destroySemaphore, "vkDestroySemaphore"),
    MK_VK_ENTRY(cmdBlitImage, "vkCmdBlitImage"),
    MK_VK_ENTRY(deviceWaitIdle, "vkDeviceWaitIdle"),
};
#undef MK_VK_ENTRY

void vkLoadDispatch(VkDispatch& vk, VkInstance instance) {
    for (const VkEntry& entry : kVkEntries) {
        PFN_vkVoidFunction function = nullptr;
        if (instance != VK_NULL_HANDLE) function = vk.getInstanceProc(instance, entry.name);
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(&vk) + entry.offset) =
            reinterpret_cast<void*>(function);
    }
}

// A faulty Vulkan driver can raise an access violation inside the loader
// (observed with the Intel ICD on some systems). These guards turn that into a
// clean "Vulkan unavailable" so the device falls back to Direct3D 11.
VkResult vkCreateInstanceGuarded(PFN_vkCreateInstance create, const VkInstanceCreateInfo* info,
                                 VkInstance* instance) {
    __try {
        return create(info, nullptr, instance);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
}

struct VkBufferRes {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct VkMesh {
    VkBufferRes vertex;
    VkBufferRes index;
    uint32_t indexCount = 0;
    bool skinned = false;
};

struct VkTexture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

struct VkRawBuffer {
    VkBufferRes res;
    uint32_t size = 0;
};

struct VkShader {
    VkPipeline pipeline = VK_NULL_HANDLE;      // the LDR scene pass (post off)
    VkPipeline pipelineHdr = VK_NULL_HANDLE;   // the HDR scene pass (post on)
};

// Per-draw constants live in a dynamic-offset uniform buffer: the model matrix
// changes between draws, so writing one shared block while the command buffer
// is recording would make every draw in the frame read the last value. Each
// draw gets its own 256-byte (or driver-aligned) slot instead.
const uint32_t kVkUboSlots = 256;

struct VkState {
    VkDispatch vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkImage colorImage = VK_NULL_HANDLE;
    VkDeviceMemory colorMemory = VK_NULL_HANDLE;
    VkImageView colorView = VK_NULL_HANDLE;
    VkImage depthImage = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;
    VkBufferRes readback;
    VkBufferRes frameUbo;
    VkBufferRes objectUbo;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkTexture white;
    VkPipeline defaultPipeline = VK_NULL_HANDLE;
    bool recording = false;
    VkImageLayout colorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t uboStride = 256;
    uint32_t uboSlot = 0;
    // MKOD 1.0.7: a visible window gets a real swap chain. The frame is rendered
    // into the colour image as before and then blitted into the swap chain
    // image on the GPU - the read-back and the GDI blit of `vkBlitToWindow` are
    // only the fallback for a machine whose surface cannot be created.
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D swapExtent{0, 0};
    std::vector<VkImage> swapImages;
    VkSemaphore imageAvailable = VK_NULL_HANDLE;
    VkSemaphore renderFinished = VK_NULL_HANDLE;
    bool present = false;
    // --- MKOD 1.0.7: the shadow map, the HDR chain and the effect pipelines ---
    // The frame is recorded into one command buffer: the shadow pass first, then
    // the scene pass, then (when post is on) the four fullscreen passes. The
    // scene pass is begun lazily so the shadow pass can go before it.
    VkImage shadowImage = VK_NULL_HANDLE;
    VkDeviceMemory shadowMemory = VK_NULL_HANDLE;
    VkImageView shadowView = VK_NULL_HANDLE;
    VkRenderPass shadowPass = VK_NULL_HANDLE;
    VkFramebuffer shadowFramebuffer = VK_NULL_HANDLE;
    int32_t shadowExtent = 0;
    VkImage hdrImage = VK_NULL_HANDLE;
    VkDeviceMemory hdrMemory = VK_NULL_HANDLE;
    VkImageView hdrView = VK_NULL_HANDLE;
    VkRenderPass hdrPass = VK_NULL_HANDLE;
    VkFramebuffer hdrFramebuffer = VK_NULL_HANDLE;
    VkImage bloomImage[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceMemory bloomMemory[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImageView bloomView[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkRenderPass bloomPass = VK_NULL_HANDLE;
    VkFramebuffer bloomFramebuffer[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    int32_t bloomWidth = 0;
    int32_t bloomHeight = 0;
    VkRenderPass compositePass = VK_NULL_HANDLE;
    VkFramebuffer compositeFramebuffer = VK_NULL_HANDLE;
    // MKOD 1.0.7: Dear ImGui draws into the finished 8-bit image, after the post
    // chain, through a pass that is compatible with the scene pass (the same two
    // attachments) but loads what the composite wrote instead of clearing it.
    VkRenderPass imguiPass = VK_NULL_HANDLE;
    VkFramebuffer imguiFramebuffer = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> sets;
    VkPipeline defaultPipelineHdr = VK_NULL_HANDLE;
    VkPipeline skinPipeline = VK_NULL_HANDLE;
    VkPipeline skinPipelineHdr = VK_NULL_HANDLE;
    VkPipeline shadowPipeline = VK_NULL_HANDLE;
    VkPipeline skyPipeline = VK_NULL_HANDLE;
    VkPipeline skyPipelineHdr = VK_NULL_HANDLE;
    VkPipeline brightPipeline = VK_NULL_HANDLE;
    VkPipeline blurPipeline = VK_NULL_HANDLE;
    VkPipeline compositePipeline = VK_NULL_HANDLE;
    bool sceneStarted = false;
    bool sceneFinished = false;
    uint32_t sceneClear = 0xFF000000u;
};

uint32_t vkMemoryTypeIndex(const VkState& state, uint32_t typeBits,
                           VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties memory{};
    state.vk.getMemoryProperties(state.physical, &memory);
    for (uint32_t index = 0; index < memory.memoryTypeCount; ++index) {
        if ((typeBits & (1u << index)) != 0 &&
            (memory.memoryTypes[index].propertyFlags & properties) == properties) {
            return index;
        }
    }
    return UINT32_MAX;
}

bool vkCreateBufferResource(VkState& state, VkDeviceSize size, VkBufferUsageFlags usage,
                            VkMemoryPropertyFlags properties, VkBufferRes& out) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (state.vk.createBuffer(state.device, &info, nullptr, &out.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    state.vk.getBufferMemoryRequirements(state.device, out.buffer, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = vkMemoryTypeIndex(state, requirements.memoryTypeBits, properties);
    if (allocate.memoryTypeIndex == UINT32_MAX ||
        state.vk.allocateMemory(state.device, &allocate, nullptr, &out.memory) != VK_SUCCESS) {
        return false;
    }
    if (state.vk.bindBufferMemory(state.device, out.buffer, out.memory, 0) != VK_SUCCESS) return false;
    out.size = size;
    if ((properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0) {
        if (state.vk.mapMemory(state.device, out.memory, 0, size, 0, &out.mapped) != VK_SUCCESS) {
            return false;
        }
    }
    return true;
}

bool vkCreateImageResource(VkState& state, VkFormat format, uint32_t width, uint32_t height,
                           VkImageUsageFlags usage, VkImageAspectFlags aspect, VkImage& image,
                           VkDeviceMemory& memory, VkImageView& view) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (state.vk.createImage(state.device, &info, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    state.vk.getImageMemoryRequirements(state.device, image, &requirements);
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = vkMemoryTypeIndex(state, requirements.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocate.memoryTypeIndex == UINT32_MAX) {
        allocate.memoryTypeIndex = vkMemoryTypeIndex(state, requirements.memoryTypeBits, 0);
    }
    if (allocate.memoryTypeIndex == UINT32_MAX ||
        state.vk.allocateMemory(state.device, &allocate, nullptr, &memory) != VK_SUCCESS) {
        return false;
    }
    if (state.vk.bindImageMemory(state.device, image, memory, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = aspect;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.layerCount = 1;
    return state.vk.createImageView(state.device, &viewInfo, nullptr, &view) == VK_SUCCESS;
}

bool vkCreateRenderPass(VkState& state) {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 1;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 2;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;
    return state.vk.createRenderPass(state.device, &info, nullptr, &state.renderPass) == VK_SUCCESS;
}

// MKOD 1.0.7: the depth-only shadow pass. It leaves the shadow map in
// SHADER_READ_ONLY_OPTIMAL so the scene shader can sample it.
VkRenderPass vkCreateShadowPass(VkState& state) {
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_D32_SFLOAT;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 0;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (state.vk.createRenderPass(state.device, &info, nullptr, &pass) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pass;
}

// A colour render pass: the HDR scene pass (with depth) and the bloom/composite
// passes (colour only). The final layout lets the next pass sample the result.
VkRenderPass vkCreateColorPass(VkState& state, VkFormat format, VkImageLayout finalLayout,
                               bool withDepth) {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = format;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = finalLayout;
    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 1;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = attachments;
    if (withDepth) {
        attachments[1].format = VK_FORMAT_D32_SFLOAT;
        attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        subpass.pDepthStencilAttachment = &depthRef;
        info.attachmentCount = 2;
    }
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (state.vk.createRenderPass(state.device, &info, nullptr, &pass) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pass;
}

// The pass the interface is drawn in when the post chain ran: the finished 8-bit
// image is loaded (not cleared) and the depth attachment is kept, so the pass
// stays compatible with the pipeline Dear ImGui built for the scene pass.
VkRenderPass vkCreateImguiPass(VkState& state) {
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 1;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dependency.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 2;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (state.vk.createRenderPass(state.device, &info, nullptr, &pass) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pass;
}

bool vkCreateEffectPasses(VkState& state) {
    state.shadowPass = vkCreateShadowPass(state);
    state.hdrPass = vkCreateColorPass(state, VK_FORMAT_R16G16B16A16_SFLOAT,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
    state.bloomPass = vkCreateColorPass(state, VK_FORMAT_R16G16B16A16_SFLOAT,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
    state.compositePass = vkCreateColorPass(state, VK_FORMAT_R8G8B8A8_UNORM,
                                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
    state.imguiPass = vkCreateImguiPass(state);
    return state.shadowPass != VK_NULL_HANDLE && state.hdrPass != VK_NULL_HANDLE &&
           state.bloomPass != VK_NULL_HANDLE && state.compositePass != VK_NULL_HANDLE &&
           state.imguiPass != VK_NULL_HANDLE;
}

void vkDestroyTargets(VkState& state) {
    if (state.framebuffer != VK_NULL_HANDLE) {
        state.vk.destroyFramebuffer(state.device, state.framebuffer, nullptr);
    }
    if (state.colorView != VK_NULL_HANDLE) state.vk.destroyImageView(state.device, state.colorView, nullptr);
    if (state.colorImage != VK_NULL_HANDLE) state.vk.destroyImage(state.device, state.colorImage, nullptr);
    if (state.colorMemory != VK_NULL_HANDLE) state.vk.freeMemory(state.device, state.colorMemory, nullptr);
    if (state.depthView != VK_NULL_HANDLE) state.vk.destroyImageView(state.device, state.depthView, nullptr);
    if (state.depthImage != VK_NULL_HANDLE) state.vk.destroyImage(state.device, state.depthImage, nullptr);
    if (state.depthMemory != VK_NULL_HANDLE) state.vk.freeMemory(state.device, state.depthMemory, nullptr);
    if (state.readback.buffer != VK_NULL_HANDLE) {
        state.vk.destroyBuffer(state.device, state.readback.buffer, nullptr);
    }
    if (state.readback.memory != VK_NULL_HANDLE) {
        state.vk.freeMemory(state.device, state.readback.memory, nullptr);
    }
    // MKOD 1.0.7: the shadow map, the HDR target and the two bloom targets.
    if (state.shadowFramebuffer != VK_NULL_HANDLE) {
        state.vk.destroyFramebuffer(state.device, state.shadowFramebuffer, nullptr);
    }
    if (state.shadowView != VK_NULL_HANDLE) state.vk.destroyImageView(state.device, state.shadowView, nullptr);
    if (state.shadowImage != VK_NULL_HANDLE) state.vk.destroyImage(state.device, state.shadowImage, nullptr);
    if (state.shadowMemory != VK_NULL_HANDLE) state.vk.freeMemory(state.device, state.shadowMemory, nullptr);
    if (state.hdrFramebuffer != VK_NULL_HANDLE) {
        state.vk.destroyFramebuffer(state.device, state.hdrFramebuffer, nullptr);
    }
    if (state.hdrView != VK_NULL_HANDLE) state.vk.destroyImageView(state.device, state.hdrView, nullptr);
    if (state.hdrImage != VK_NULL_HANDLE) state.vk.destroyImage(state.device, state.hdrImage, nullptr);
    if (state.hdrMemory != VK_NULL_HANDLE) state.vk.freeMemory(state.device, state.hdrMemory, nullptr);
    for (int i = 0; i < 2; ++i) {
        if (state.bloomFramebuffer[i] != VK_NULL_HANDLE) {
            state.vk.destroyFramebuffer(state.device, state.bloomFramebuffer[i], nullptr);
        }
        if (state.bloomView[i] != VK_NULL_HANDLE) state.vk.destroyImageView(state.device, state.bloomView[i], nullptr);
        if (state.bloomImage[i] != VK_NULL_HANDLE) state.vk.destroyImage(state.device, state.bloomImage[i], nullptr);
        if (state.bloomMemory[i] != VK_NULL_HANDLE) state.vk.freeMemory(state.device, state.bloomMemory[i], nullptr);
        state.bloomFramebuffer[i] = VK_NULL_HANDLE;
        state.bloomView[i] = VK_NULL_HANDLE;
        state.bloomImage[i] = VK_NULL_HANDLE;
        state.bloomMemory[i] = VK_NULL_HANDLE;
    }
    if (state.compositeFramebuffer != VK_NULL_HANDLE) {
        state.vk.destroyFramebuffer(state.device, state.compositeFramebuffer, nullptr);
    }
    if (state.imguiFramebuffer != VK_NULL_HANDLE) {
        state.vk.destroyFramebuffer(state.device, state.imguiFramebuffer, nullptr);
    }
    state.framebuffer = VK_NULL_HANDLE;
    state.colorView = VK_NULL_HANDLE;
    state.colorImage = VK_NULL_HANDLE;
    state.colorMemory = VK_NULL_HANDLE;
    state.depthView = VK_NULL_HANDLE;
    state.depthImage = VK_NULL_HANDLE;
    state.depthMemory = VK_NULL_HANDLE;
    state.shadowFramebuffer = VK_NULL_HANDLE;
    state.shadowView = VK_NULL_HANDLE;
    state.shadowImage = VK_NULL_HANDLE;
    state.shadowMemory = VK_NULL_HANDLE;
    state.hdrFramebuffer = VK_NULL_HANDLE;
    state.hdrView = VK_NULL_HANDLE;
    state.hdrImage = VK_NULL_HANDLE;
    state.hdrMemory = VK_NULL_HANDLE;
    state.compositeFramebuffer = VK_NULL_HANDLE;
    state.imguiFramebuffer = VK_NULL_HANDLE;
    state.readback = VkBufferRes();
}

bool vkBeginCommands(VkState& state);
bool vkEndCommands(VkState& state);

bool vkCreateTargets(Device& device, VkState& state, int32_t width, int32_t height) {
    vkDestroyTargets(state);
    if (!vkCreateImageResource(state, VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(width),
                               static_cast<uint32_t>(height),
                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, state.colorImage, state.colorMemory,
                               state.colorView)) {
        setError(device, "Vulkan colour target creation failed");
        return false;
    }
    if (!vkCreateImageResource(state, VK_FORMAT_D32_SFLOAT, static_cast<uint32_t>(width),
                               static_cast<uint32_t>(height),
                               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                               VK_IMAGE_ASPECT_DEPTH_BIT, state.depthImage, state.depthMemory,
                               state.depthView)) {
        setError(device, "Vulkan depth buffer creation failed");
        return false;
    }
    const VkDeviceSize readbackSize =
        static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4;
    if (!vkCreateBufferResource(state, readbackSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                state.readback)) {
        setError(device, "Vulkan read-back buffer creation failed");
        return false;
    }
    VkImageView views[2] = {state.colorView, state.depthView};
    VkFramebufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = state.renderPass;
    info.attachmentCount = 2;
    info.pAttachments = views;
    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(height);
    info.layers = 1;
    if (state.vk.createFramebuffer(state.device, &info, nullptr, &state.framebuffer) != VK_SUCCESS) {
        setError(device, "Vulkan framebuffer creation failed");
        return false;
    }
    // MKOD 1.0.7: the shadow map, the HDR scene target, the two bloom targets and
    // the composite framebuffer.
    const int32_t shadowSize = device.shadowSize > 0 ? device.shadowSize : 1024;
    state.shadowExtent = shadowSize;
    if (!vkCreateImageResource(state, VK_FORMAT_D32_SFLOAT, static_cast<uint32_t>(shadowSize),
                               static_cast<uint32_t>(shadowSize),
                               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_IMAGE_ASPECT_DEPTH_BIT, state.shadowImage, state.shadowMemory,
                               state.shadowView)) {
        setError(device, "Vulkan shadow map creation failed");
        return false;
    }
    VkFramebufferCreateInfo shadowInfo{};
    shadowInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    shadowInfo.renderPass = state.shadowPass;
    shadowInfo.attachmentCount = 1;
    shadowInfo.pAttachments = &state.shadowView;
    shadowInfo.width = static_cast<uint32_t>(shadowSize);
    shadowInfo.height = static_cast<uint32_t>(shadowSize);
    shadowInfo.layers = 1;
    if (state.vk.createFramebuffer(state.device, &shadowInfo, nullptr, &state.shadowFramebuffer) !=
        VK_SUCCESS) {
        setError(device, "Vulkan shadow framebuffer creation failed");
        return false;
    }
    // Put the shadow map in a layout the scene shader can sample before the first
    // shadow pass fills it: a frame whose casters are still empty samples it too.
    if (vkBeginCommands(state)) {
        VkImageMemoryBarrier shadowBarrier{};
        shadowBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        shadowBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        shadowBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        shadowBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        shadowBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        shadowBarrier.image = state.shadowImage;
        shadowBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        shadowBarrier.subresourceRange.levelCount = 1;
        shadowBarrier.subresourceRange.layerCount = 1;
        shadowBarrier.srcAccessMask = 0;
        shadowBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                                    nullptr, 1, &shadowBarrier);
        vkEndCommands(state);
    }
    if (!vkCreateImageResource(state, VK_FORMAT_R16G16B16A16_SFLOAT,
                               static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, state.hdrImage, state.hdrMemory,
                               state.hdrView)) {
        setError(device, "Vulkan HDR target creation failed");
        return false;
    }
    VkImageView hdrViews[2] = {state.hdrView, state.depthView};
    VkFramebufferCreateInfo hdrInfo{};
    hdrInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    hdrInfo.renderPass = state.hdrPass;
    hdrInfo.attachmentCount = 2;
    hdrInfo.pAttachments = hdrViews;
    hdrInfo.width = static_cast<uint32_t>(width);
    hdrInfo.height = static_cast<uint32_t>(height);
    hdrInfo.layers = 1;
    if (state.vk.createFramebuffer(state.device, &hdrInfo, nullptr, &state.hdrFramebuffer) !=
        VK_SUCCESS) {
        setError(device, "Vulkan HDR framebuffer creation failed");
        return false;
    }
    state.bloomWidth = width > 1 ? width / 2 : 1;
    state.bloomHeight = height > 1 ? height / 2 : 1;
    for (int i = 0; i < 2; ++i) {
        if (!vkCreateImageResource(state, VK_FORMAT_R16G16B16A16_SFLOAT,
                                   static_cast<uint32_t>(state.bloomWidth),
                                   static_cast<uint32_t>(state.bloomHeight),
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_SAMPLED_BIT,
                                   VK_IMAGE_ASPECT_COLOR_BIT, state.bloomImage[i],
                                   state.bloomMemory[i], state.bloomView[i])) {
            setError(device, "Vulkan bloom target creation failed");
            return false;
        }
        VkFramebufferCreateInfo bloomInfo{};
        bloomInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        bloomInfo.renderPass = state.bloomPass;
        bloomInfo.attachmentCount = 1;
        bloomInfo.pAttachments = &state.bloomView[i];
        bloomInfo.width = static_cast<uint32_t>(state.bloomWidth);
        bloomInfo.height = static_cast<uint32_t>(state.bloomHeight);
        bloomInfo.layers = 1;
        if (state.vk.createFramebuffer(state.device, &bloomInfo, nullptr,
                                       &state.bloomFramebuffer[i]) != VK_SUCCESS) {
            setError(device, "Vulkan bloom framebuffer creation failed");
            return false;
        }
    }
    VkFramebufferCreateInfo compositeInfo{};
    compositeInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    compositeInfo.renderPass = state.compositePass;
    compositeInfo.attachmentCount = 1;
    compositeInfo.pAttachments = &state.colorView;
    compositeInfo.width = static_cast<uint32_t>(width);
    compositeInfo.height = static_cast<uint32_t>(height);
    compositeInfo.layers = 1;
    if (state.vk.createFramebuffer(state.device, &compositeInfo, nullptr,
                                   &state.compositeFramebuffer) != VK_SUCCESS) {
        setError(device, "Vulkan composite framebuffer creation failed");
        return false;
    }
    // The interface pass reads the same two attachments as the scene pass.
    VkFramebufferCreateInfo imguiInfo{};
    imguiInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    imguiInfo.renderPass = state.imguiPass;
    imguiInfo.attachmentCount = 2;
    imguiInfo.pAttachments = views;
    imguiInfo.width = static_cast<uint32_t>(width);
    imguiInfo.height = static_cast<uint32_t>(height);
    imguiInfo.layers = 1;
    if (state.vk.createFramebuffer(state.device, &imguiInfo, nullptr,
                                   &state.imguiFramebuffer) != VK_SUCCESS) {
        setError(device, "Vulkan interface framebuffer creation failed");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Vulkan presentation: the window has a surface and a swap chain, the finished
// colour image is blitted into the swap chain image on the GPU and presented.
// Without it the frame had to be copied back to the CPU and pushed through GDI,
// which cost an order of magnitude of frame rate (7 fps against 144 on a
// 960x600 window).
// ---------------------------------------------------------------------------

void vkDestroySwapchain(VkState& state) {
    if (state.swapchain != VK_NULL_HANDLE) {
        state.vk.destroySwapchainKHR(state.device, state.swapchain, nullptr);
        state.swapchain = VK_NULL_HANDLE;
    }
    if (state.imageAvailable != VK_NULL_HANDLE) {
        state.vk.destroySemaphore(state.device, state.imageAvailable, nullptr);
        state.imageAvailable = VK_NULL_HANDLE;
    }
    if (state.renderFinished != VK_NULL_HANDLE) {
        state.vk.destroySemaphore(state.device, state.renderFinished, nullptr);
        state.renderFinished = VK_NULL_HANDLE;
    }
    state.swapImages.clear();
    state.swapFormat = VK_FORMAT_UNDEFINED;
    state.swapExtent = VkExtent2D{0, 0};
    state.present = false;
}


// Creates (or recreates) the swap chain for the device's window. Returns false
// when the surface cannot present the colour image - the caller then keeps the
// read-back path, so a machine without a usable surface still shows its frames.
bool vkCreateSwapchain(Device& device, VkState& state) {
    vkDestroySwapchain(state);
    if (state.surface == VK_NULL_HANDLE || state.vk.createSwapchainKHR == nullptr ||
        state.vk.acquireNextImageKHR == nullptr || state.vk.queuePresentKHR == nullptr ||
        state.vk.cmdBlitImage == nullptr || state.vk.createSemaphore == nullptr) {
        return false;
    }
    VkSurfaceCapabilitiesKHR caps{};
    if (state.vk.getPhysicalDeviceSurfaceCapabilitiesKHR(state.physical, state.surface, &caps) !=
        VK_SUCCESS) {
        return false;
    }
    // The colour image is blitted into the swap chain image, so the surface has
    // to accept a transfer destination.
    if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) return false;
    uint32_t formatCount = 0;
    state.vk.getPhysicalDeviceSurfaceFormatsKHR(state.physical, state.surface, &formatCount,
                                                nullptr);
    if (formatCount == 0) return false;
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    state.vk.getPhysicalDeviceSurfaceFormatsKHR(state.physical, state.surface, &formatCount,
                                                formats.data());
    VkSurfaceFormatKHR chosen = formats[0];
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_UNORM ||
            format.format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = format;
            break;
        }
    }
    if (chosen.format == VK_FORMAT_UNDEFINED) chosen.format = VK_FORMAT_B8G8R8A8_UNORM;
    // Mailbox presents without waiting for the monitor and without tearing;
    // FIFO (vertical sync) is the one mode every implementation supports.
    uint32_t modeCount = 0;
    state.vk.getPhysicalDeviceSurfacePresentModesKHR(state.physical, state.surface, &modeCount,
                                                     nullptr);
    std::vector<VkPresentModeKHR> modes(modeCount);
    if (modeCount > 0) {
        state.vk.getPhysicalDeviceSurfacePresentModesKHR(state.physical, state.surface, &modeCount,
                                                         modes.data());
    }
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (const VkPresentModeKHR mode : modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            presentMode = mode;
            break;
        }
        if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR) presentMode = mode;
    }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu || extent.height == 0xFFFFFFFFu) {
        const uint32_t width = static_cast<uint32_t>(device.width);
        const uint32_t height = static_cast<uint32_t>(device.height);
        extent.width =
            std::min(std::max(width, caps.minImageExtent.width), caps.maxImageExtent.width);
        extent.height =
            std::min(std::max(height, caps.minImageExtent.height), caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) return false;
    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) imageCount = caps.maxImageCount;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0) {
        const VkCompositeAlphaFlagBitsKHR candidates[] = {
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
        for (const VkCompositeAlphaFlagBitsKHR candidate : candidates) {
            if ((caps.supportedCompositeAlpha & candidate) != 0) {
                alpha = candidate;
                break;
            }
        }
    }
    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = state.surface;
    info.minImageCount = imageCount;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = alpha;
    info.presentMode = presentMode;
    info.clipped = VK_TRUE;
    if (state.vk.createSwapchainKHR(state.device, &info, nullptr, &state.swapchain) != VK_SUCCESS ||
        state.swapchain == VK_NULL_HANDLE) {
        vkDestroySwapchain(state);
        return false;
    }
    uint32_t swapCount = 0;
    state.vk.getSwapchainImagesKHR(state.device, state.swapchain, &swapCount, nullptr);
    if (swapCount == 0) {
        vkDestroySwapchain(state);
        return false;
    }
    state.swapImages.resize(swapCount);
    if (state.vk.getSwapchainImagesKHR(state.device, state.swapchain, &swapCount,
                                       state.swapImages.data()) != VK_SUCCESS) {
        vkDestroySwapchain(state);
        return false;
    }
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (state.vk.createSemaphore(state.device, &semaphoreInfo, nullptr, &state.imageAvailable) !=
            VK_SUCCESS ||
        state.vk.createSemaphore(state.device, &semaphoreInfo, nullptr, &state.renderFinished) !=
            VK_SUCCESS) {
        vkDestroySwapchain(state);
        return false;
    }
    state.swapFormat = chosen.format;
    state.swapExtent = extent;
    state.present = true;
    return true;
}


// Blits the finished colour image into the swap chain image `index`. Recorded
// into the frame's own command buffer, right after its render pass; the blit
// scales, so a colour target of another size still fills the window.
void vkRecordBlit(VkState& state, uint32_t index, uint32_t sourceWidth, uint32_t sourceHeight) {
    VkImageMemoryBarrier toDestination{};
    toDestination.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toDestination.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toDestination.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toDestination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toDestination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toDestination.image = state.swapImages[index];
    toDestination.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    toDestination.subresourceRange.levelCount = 1;
    toDestination.subresourceRange.layerCount = 1;
    toDestination.srcAccessMask = 0;
    toDestination.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &toDestination);
    // The render pass already left the colour image in TRANSFER_SRC_OPTIMAL.
    VkImageBlit region{};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.srcOffsets[1].x = static_cast<int32_t>(sourceWidth);
    region.srcOffsets[1].y = static_cast<int32_t>(sourceHeight);
    region.srcOffsets[1].z = 1;
    region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.dstSubresource.layerCount = 1;
    region.dstOffsets[1].x = static_cast<int32_t>(state.swapExtent.width);
    region.dstOffsets[1].y = static_cast<int32_t>(state.swapExtent.height);
    region.dstOffsets[1].z = 1;
    state.vk.cmdBlitImage(state.command, state.colorImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          state.swapImages[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                          &region, VK_FILTER_LINEAR);
    VkImageMemoryBarrier toPresent = toDestination;
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toPresent.dstAccessMask = 0;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &toPresent);
}


// Starts recording the single command buffer used for a frame or a copy.
bool vkBeginCommands(VkState& state) {
    state.vk.resetCommandBuffer(state.command, 0);
    VkCommandBufferBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (state.vk.beginCommandBuffer(state.command, &info) != VK_SUCCESS) return false;
    state.recording = true;
    return true;
}

bool vkEndCommands(VkState& state) {
    if (!state.recording) return true;
    if (state.vk.endCommandBuffer(state.command) != VK_SUCCESS) {
        state.recording = false;
        return false;
    }
    state.recording = false;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &state.command;
    if (state.vk.queueSubmit(state.queue, 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS) return false;
    return state.vk.queueWaitIdle(state.queue) == VK_SUCCESS;
}

// Creates an RGBA8 sampled image and uploads the pixels through a staging buffer.
bool vkUploadTexture(VkState& state, int32_t width, int32_t height, const uint8_t* rgba,
                     VkTexture& out) {
    if (!vkCreateImageResource(state, VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(width),
                               static_cast<uint32_t>(height),
                               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, out.image, out.memory, out.view)) {
        return false;
    }
    const VkDeviceSize size =
        static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4;
    VkBufferRes staging;
    if (!vkCreateBufferResource(state, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                staging)) {
        return false;
    }
    std::memcpy(staging.mapped, rgba, static_cast<size_t>(size));
    if (!vkBeginCommands(state)) return false;
    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = out.image;
    toTransfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    toTransfer.subresourceRange.levelCount = 1;
    toTransfer.subresourceRange.layerCount = 1;
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &toTransfer);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    state.vk.cmdCopyBufferToImage(state.command, staging.buffer, out.image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    VkImageMemoryBarrier toShader{};
    toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShader.image = out.image;
    toShader.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    toShader.subresourceRange.levelCount = 1;
    toShader.subresourceRange.layerCount = 1;
    toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &toShader);
    const bool ok = vkEndCommands(state);
    state.vk.destroyBuffer(state.device, staging.buffer, nullptr);
    state.vk.freeMemory(state.device, staging.memory, nullptr);
    return ok;
}


// The vertex input modes of the effect pipelines: none (a fullscreen triangle
// driven by VertexIndex), the default mesh or the skinned mesh.
enum VkVertexMode { VkVmNone = 0, VkVmMesh = 1, VkVmSkin = 2 };

VkPipeline vkCreatePipelineEx(Device& device, VkState& state, const uint8_t* vsBytes,
                              size_t vsSize, const char* vsEntry, const uint8_t* psBytes,
                              size_t psSize, const char* psEntry, int vertexMode, bool depthTest,
                              bool depthWrite, bool hasColor, VkRenderPass renderPass) {
    if (vsSize == 0 || psSize == 0 || (vsSize % 4) != 0 || (psSize % 4) != 0) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vsInfo{};
    vsInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vsInfo.codeSize = vsSize;
    vsInfo.pCode = reinterpret_cast<const uint32_t*>(vsBytes);
    VkShaderModule vsModule = VK_NULL_HANDLE;
    if (state.vk.createShaderModule(state.device, &vsInfo, nullptr, &vsModule) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo psInfo{};
    psInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    psInfo.codeSize = psSize;
    psInfo.pCode = reinterpret_cast<const uint32_t*>(psBytes);
    VkShaderModule psModule = VK_NULL_HANDLE;
    if (state.vk.createShaderModule(state.device, &psInfo, nullptr, &psModule) != VK_SUCCESS) {
        state.vk.destroyShaderModule(state.device, vsModule, nullptr);
        return VK_NULL_HANDLE;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    // The HLSL entry points are VSMain/VSSkin/VSSky/VSPost and their pixel
    // counterparts (see tools/shader/scene.hlsl); the SPIR-V keeps those names.
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vsModule;
    stages[0].pName = vsEntry;
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = psModule;
    stages[1].pName = psEntry;
    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = vertexMode == VkVmSkin ? sizeof(SkinVertex) : sizeof(Vertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attributes[5]{};
    attributes[0].location = 0;
    attributes[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attributes[0].offset = 0;
    attributes[1].location = 1;
    attributes[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    attributes[1].offset = 12;
    attributes[2].location = 2;
    attributes[2].format = VK_FORMAT_R32G32_SFLOAT;
    attributes[2].offset = 24;
    attributes[3].location = 3;
    attributes[3].format = VK_FORMAT_R32G32B32A32_UINT;
    attributes[3].offset = 32;
    attributes[4].location = 4;
    attributes[4].format = VK_FORMAT_R32G32B32A32_SFLOAT;
    attributes[4].offset = 48;
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (vertexMode != VkVmNone) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = vertexMode == VkVmSkin ? 5u : 3u;
        vertexInput.pVertexAttributeDescriptions = attributes;
    }
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depthState{};
    depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthState.depthTestEnable = depthTest ? VK_TRUE : VK_FALSE;
    depthState.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
    depthState.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = hasColor ? 1u : 0u;
    blend.pAttachments = hasColor ? &blendAttachment : nullptr;
    VkDynamicState dynamicStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &inputAssembly;
    info.pViewportState = &viewportState;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depthState;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = state.pipelineLayout;
    info.renderPass = renderPass;
    info.subpass = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult created =
        state.vk.createGraphicsPipelines(state.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
    state.vk.destroyShaderModule(state.device, vsModule, nullptr);
    state.vk.destroyShaderModule(state.device, psModule, nullptr);
    if (created != VK_SUCCESS) {
        setError(device, "Vulkan pipeline creation failed");
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

// The classic scene pipeline (VSMain/PSMain, default mesh, depth on) of the LDR
// scene pass; used for user shader programs.
VkPipeline vkCreatePipeline(Device& device, VkState& state, const uint8_t* vsBytes,
                            size_t vsSize, const uint8_t* psBytes, size_t psSize) {
    return vkCreatePipelineEx(device, state, vsBytes, vsSize, "VSMain", psBytes, psSize, "PSMain",
                              VkVmMesh, true, true, true, state.renderPass);
}

void vkShutdown(Device& device);

// A failed init must not leave a half-built device behind: the wrapper runs
// vkShutdown (which tolerates null handles) and reports the failure so the
// caller can fall back to another backend.
bool vkInitInternal(Device& device, std::string& info, std::string& error) {
    VkState* state = new VkState();
    device.impl = state;
    state->vk.module = LoadLibraryA("vulkan-1.dll");
    if (state->vk.module == nullptr) {
        error = "vulkan-1.dll not installed";
        return false;
    }
    state->vk.getInstanceProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(state->vk.module, "vkGetInstanceProcAddr"));
    if (state->vk.getInstanceProc == nullptr) {
        error = "vkGetInstanceProcAddr missing";
        return false;
    }
    state->vk.createInstance = reinterpret_cast<PFN_vkCreateInstance>(
        state->vk.getInstanceProc(VK_NULL_HANDLE, "vkCreateInstance"));
    if (state->vk.createInstance == nullptr) {
        error = "vkCreateInstance missing";
        return false;
    }
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "MKOD";
    app.applicationVersion = 1;
    app.pEngineName = "MKOD runtime";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_1;
    // A visible window presents through a surface of its own, so the instance
    // needs the surface extensions. A device without a window (the tests) does
    // not ask for them and works on a loader without them.
    const char* surfaceExtensions[2] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                        VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    const bool wantsSurface = device.visible && device.hwnd != nullptr;
    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &app;
    instanceInfo.enabledExtensionCount = wantsSurface ? 2u : 0u;
    instanceInfo.ppEnabledExtensionNames = wantsSurface ? surfaceExtensions : nullptr;
    if (vkCreateInstanceGuarded(state->vk.createInstance, &instanceInfo, &state->instance) !=
            VK_SUCCESS ||
        state->instance == VK_NULL_HANDLE) {
        error = "vkCreateInstance failed";
        return false;
    }
    vkLoadDispatch(state->vk, state->instance);
    if (state->vk.enumeratePhysicalDevices == nullptr || state->vk.createDevice == nullptr) {
        error = "the Vulkan loader has no device entry points";
        return false;
    }
    if (wantsSurface && state->vk.createWin32SurfaceKHR != nullptr) {
        VkWin32SurfaceCreateInfoKHR surfaceInfo{};
        surfaceInfo.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        surfaceInfo.hinstance = GetModuleHandleW(nullptr);
        surfaceInfo.hwnd = device.hwnd;
        if (state->vk.createWin32SurfaceKHR(state->instance, &surfaceInfo, nullptr,
                                            &state->surface) != VK_SUCCESS) {
            state->surface = VK_NULL_HANDLE;
        }
    }
    uint32_t deviceCount = 0;
    state->vk.enumeratePhysicalDevices(state->instance, &deviceCount, nullptr);
    if (deviceCount == 0) {
        error = "no Vulkan physical device";
        return false;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    state->vk.enumeratePhysicalDevices(state->instance, &deviceCount, devices.data());
    // A laptop has an integrated and a discrete GPU: the discrete one is picked
    // (Direct3D picks its adapter the same way), unless `g3d.use_gpu` or
    // MKOD_GPU named another one.
    int32_t bestScore = -1;
    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        state->vk.getPhysicalDeviceProperties(candidate, &properties);
        uint32_t familyCount = 0;
        state->vk.getQueueFamilyProperties(candidate, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        state->vk.getQueueFamilyProperties(candidate, &familyCount, families.data());
        uint32_t graphicsFamily = UINT32_MAX;
        for (uint32_t index = 0; index < familyCount; ++index) {
            if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                graphicsFamily = index;
                break;
            }
        }
        if (graphicsFamily == UINT32_MAX) continue;
        // A window's surface has to be presentable from the graphics queue.
        if (state->surface != VK_NULL_HANDLE &&
            state->vk.getPhysicalDeviceSurfaceSupportKHR != nullptr) {
            VkBool32 supported = VK_FALSE;
            if (state->vk.getPhysicalDeviceSurfaceSupportKHR(candidate, graphicsFamily,
                                                             state->surface, &supported) !=
                    VK_SUCCESS ||
                supported != VK_TRUE) {
                continue;
            }
        }
        int32_t score = 0;
        if (adapterChosen(properties.deviceName)) {
            score = 3000000;
        } else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            score = 2000000;
        } else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            score = 1000000;
        } else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) {
            score = 500000;
        }
        // The largest device-local heap breaks the tie between two GPUs of the
        // same kind (megabytes, so it stays below the type bonus).
        VkPhysicalDeviceMemoryProperties memory{};
        state->vk.getMemoryProperties(candidate, &memory);
        uint64_t local = 0;
        for (uint32_t index = 0; index < memory.memoryHeapCount; ++index) {
            if ((memory.memoryHeaps[index].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 &&
                memory.memoryHeaps[index].size > local) {
                local = memory.memoryHeaps[index].size;
            }
        }
        score += static_cast<int32_t>(local / (64ull * 1024ull * 1024ull));
        if (score <= bestScore) continue;
        bestScore = score;
        state->physical = candidate;
        state->queueFamily = graphicsFamily;
        // MKOD 1.0.7: a slot holds the whole Frame constant buffer (4752 bytes
        // with the 64 bone matrices), not a 256-byte block, or one draw's
        // constants would overwrite the previous draw's in the shared buffer.
        const uint32_t alignment = properties.limits.minUniformBufferOffsetAlignment > 64u
                                       ? static_cast<uint32_t>(
                                             properties.limits.minUniformBufferOffsetAlignment)
                                       : 64u;
        const uint32_t needed = mkod_gfx3d_shaders::kFrameSize > mkod_gfx3d_shaders::kObjectSize
                                    ? mkod_gfx3d_shaders::kFrameSize
                                    : mkod_gfx3d_shaders::kObjectSize;
        state->uboStride = ((needed + alignment - 1u) / alignment) * alignment;
        info = std::string(properties.deviceName) + " | Vulkan " +
               std::to_string(VK_VERSION_MAJOR(properties.apiVersion)) + "." +
               std::to_string(VK_VERSION_MINOR(properties.apiVersion));
    }
    if (state->physical == VK_NULL_HANDLE) {
        error = "no Vulkan device with a graphics queue";
        return false;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = state->queueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    const char* deviceExtensions[1] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (state->surface != VK_NULL_HANDLE) {
        deviceInfo.enabledExtensionCount = 1;
        deviceInfo.ppEnabledExtensionNames = deviceExtensions;
    }
    if (state->vk.createDevice(state->physical, &deviceInfo, nullptr, &state->device) !=
            VK_SUCCESS ||
        state->device == VK_NULL_HANDLE) {
        error = "vkCreateDevice failed";
        return false;
    }
    state->vk.getDeviceQueue(state->device, state->queueFamily, 0, &state->queue);
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = state->queueFamily;
    if (state->vk.createCommandPool(state->device, &poolInfo, nullptr, &state->commandPool) !=
        VK_SUCCESS) {
        error = "vkCreateCommandPool failed";
        return false;
    }
    VkCommandBufferAllocateInfo commandInfo{};
    commandInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandInfo.commandPool = state->commandPool;
    commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandInfo.commandBufferCount = 1;
    if (state->vk.allocateCommandBuffers(state->device, &commandInfo, &state->command) !=
        VK_SUCCESS) {
        error = "vkAllocateCommandBuffers failed";
        return false;
    }
    if (!vkCreateRenderPass(*state)) {
        error = "vkCreateRenderPass failed";
        return false;
    }
    if (!vkCreateEffectPasses(*state)) {
        error = "vkCreateEffectPasses failed";
        return false;
    }
    VkDescriptorSetLayoutBinding bindings[6]{};
    for (int i = 0; i < 2; ++i) {
        bindings[i].binding = i == 0 ? mkod_gfx3d_shaders::kVkFrameBinding
                                     : mkod_gfx3d_shaders::kVkObjectBinding;
        // Dynamic offsets: every draw in a frame gets its own constants.
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindings[2].binding = mkod_gfx3d_shaders::kVkTextureBinding;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[3].binding = mkod_gfx3d_shaders::kVkSamplerBinding;
    bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[3].descriptorCount = 1;
    bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // MKOD 1.0.7: the second texture - the shadow map in the scene pass, the
    // bloom in the composite pass.
    bindings[4].binding = mkod_gfx3d_shaders::kVkExtraTextureBinding;
    bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[4].descriptorCount = 1;
    bindings[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[5].binding = mkod_gfx3d_shaders::kVkExtraSamplerBinding;
    bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[5].descriptorCount = 1;
    bindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 6;
    layoutInfo.pBindings = bindings;
    if (state->vk.createDescriptorSetLayout(state->device, &layoutInfo, nullptr,
                                            &state->setLayout) != VK_SUCCESS) {
        error = "vkCreateDescriptorSetLayout failed";
        return false;
    }
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &state->setLayout;
    if (state->vk.createPipelineLayout(state->device, &pipelineLayoutInfo, nullptr,
                                       &state->pipelineLayout) != VK_SUCCESS) {
        error = "vkCreatePipelineLayout failed";
        return false;
    }
    VkDescriptorPoolSize poolSizes[3]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    poolSizes[0].descriptorCount = 2 * kVkUboSlots;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    poolSizes[1].descriptorCount = 2 * kVkUboSlots;
    poolSizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLER;
    poolSizes[2].descriptorCount = 2 * kVkUboSlots;
    VkDescriptorPoolCreateInfo poolCreate{};
    poolCreate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolCreate.maxSets = kVkUboSlots;
    poolCreate.poolSizeCount = 3;
    poolCreate.pPoolSizes = poolSizes;
    if (state->vk.createDescriptorPool(state->device, &poolCreate, nullptr, &state->pool) !=
        VK_SUCCESS) {
        error = "vkCreateDescriptorPool failed";
        return false;
    }
    // MKOD 1.0.7: one descriptor set per draw, so each draw keeps its own
    // textures (the scene reads the shadow map, the post passes read their
    // sources) while the command buffer is still recording.
    std::vector<VkDescriptorSetLayout> layouts(kVkUboSlots, state->setLayout);
    VkDescriptorSetAllocateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setInfo.descriptorPool = state->pool;
    setInfo.descriptorSetCount = kVkUboSlots;
    setInfo.pSetLayouts = layouts.data();
    state->sets.resize(kVkUboSlots);
    if (state->vk.allocateDescriptorSets(state->device, &setInfo, state->sets.data()) !=
        VK_SUCCESS) {
        error = "vkAllocateDescriptorSets failed";
        return false;
    }
    VkSamplerCreateInfo samplerCreate{};
    samplerCreate.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerCreate.magFilter = VK_FILTER_LINEAR;
    samplerCreate.minFilter = VK_FILTER_LINEAR;
    samplerCreate.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerCreate.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerCreate.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerCreate.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerCreate.maxLod = 0.0f;
    if (state->vk.createSampler(state->device, &samplerCreate, nullptr, &state->sampler) !=
        VK_SUCCESS) {
        error = "vkCreateSampler failed";
        return false;
    }
    const uint8_t white[4] = {255, 255, 255, 255};
    if (!vkUploadTexture(*state, 1, 1, white, state->white)) {
        error = "Vulkan fallback texture creation failed";
        return false;
    }
    if (!vkCreateBufferResource(*state, static_cast<VkDeviceSize>(state->uboStride) * kVkUboSlots,
                                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                state->frameUbo) ||
        !vkCreateBufferResource(*state, static_cast<VkDeviceSize>(state->uboStride) * kVkUboSlots,
                                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                state->objectUbo)) {
        error = "Vulkan constant buffer creation failed";
        return false;
    }
    if (!vkCreateTargets(device, *state, device.width, device.height)) {
        error = device.error;
        return false;
    }
    // A visible window presents through the swap chain of its surface. When the
    // surface cannot be created the device keeps working and `vkEnd` falls back
    // to the read-back + GDI blit.
    if (state->surface != VK_NULL_HANDLE) vkCreateSwapchain(device, *state);
    state->defaultPipeline = vkCreatePipeline(device, *state, mkod_gfx3d_shaders::kVsSpv,
                                              mkod_gfx3d_shaders::kVsSpvSize,
                                              mkod_gfx3d_shaders::kPsSpv,
                                              mkod_gfx3d_shaders::kPsSpvSize);
    // MKOD 1.0.7: the effect pipelines - each scene pipeline exists for the LDR
    // and the HDR scene pass, the shadow/bloom/composite passes get their own.
    state->defaultPipelineHdr = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kVsSpv, mkod_gfx3d_shaders::kVsSpvSize, "VSMain",
        mkod_gfx3d_shaders::kPsSpv, mkod_gfx3d_shaders::kPsSpvSize, "PSMain", VkVmMesh, true, true,
        true, state->hdrPass);
    state->skinPipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kSkinVsSpv, mkod_gfx3d_shaders::kSkinVsSpvSize,
        "VSSkin", mkod_gfx3d_shaders::kSkinPsSpv, mkod_gfx3d_shaders::kSkinPsSpvSize, "PSMain",
        VkVmSkin, true, true, true, state->renderPass);
    state->skinPipelineHdr = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kSkinVsSpv, mkod_gfx3d_shaders::kSkinVsSpvSize,
        "VSSkin", mkod_gfx3d_shaders::kSkinPsSpv, mkod_gfx3d_shaders::kSkinPsSpvSize, "PSMain",
        VkVmSkin, true, true, true, state->hdrPass);
    state->shadowPipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kShadowVsSpv, mkod_gfx3d_shaders::kShadowVsSpvSize,
        "VSMain", mkod_gfx3d_shaders::kShadowPsSpv, mkod_gfx3d_shaders::kShadowPsSpvSize,
        "PSShadow", VkVmMesh, true, true, false, state->shadowPass);
    state->skyPipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kSkyVsSpv, mkod_gfx3d_shaders::kSkyVsSpvSize, "VSSky",
        mkod_gfx3d_shaders::kSkyPsSpv, mkod_gfx3d_shaders::kSkyPsSpvSize, "PSSky", VkVmNone, true,
        false, true, state->renderPass);
    state->skyPipelineHdr = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kSkyVsSpv, mkod_gfx3d_shaders::kSkyVsSpvSize, "VSSky",
        mkod_gfx3d_shaders::kSkyPsSpv, mkod_gfx3d_shaders::kSkyPsSpvSize, "PSSky", VkVmNone, true,
        false, true, state->hdrPass);
    state->brightPipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kBrightVsSpv, mkod_gfx3d_shaders::kBrightVsSpvSize,
        "VSPost", mkod_gfx3d_shaders::kBrightPsSpv, mkod_gfx3d_shaders::kBrightPsSpvSize,
        "PSBright", VkVmNone, false, false, true, state->bloomPass);
    state->blurPipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kBlurVsSpv, mkod_gfx3d_shaders::kBlurVsSpvSize,
        "VSPost", mkod_gfx3d_shaders::kBlurPsSpv, mkod_gfx3d_shaders::kBlurPsSpvSize, "PSBlur",
        VkVmNone, false, false, true, state->bloomPass);
    state->compositePipeline = vkCreatePipelineEx(
        device, *state, mkod_gfx3d_shaders::kCompositeVsSpv,
        mkod_gfx3d_shaders::kCompositeVsSpvSize, "VSPost", mkod_gfx3d_shaders::kCompositePsSpv,
        mkod_gfx3d_shaders::kCompositePsSpvSize, "PSComposite", VkVmNone, false, false, true,
        state->compositePass);
    if (state->defaultPipeline == VK_NULL_HANDLE || state->defaultPipelineHdr == VK_NULL_HANDLE ||
        state->skinPipeline == VK_NULL_HANDLE || state->skinPipelineHdr == VK_NULL_HANDLE ||
        state->shadowPipeline == VK_NULL_HANDLE || state->skyPipeline == VK_NULL_HANDLE ||
        state->skyPipelineHdr == VK_NULL_HANDLE || state->brightPipeline == VK_NULL_HANDLE ||
        state->blurPipeline == VK_NULL_HANDLE || state->compositePipeline == VK_NULL_HANDLE) {
        error = device.error.empty() ? "Vulkan pipeline creation failed" : device.error;
        return false;
    }
    return true;
}

void vkShutdown(Device& device) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return;
    if (state->queue != VK_NULL_HANDLE) state->vk.queueWaitIdle(state->queue);
    vkDestroyTargets(*state);
    VkPipeline pipelines[] = {state->defaultPipeline,  state->defaultPipelineHdr,
                              state->skinPipeline,    state->skinPipelineHdr,
                              state->shadowPipeline,  state->skyPipeline,
                              state->skyPipelineHdr,  state->brightPipeline,
                              state->blurPipeline,    state->compositePipeline};
    for (VkPipeline pipeline : pipelines) {
        if (pipeline != VK_NULL_HANDLE) {
            state->vk.destroyPipeline(state->device, pipeline, nullptr);
        }
    }
    if (state->sampler != VK_NULL_HANDLE) state->vk.destroySampler(state->device, state->sampler, nullptr);
    if (state->white.view != VK_NULL_HANDLE) state->vk.destroyImageView(state->device, state->white.view, nullptr);
    if (state->white.image != VK_NULL_HANDLE) state->vk.destroyImage(state->device, state->white.image, nullptr);
    if (state->white.memory != VK_NULL_HANDLE) state->vk.freeMemory(state->device, state->white.memory, nullptr);
    if (state->frameUbo.buffer != VK_NULL_HANDLE) state->vk.destroyBuffer(state->device, state->frameUbo.buffer, nullptr);
    if (state->frameUbo.memory != VK_NULL_HANDLE) state->vk.freeMemory(state->device, state->frameUbo.memory, nullptr);
    if (state->objectUbo.buffer != VK_NULL_HANDLE) state->vk.destroyBuffer(state->device, state->objectUbo.buffer, nullptr);
    if (state->objectUbo.memory != VK_NULL_HANDLE) state->vk.freeMemory(state->device, state->objectUbo.memory, nullptr);
    if (state->pool != VK_NULL_HANDLE) state->vk.destroyDescriptorPool(state->device, state->pool, nullptr);
    if (state->pipelineLayout != VK_NULL_HANDLE) state->vk.destroyPipelineLayout(state->device, state->pipelineLayout, nullptr);
    if (state->setLayout != VK_NULL_HANDLE) state->vk.destroyDescriptorSetLayout(state->device, state->setLayout, nullptr);
    if (state->renderPass != VK_NULL_HANDLE) state->vk.destroyRenderPass(state->device, state->renderPass, nullptr);
    VkRenderPass effectPasses[] = {state->shadowPass, state->hdrPass, state->bloomPass,
                                   state->compositePass, state->imguiPass};
    for (VkRenderPass pass : effectPasses) {
        if (pass != VK_NULL_HANDLE) state->vk.destroyRenderPass(state->device, pass, nullptr);
    }
    if (state->commandPool != VK_NULL_HANDLE) state->vk.destroyCommandPool(state->device, state->commandPool, nullptr);
    vkDestroySwapchain(*state);
    if (state->surface != VK_NULL_HANDLE && state->vk.destroySurfaceKHR != nullptr) {
        state->vk.destroySurfaceKHR(state->instance, state->surface, nullptr);
        state->surface = VK_NULL_HANDLE;
    }
    if (state->device != VK_NULL_HANDLE) state->vk.destroyDevice(state->device, nullptr);
    if (state->instance != VK_NULL_HANDLE) state->vk.destroyInstance(state->instance, nullptr);
    if (state->vk.module != nullptr) FreeLibrary(state->vk.module);
    delete state;
    device.impl = nullptr;
}

bool vkInit(Device& device, std::string& info, std::string& error) {
    if (vkInitInternal(device, info, error)) return true;
    vkShutdown(device);
    return false;
}

bool vkResize(Device& device, int32_t width, int32_t height) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return false;
    state->vk.queueWaitIdle(state->queue);
    if (!vkCreateTargets(device, *state, width, height)) return false;
    // The swap chain follows the window: a new size needs a new one.
    if (state->present) return vkCreateSwapchain(device, *state);
    return true;
}

void vkEnsureScenePass(Device& device, VkState& state);

bool vkBegin(Device& device, uint32_t clear) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return false;
    if (!vkBeginCommands(*state)) return false;
    state->uboSlot = 0;
    // MKOD 1.0.7: the scene render pass is begun lazily (`vkEnsureScenePass`), so
    // the shadow pass can be recorded before it in the same command buffer.
    state->sceneClear = clear;
    state->sceneStarted = false;
    state->sceneFinished = false;
    return true;
}

// The fallback for a window whose surface could not be created (or whose swap
// chain is gone): the colour image is copied back to the CPU and blitted with
// GDI. Reading host-visible memory is slow, so the swap chain of `vkPresent`
// is the path a visible window normally takes.
void vkBlitToWindow(Device& device, VkState& state) {
    if (device.hwnd == nullptr || state.readback.mapped == nullptr) return;
    if (!vkBeginCommands(state)) return;
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = state.colorImage;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = static_cast<uint32_t>(device.width);
    region.imageExtent.height = static_cast<uint32_t>(device.height);
    region.imageExtent.depth = 1;
    state.vk.cmdCopyImageToBuffer(state.command, state.colorImage,
                                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, state.readback.buffer, 1,
                                  &region);
    if (!vkEndCommands(state)) return;
    uint8_t* pixels = static_cast<uint8_t*>(state.readback.mapped);
    const size_t count = static_cast<size_t>(device.width) * static_cast<size_t>(device.height);
    for (size_t index = 0; index < count; ++index) {
        const uint8_t red = pixels[index * 4 + 0];
        pixels[index * 4 + 0] = pixels[index * 4 + 2];  // the DIB wants B,G,R,X
        pixels[index * 4 + 2] = red;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = device.width;
    info.bmiHeader.biHeight = -device.height;  // row 0 is the top of the image
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(device.hwnd);
    if (dc == nullptr) return;
    StretchDIBits(dc, 0, 0, device.width, device.height, 0, 0, device.width, device.height, pixels,
                  &info, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(device.hwnd, dc);
}

// Finishes the frame in the swap chain: acquires the next image, records the
// blit into the frame's own command buffer, submits it with the semaphores and
// presents. A swap chain that went out of date (the window was resized or moved
// to another monitor) is rebuilt and the frame is simply dropped.
bool vkPresent(Device& device, VkState& state) {
    uint32_t index = 0;
    const VkResult acquired = state.vk.acquireNextImageKHR(
        state.device, state.swapchain, UINT64_MAX, state.imageAvailable, VK_NULL_HANDLE, &index);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        state.vk.endCommandBuffer(state.command);
        state.recording = false;
        state.vk.queueWaitIdle(state.queue);
        vkCreateSwapchain(device, state);
        return true;
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
        state.vk.endCommandBuffer(state.command);
        state.recording = false;
        state.vk.queueWaitIdle(state.queue);
        return true;
    }
    vkRecordBlit(state, index, static_cast<uint32_t>(device.width),
                 static_cast<uint32_t>(device.height));
    if (state.vk.endCommandBuffer(state.command) != VK_SUCCESS) {
        state.recording = false;
        return false;
    }
    state.recording = false;
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &state.imageAvailable;
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &state.command;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &state.renderFinished;
    if (state.vk.queueSubmit(state.queue, 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS) return false;
    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &state.renderFinished;
    present.swapchainCount = 1;
    present.pSwapchains = &state.swapchain;
    present.pImageIndices = &index;
    const VkResult presented = state.vk.queuePresentKHR(state.queue, &present);
    state.vk.queueWaitIdle(state.queue);
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
        vkCreateSwapchain(device, state);
    }
    return true;
}

bool vkEnd(Device& device) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return false;
    // `vkBegin` could not start the command buffer: there is nothing to end.
    if (!state->recording) return true;
    if (state->sceneStarted) {
        state->vk.cmdEndRenderPass(state->command);
        state->sceneStarted = false;
    } else if (!state->sceneFinished) {
        // No draw happened this frame: still clear the scene target.
        vkEnsureScenePass(device, *state);
        state->vk.cmdEndRenderPass(state->command);
        state->sceneStarted = false;
    }
    if (state->present && state->swapchain != VK_NULL_HANDLE) return vkPresent(device, *state);
    if (!vkEndCommands(*state)) return false;
    if (device.visible) vkBlitToWindow(device, *state);
    return true;
}

bool vkReadPixel(Device& device, int32_t x, int32_t y, uint32_t& color) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || state->recording) return false;
    if (x < 0 || y < 0 || x >= device.width || y >= device.height) return false;
    if (!vkBeginCommands(*state)) return false;
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = state->colorImage;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    state->vk.cmdPipelineBarrier(state->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = static_cast<uint32_t>(device.width);
    region.imageExtent.height = static_cast<uint32_t>(device.height);
    region.imageExtent.depth = 1;
    state->vk.cmdCopyImageToBuffer(state->command, state->colorImage,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, state->readback.buffer, 1,
                                   &region);
    if (!vkEndCommands(*state)) return false;
    const uint8_t* pixels = static_cast<const uint8_t*>(state->readback.mapped);
    if (pixels == nullptr) return false;
    const size_t offset =
        (static_cast<size_t>(y) * static_cast<size_t>(device.width) + static_cast<size_t>(x)) * 4;
    color = packArgb(pixels[offset], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3]);
    return true;
}

void* vkCreateMesh(Device& device, Mesh& mesh) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return nullptr;
    // MKOD 1.0.7: a skinned mesh uploads its `SkinVertex` stream (bones + weights).
    const bool skinned = mesh.skinned();
    if ((!skinned && mesh.vertices.empty()) || mesh.indices.empty()) return nullptr;
    VkMesh* result = new VkMesh();
    result->indexCount = static_cast<uint32_t>(mesh.indices.size());
    result->skinned = skinned;
    const VkDeviceSize vertexSize = skinned ? mesh.skin.size() * sizeof(SkinVertex)
                                            : mesh.vertices.size() * sizeof(Vertex);
    const void* vertexData = skinned ? static_cast<const void*>(mesh.skin.data())
                                     : static_cast<const void*>(mesh.vertices.data());
    const VkDeviceSize indexSize = mesh.indices.size() * sizeof(uint32_t);
    const VkMemoryPropertyFlags host =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!vkCreateBufferResource(*state, vertexSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, host,
                                result->vertex) ||
        !vkCreateBufferResource(*state, indexSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, host,
                                result->index)) {
        setError(device, "Vulkan mesh upload failed");
        delete result;
        return nullptr;
    }
    std::memcpy(result->vertex.mapped, vertexData, static_cast<size_t>(vertexSize));
    std::memcpy(result->index.mapped, mesh.indices.data(), static_cast<size_t>(indexSize));
    return result;
}

void vkDestroyMesh(Device& device, Mesh& mesh) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkMesh* gpu = static_cast<VkMesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr) return;
    if (gpu->vertex.buffer != VK_NULL_HANDLE) {
        state->vk.destroyBuffer(state->device, gpu->vertex.buffer, nullptr);
    }
    if (gpu->vertex.memory != VK_NULL_HANDLE) {
        state->vk.freeMemory(state->device, gpu->vertex.memory, nullptr);
    }
    if (gpu->index.buffer != VK_NULL_HANDLE) {
        state->vk.destroyBuffer(state->device, gpu->index.buffer, nullptr);
    }
    if (gpu->index.memory != VK_NULL_HANDLE) {
        state->vk.freeMemory(state->device, gpu->index.memory, nullptr);
    }
    delete gpu;
    mesh.gpu = nullptr;
}

void* vkCreateTexture(Device& device, Texture& texture) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || state->recording || texture.rgba.empty()) return nullptr;
    VkTexture* result = new VkTexture();
    if (!vkUploadTexture(*state, texture.width, texture.height, texture.rgba.data(), *result)) {
        setError(device, "Vulkan texture upload failed");
        delete result;
        return nullptr;
    }
    return result;
}

void vkDestroyTexture(Device& device, Texture& texture) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkTexture* gpu = static_cast<VkTexture*>(texture.gpu);
    if (state == nullptr || gpu == nullptr) return;
    if (gpu->view != VK_NULL_HANDLE) {
        state->vk.destroyImageView(state->device, gpu->view, nullptr);
    }
    if (gpu->image != VK_NULL_HANDLE) {
        state->vk.destroyImage(state->device, gpu->image, nullptr);
    }
    if (gpu->memory != VK_NULL_HANDLE) {
        state->vk.freeMemory(state->device, gpu->memory, nullptr);
    }
    delete gpu;
    texture.gpu = nullptr;
}

void* vkCreateBuffer(Device& device, RawBuffer& buffer) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || buffer.data.empty()) return nullptr;
    VkRawBuffer* result = new VkRawBuffer();
    result->size = static_cast<uint32_t>(buffer.data.size());
    // One usage mask for every kind: the same raw buffer can be drawn as a
    // vertex list, bound as an index list or read as constants.
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!vkCreateBufferResource(*state, buffer.data.size(), usage,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                result->res)) {
        setError(device, "Vulkan buffer creation failed");
        delete result;
        return nullptr;
    }
    std::memcpy(result->res.mapped, buffer.data.data(), buffer.data.size());
    buffer.gpu = result;
    return result;
}

void vkDestroyBuffer(Device& device, RawBuffer& buffer) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkRawBuffer* gpu = static_cast<VkRawBuffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr) return;
    if (gpu->res.buffer != VK_NULL_HANDLE) {
        state->vk.destroyBuffer(state->device, gpu->res.buffer, nullptr);
    }
    if (gpu->res.memory != VK_NULL_HANDLE) {
        state->vk.freeMemory(state->device, gpu->res.memory, nullptr);
    }
    delete gpu;
    buffer.gpu = nullptr;
}

bool vkUpdateBuffer(Device& device, RawBuffer& buffer) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkRawBuffer* gpu = static_cast<VkRawBuffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr || gpu->res.mapped == nullptr) return false;
    const size_t bytes = std::min(buffer.data.size(), static_cast<size_t>(gpu->size));
    if (bytes > 0) std::memcpy(gpu->res.mapped, buffer.data.data(), bytes);
    return true;
}

void* vkCreateShader(Device& device, ShaderProgram& shader) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr) return nullptr;
    if (shader.defaults) {
        VkShader* result = new VkShader();
        result->pipeline = VK_NULL_HANDLE;  // null means "use the default pipeline"
        return result;
    }
    VkPipeline pipeline = vkCreatePipeline(device, *state, shader.spvVs.data(),
                                           shader.spvVs.size(), shader.spvPs.data(),
                                           shader.spvPs.size());
    if (pipeline == VK_NULL_HANDLE) return nullptr;
    // The same program for the HDR scene pass (post-processing on): the two
    // scene render passes have different colour formats, so a pipeline is tied
    // to one of them.
    VkPipeline pipelineHdr = vkCreatePipelineEx(
        device, *state, shader.spvVs.data(), shader.spvVs.size(), "VSMain", shader.spvPs.data(),
        shader.spvPs.size(), "PSMain", VkVmMesh, true, true, true, state->hdrPass);
    VkShader* result = new VkShader();
    result->pipeline = pipeline;
    result->pipelineHdr = pipelineHdr;
    return result;
}

void vkDestroyShader(Device& device, ShaderProgram& shader) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkShader* gpu = static_cast<VkShader*>(shader.gpu);
    if (state == nullptr || gpu == nullptr) return;
    if (gpu->pipeline != VK_NULL_HANDLE) {
        state->vk.destroyPipeline(state->device, gpu->pipeline, nullptr);
    }
    if (gpu->pipelineHdr != VK_NULL_HANDLE) {
        state->vk.destroyPipeline(state->device, gpu->pipelineHdr, nullptr);
    }
    delete gpu;
    shader.gpu = nullptr;
}

// Begins the scene render pass if it has not started yet. The shadow pass runs
// before it, so `vkBegin` only starts the command buffer.
void vkEnsureScenePass(Device& device, VkState& state) {
    if (state.sceneStarted) return;
    float color[4];
    clearToRgba(state.sceneClear, color);
    VkClearValue clears[2]{};
    clears[0].color.float32[0] = color[0];
    clears[0].color.float32[1] = color[1];
    clears[0].color.float32[2] = color[2];
    clears[0].color.float32[3] = color[3];
    clears[1].depthStencil.depth = 1.0f;
    clears[1].depthStencil.stencil = 0;
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = device.post ? state.hdrPass : state.renderPass;
    pass.framebuffer = device.post ? state.hdrFramebuffer : state.framebuffer;
    pass.renderArea.extent.width = static_cast<uint32_t>(device.width);
    pass.renderArea.extent.height = static_cast<uint32_t>(device.height);
    pass.clearValueCount = 2;
    pass.pClearValues = clears;
    state.vk.cmdBeginRenderPass(state.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    // The viewport height is negative: HLSL clip space has Y up, Vulkan has Y down.
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = static_cast<float>(device.height);
    viewport.width = static_cast<float>(device.width);
    viewport.height = -static_cast<float>(device.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    state.vk.cmdSetViewport(state.command, 0, 1, &viewport);
    VkRect2D scissor{};
    scissor.extent.width = static_cast<uint32_t>(device.width);
    scissor.extent.height = static_cast<uint32_t>(device.height);
    state.vk.cmdSetScissor(state.command, 0, 1, &scissor);
    state.sceneStarted = true;
}

// Allocates one constant slot and one descriptor set for a draw and writes the
// frame/object constants and the two textures into it.
bool vkAllocDraw(Device& device, VkState& state, VkImageView tex0, VkImageView tex1,
                 VkDescriptorSet& outSet, uint32_t& outOffset) {
    if (state.uboSlot >= kVkUboSlots) {
        setError(device, "Vulkan: more than 256 draws in one frame");
        return false;
    }
    const uint32_t slot = state.uboSlot++;
    const size_t offset = static_cast<size_t>(slot) * state.uboStride;
    FrameConstants frame{};
    fillFrame(device, frame);
    ObjectConstants object{};
    std::memcpy(object.tint, device.tint, sizeof(object.tint));
    std::memcpy(object.params, device.objParams, sizeof(object.params));
    std::memcpy(static_cast<uint8_t*>(state.frameUbo.mapped) + offset, &frame,
                mkod_gfx3d_shaders::kFrameSize);
    std::memcpy(static_cast<uint8_t*>(state.objectUbo.mapped) + offset, &object,
                mkod_gfx3d_shaders::kObjectSize);
    VkDescriptorSet set = state.sets[slot];
    VkDescriptorBufferInfo frameInfo{state.frameUbo.buffer, 0, mkod_gfx3d_shaders::kFrameSize};
    VkDescriptorBufferInfo objectInfo{state.objectUbo.buffer, 0, mkod_gfx3d_shaders::kObjectSize};
    VkDescriptorImageInfo image0{};
    image0.imageView = tex0;
    image0.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo image1{};
    image1.imageView = tex1;
    image1.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo samplerInfo{};
    samplerInfo.sampler = state.sampler;
    VkWriteDescriptorSet writes[6]{};
    for (int i = 0; i < 6; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].descriptorCount = 1;
    }
    writes[0].dstBinding = mkod_gfx3d_shaders::kVkFrameBinding;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[0].pBufferInfo = &frameInfo;
    writes[1].dstBinding = mkod_gfx3d_shaders::kVkObjectBinding;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &objectInfo;
    writes[2].dstBinding = mkod_gfx3d_shaders::kVkTextureBinding;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[2].pImageInfo = &image0;
    writes[3].dstBinding = mkod_gfx3d_shaders::kVkSamplerBinding;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[3].pImageInfo = &samplerInfo;
    writes[4].dstBinding = mkod_gfx3d_shaders::kVkExtraTextureBinding;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[4].pImageInfo = &image1;
    writes[5].dstBinding = mkod_gfx3d_shaders::kVkExtraSamplerBinding;
    writes[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[5].pImageInfo = &samplerInfo;
    state.vk.updateDescriptorSets(state.device, 6, writes, 0, nullptr);
    outSet = set;
    outOffset = static_cast<uint32_t>(offset);
    return true;
}

// Binds the pipeline and the descriptor set of a draw.
void vkBindDraw(Device& device, VkState& state, VkPipeline pipeline, VkDescriptorSet set,
                uint32_t offset) {
    (void)device;
    state.vk.cmdBindPipeline(state.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const uint32_t dynamicOffsets[2] = {offset, offset};
    state.vk.cmdBindDescriptorSets(state.command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                   state.pipelineLayout, 0, 1, &set, 2, dynamicOffsets);
}

bool vkDrawMesh(Device& device, Mesh& mesh, Texture* texture) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkMesh* gpu = static_cast<VkMesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording) return false;
    vkEnsureScenePass(device, *state);
    VkShader* shader =
        device.shader != nullptr ? static_cast<VkShader*>(device.shader->gpu) : nullptr;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (shader != nullptr && shader->pipeline != VK_NULL_HANDLE) {
        pipeline = device.post ? shader->pipelineHdr : shader->pipeline;
    }
    if (pipeline == VK_NULL_HANDLE) {
        // MKOD 1.0.7: a skinned mesh draws with the bone-blending pipeline.
        if (gpu->skinned) {
            pipeline = device.post ? state->skinPipelineHdr : state->skinPipeline;
        } else {
            pipeline = device.post ? state->defaultPipelineHdr : state->defaultPipeline;
        }
    }
    if (pipeline == VK_NULL_HANDLE) return false;
    const VkImageView tex0 = texture != nullptr && texture->gpu != nullptr
                                 ? static_cast<VkTexture*>(texture->gpu)->view
                                 : state->white.view;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t offset = 0;
    if (!vkAllocDraw(device, *state, tex0, state->shadowView, set, offset)) return false;
    vkBindDraw(device, *state, pipeline, set, offset);
    const VkDeviceSize bufferOffset = 0;
    state->vk.cmdBindVertexBuffers(state->command, 0, 1, &gpu->vertex.buffer, &bufferOffset);
    state->vk.cmdBindIndexBuffer(state->command, gpu->index.buffer, 0, VK_INDEX_TYPE_UINT32);
    state->vk.cmdDrawIndexed(state->command, gpu->indexCount, 1, 0, 0, 0);
    return true;
}

bool vkDrawRaw(Device& device, RawBuffer& buffer, uint32_t first, uint32_t count) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkRawBuffer* gpu = static_cast<VkRawBuffer*>(buffer.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording) return false;
    vkEnsureScenePass(device, *state);
    VkShader* shader =
        device.shader != nullptr ? static_cast<VkShader*>(device.shader->gpu) : nullptr;
    VkPipeline pipeline = device.post ? state->defaultPipelineHdr : state->defaultPipeline;
    if (shader != nullptr && shader->pipeline != VK_NULL_HANDLE) {
        VkPipeline custom = device.post ? shader->pipelineHdr : shader->pipeline;
        if (custom != VK_NULL_HANDLE) pipeline = custom;
    }
    if (pipeline == VK_NULL_HANDLE) return false;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t offset = 0;
    if (!vkAllocDraw(device, *state, state->white.view, state->shadowView, set, offset)) {
        return false;
    }
    vkBindDraw(device, *state, pipeline, set, offset);
    const VkDeviceSize bufferOffset = 0;
    state->vk.cmdBindVertexBuffers(state->command, 0, 1, &gpu->res.buffer, &bufferOffset);
    state->vk.cmdDraw(state->command, count, 1, first, 0);
    return true;
}

// --- MKOD 1.0.7: the shadow pass, the skybox and the post-processing chain ----

// Switches the output to the depth-only shadow map and clears it.
bool vkBeginShadow(Device& device) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || !state->recording || state->sceneStarted) return false;
    VkClearValue clear{};
    clear.depthStencil.depth = 1.0f;
    clear.depthStencil.stencil = 0;
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = state->shadowPass;
    pass.framebuffer = state->shadowFramebuffer;
    pass.renderArea.extent.width = static_cast<uint32_t>(state->shadowExtent);
    pass.renderArea.extent.height = static_cast<uint32_t>(state->shadowExtent);
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    state->vk.cmdBeginRenderPass(state->command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    // The shadow viewport flips Y like the scene viewport, so the light's clip
    // space and `uShadowMat` agree.
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = static_cast<float>(state->shadowExtent);
    viewport.width = static_cast<float>(state->shadowExtent);
    viewport.height = -static_cast<float>(state->shadowExtent);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    state->vk.cmdSetViewport(state->command, 0, 1, &viewport);
    VkRect2D scissor{};
    scissor.extent.width = static_cast<uint32_t>(state->shadowExtent);
    scissor.extent.height = static_cast<uint32_t>(state->shadowExtent);
    state->vk.cmdSetScissor(state->command, 0, 1, &scissor);
    return true;
}

// One caster into the shadow map: the default vertex layout, the shadow pipeline.
bool vkDrawShadow(Device& device, Mesh& mesh) {
    VkState* state = static_cast<VkState*>(device.impl);
    VkMesh* gpu = static_cast<VkMesh*>(mesh.gpu);
    if (state == nullptr || gpu == nullptr || !state->recording ||
        state->shadowPipeline == VK_NULL_HANDLE) {
        return false;
    }
    // The shadow pass reads the default vertex layout; a skinned caster is not
    // part of the shadow map.
    if (gpu->skinned) return true;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t offset = 0;
    if (!vkAllocDraw(device, *state, state->white.view, state->white.view, set, offset)) {
        return false;
    }
    vkBindDraw(device, *state, state->shadowPipeline, set, offset);
    const VkDeviceSize bufferOffset = 0;
    state->vk.cmdBindVertexBuffers(state->command, 0, 1, &gpu->vertex.buffer, &bufferOffset);
    state->vk.cmdBindIndexBuffer(state->command, gpu->index.buffer, 0, VK_INDEX_TYPE_UINT32);
    state->vk.cmdDrawIndexed(state->command, gpu->indexCount, 1, 0, 0, 0);
    return true;
}

// Ends the shadow pass, makes the depth visible to the scene shader and starts
// the scene pass.
bool vkEndShadow(Device& device) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || !state->recording) return false;
    state->vk.cmdEndRenderPass(state->command);
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = state->shadowImage;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    state->vk.cmdPipelineBarrier(state->command, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                                 1, &barrier);
    vkEnsureScenePass(device, *state);
    return true;
}

// The skybox: one triangle over the screen, the depth test keeps the scene.
bool vkDrawSky(Device& device, Texture* atlas) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || atlas == nullptr || atlas->gpu == nullptr || !state->recording) {
        return false;
    }
    vkEnsureScenePass(device, *state);
    VkPipeline pipeline = device.post ? state->skyPipelineHdr : state->skyPipeline;
    if (pipeline == VK_NULL_HANDLE) return false;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t offset = 0;
    if (!vkAllocDraw(device, *state, static_cast<VkTexture*>(atlas->gpu)->view,
                     state->shadowView, set, offset)) {
        return false;
    }
    vkBindDraw(device, *state, pipeline, set, offset);
    state->vk.cmdDraw(state->command, 3, 1, 0, 0);
    return true;
}

// One fullscreen pass of the post-processing chain: `source` is sampled at t0,
// `extra` at t1 and the result lands in `framebuffer` (whose image is
// `targetImage`). A barrier after the pass makes the target readable by the
// next pass (or by the read-back / present when it is the final image).
bool vkEffectPass(Device& device, VkState& state, VkPipeline pipeline, VkRenderPass renderPass,
                  VkFramebuffer framebuffer, VkImage targetImage, bool final, int32_t width,
                  int32_t height, VkImageView source, VkImageView extra, const float tint[4],
                  const float params[4]) {
    if (pipeline == VK_NULL_HANDLE) return false;
    VkClearValue clear{};
    clear.color.float32[0] = 0.0f;
    clear.color.float32[1] = 0.0f;
    clear.color.float32[2] = 0.0f;
    clear.color.float32[3] = 0.0f;
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = renderPass;
    pass.framebuffer = framebuffer;
    pass.renderArea.extent.width = static_cast<uint32_t>(width);
    pass.renderArea.extent.height = static_cast<uint32_t>(height);
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    state.vk.cmdBeginRenderPass(state.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = static_cast<float>(height);
    viewport.width = static_cast<float>(width);
    viewport.height = -static_cast<float>(height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    state.vk.cmdSetViewport(state.command, 0, 1, &viewport);
    VkRect2D scissor{};
    scissor.extent.width = static_cast<uint32_t>(width);
    scissor.extent.height = static_cast<uint32_t>(height);
    state.vk.cmdSetScissor(state.command, 0, 1, &scissor);
    // The scalars of the pass go through the Object constant buffer.
    float savedTint[4];
    float savedParams[4];
    std::memcpy(savedTint, device.tint, sizeof(savedTint));
    std::memcpy(savedParams, device.objParams, sizeof(savedParams));
    std::memcpy(device.tint, tint, sizeof(device.tint));
    std::memcpy(device.objParams, params, sizeof(device.objParams));
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t offset = 0;
    const bool ok = vkAllocDraw(device, state, source, extra, set, offset);
    std::memcpy(device.tint, savedTint, sizeof(savedTint));
    std::memcpy(device.objParams, savedParams, sizeof(savedParams));
    if (!ok) return false;
    vkBindDraw(device, state, pipeline, set, offset);
    state.vk.cmdDraw(state.command, 3, 1, 0, 0);
    state.vk.cmdEndRenderPass(state.command);
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = final ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                              : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.newLayout = barrier.oldLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = targetImage;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = final ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT;
    state.vk.cmdPipelineBarrier(state.command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                final ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                      : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                0, 0, nullptr, 0, nullptr, 1, &barrier);
    return true;
}

// The HDR chain: bright pass, blur across and back, then the composite into the
// 8-bit colour image.
bool vkPostChain(Device& device) {
    VkState* state = static_cast<VkState*>(device.impl);
    if (state == nullptr || !state->recording || state->hdrImage == VK_NULL_HANDLE) return false;
    // Close the scene pass (the HDR target is left in SHADER_READ_ONLY_OPTIMAL).
    if (!state->sceneStarted) vkEnsureScenePass(device, *state);
    state->vk.cmdEndRenderPass(state->command);
    state->sceneStarted = false;
    state->sceneFinished = true;
    VkImageMemoryBarrier hdrBarrier{};
    hdrBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    hdrBarrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    hdrBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    hdrBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hdrBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hdrBarrier.image = state->hdrImage;
    hdrBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    hdrBarrier.subresourceRange.levelCount = 1;
    hdrBarrier.subresourceRange.layerCount = 1;
    hdrBarrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    hdrBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    state->vk.cmdPipelineBarrier(state->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                                 1, &hdrBarrier);
    const float texelX = device.width > 0 ? 1.0f / static_cast<float>(device.width) : 0.0f;
    const float texelY = device.height > 0 ? 1.0f / static_cast<float>(device.height) : 0.0f;
    const float bright[4] = {device.bloomThreshold, 0.5f, 0.0f, 0.0f};
    const float blurX[4] = {1.0f / static_cast<float>(state->bloomWidth), 0.0f, 0.0f, 0.0f};
    const float blurY[4] = {0.0f, 1.0f / static_cast<float>(state->bloomHeight), 0.0f, 0.0f};
    const float composite[4] = {device.exposure, device.bloomStrength,
                                device.tonemap ? 1.0f : 0.0f, device.fxaa ? 1.0f : 0.0f};
    const float compositeParams[4] = {texelX, texelY, 0.0f, 0.0f};
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    vkEffectPass(device, *state, state->brightPipeline, state->bloomPass,
                 state->bloomFramebuffer[0], state->bloomImage[0], false, state->bloomWidth,
                 state->bloomHeight, state->hdrView, state->white.view, bright, none);
    vkEffectPass(device, *state, state->blurPipeline, state->bloomPass,
                 state->bloomFramebuffer[1], state->bloomImage[1], false, state->bloomWidth,
                 state->bloomHeight, state->bloomView[0], state->white.view, blurX, none);
    vkEffectPass(device, *state, state->blurPipeline, state->bloomPass,
                 state->bloomFramebuffer[0], state->bloomImage[0], false, state->bloomWidth,
                 state->bloomHeight, state->bloomView[1], state->white.view, blurY, none);
    vkEffectPass(device, *state, state->compositePipeline, state->compositePass,
                 state->compositeFramebuffer, state->colorImage, true, device.width,
                 device.height, state->hdrView, state->bloomView[0], composite, compositeParams);
    return true;
}

const BackendApi kVkApi = {vkInit,           vkShutdown,       vkResize,       vkBegin,
                           vkEnd,            vkReadPixel,      vkCreateMesh,   vkDestroyMesh,
                           vkCreateTexture,  vkDestroyTexture, vkCreateBuffer, vkDestroyBuffer,
                           vkUpdateBuffer,   vkCreateShader,   vkDestroyShader, vkDrawMesh,
                           vkDrawRaw,        vkBeginShadow,    vkDrawShadow,   vkEndShadow,
                           vkDrawSky,        vkPostChain};

// ---------------------------------------------------------------------------
// Dear ImGui (std.imgui): the backends attached to one device
// ---------------------------------------------------------------------------

const uint32_t kImguiDx12SrvSlots = 64;

struct ImguiBridge {
    Device* device = nullptr;
    int32_t backend = 0;
    bool platform = false;  // the Win32 platform backend is up
    // Direct3D 12: ImGui allocates the descriptors of its font atlas and of the
    // images it draws from a heap of its own, so the 64 texture slots std.gfx3d
    // keeps in the backend stay theirs.
    ID3D12DescriptorHeap* srvHeap = nullptr;
    uint32_t srvSize = 0;
    uint64_t srvLive = 0;  // one bit per slot: 1 while allocated
    // Vulkan: the entry points are resolved through the runtime's own dispatch,
    // so Dear ImGui needs no SDK and no import library (IMGUI_IMPL_VULKAN_NO_PROTOTYPES).
    PFN_vkGetInstanceProcAddr getInstanceProc = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    HMODULE vulkanModule = nullptr;
    // std.gfx3d textures already turned into ImTextureIDs (imgui.image).
    std::vector<std::pair<void*, uint64_t>> textures;
    // MKOD 1.0.7: with the post chain on the interface is drawn after the chain,
    // so the draw data of the frame waits here until `device.end()` (see
    // imguiFlushPending). Dear ImGui keeps it alive until the next new_frame().
    ImDrawData* pending = nullptr;
};

bool imguiDx12TakeSlot(ImguiBridge& bridge, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                       D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    if (bridge.srvHeap == nullptr) return false;
    for (uint32_t slot = 0; slot < kImguiDx12SrvSlots; ++slot) {
        if ((bridge.srvLive & (1ull << slot)) != 0) continue;
        bridge.srvLive |= (1ull << slot);
        D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle = bridge.srvHeap->GetCPUDescriptorHandleForHeapStart();
        cpuHandle.ptr += static_cast<SIZE_T>(slot) * bridge.srvSize;
        D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle = bridge.srvHeap->GetGPUDescriptorHandleForHeapStart();
        gpuHandle.ptr += static_cast<UINT64>(slot) * bridge.srvSize;
        if (cpu != nullptr) *cpu = cpuHandle;
        if (gpu != nullptr) *gpu = gpuHandle;
        return true;
    }
    return false;
}

void imguiDx12AllocSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
                       D3D12_GPU_DESCRIPTOR_HANDLE* outGpu) {
    ImguiBridge* bridge = static_cast<ImguiBridge*>(info->UserData);
    outCpu->ptr = 0;
    outGpu->ptr = 0;
    if (bridge == nullptr) return;
    if (!imguiDx12TakeSlot(*bridge, outCpu, outGpu)) {
        setError(*bridge->device, "imgui: out of Direct3D 12 descriptor slots");
    }
}

void imguiDx12FreeSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                      D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
    (void)gpu;
    ImguiBridge* bridge = static_cast<ImguiBridge*>(info->UserData);
    if (bridge == nullptr || bridge->srvHeap == nullptr || bridge->srvSize == 0) return;
    const D3D12_CPU_DESCRIPTOR_HANDLE start = bridge->srvHeap->GetCPUDescriptorHandleForHeapStart();
    if (cpu.ptr < start.ptr) return;
    const size_t slot = static_cast<size_t>(cpu.ptr - start.ptr) / bridge->srvSize;
    if (slot < kImguiDx12SrvSlots) bridge->srvLive &= ~(1ull << slot);
}

PFN_vkVoidFunction imguiVulkanLoader(const char* name, void* userData) {
    ImguiBridge* bridge = static_cast<ImguiBridge*>(userData);
    if (bridge == nullptr) return nullptr;
    PFN_vkVoidFunction function = nullptr;
    if (bridge->getInstanceProc != nullptr) {
        function = bridge->getInstanceProc(bridge->instance, name);
    }
    // Dear ImGui's function table also names the surface and swap chain entry
    // points of the KHR extensions. std.gfx3d renders into an off-screen image
    // and never enables them, so vkGetInstanceProcAddr answers null for those;
    // the loader's own exports (the trampolines of vulkan-1.dll) are handed out
    // instead. They are never called - no swap chain is created here - but the
    // backend insists that its table is complete.
    if (function == nullptr && bridge->vulkanModule != nullptr) {
        function = reinterpret_cast<PFN_vkVoidFunction>(GetProcAddress(bridge->vulkanModule, name));
    }
    return function;
}

// Creates the platform backend for the device's window and the renderer backend
// for whichever of the four backends is running.
bool imguiAttach(Device& device, std::string& error) {
    if (device.imgui != nullptr) return true;
    ImguiBridge* bridge = new ImguiBridge();
    bridge->device = &device;
    bridge->backend = device.backend;
    if (!ImGui_ImplWin32_Init(device.hwnd)) {
        delete bridge;
        error = "imgui: the Win32 platform backend could not start";
        return false;
    }
    bridge->platform = true;
    bool ok = false;
    std::string reason;
    switch (device.backend) {
        case 0: {  // Direct3D 11
            Dx11State* state = static_cast<Dx11State*>(device.impl);
            ok = ImGui_ImplDX11_Init(state->device, state->context);
            if (!ok) reason = "the Direct3D 11 renderer backend could not start";
            break;
        }
        case 1: {  // Direct3D 12
            Dx12State* state = static_cast<Dx12State*>(device.impl);
            D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
            heapDesc.NumDescriptors = kImguiDx12SrvSlots;
            heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(state->device->CreateDescriptorHeap(&heapDesc,
                                                           IID_PPV_ARGS(&bridge->srvHeap))) ||
                bridge->srvHeap == nullptr) {
                reason = "the Direct3D 12 descriptor heap of Dear ImGui could not be created";
                break;
            }
            bridge->srvSize = state->device->GetDescriptorHandleIncrementSize(
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            ImGui_ImplDX12_InitInfo info{};
            info.Device = state->device;
            info.CommandQueue = state->queue;
            info.NumFramesInFlight = 1;
            info.RTVFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
            info.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
            info.UserData = bridge;
            info.SrvDescriptorHeap = bridge->srvHeap;
            info.SrvDescriptorAllocFn = imguiDx12AllocSrv;
            info.SrvDescriptorFreeFn = imguiDx12FreeSrv;
            ok = ImGui_ImplDX12_Init(&info);
            if (!ok) reason = "the Direct3D 12 renderer backend could not start";
            break;
        }
        case 2: {  // Vulkan
            VkState* state = static_cast<VkState*>(device.impl);
            bridge->getInstanceProc = state->vk.getInstanceProc;
            bridge->instance = state->instance;
            bridge->vulkanModule = state->vk.module;
            if (!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_1, imguiVulkanLoader, bridge)) {
                reason = "the Vulkan entry points Dear ImGui needs are missing";
                break;
            }
            ImGui_ImplVulkan_InitInfo info{};
            info.ApiVersion = VK_API_VERSION_1_1;
            info.Instance = state->instance;
            info.PhysicalDevice = state->physical;
            info.Device = state->device;
            info.QueueFamily = state->queueFamily;
            info.Queue = state->queue;
            info.DescriptorPoolSize = 64;
            info.MinImageCount = 2;
            info.ImageCount = 2;
            info.PipelineInfoMain.RenderPass = state->renderPass;
            info.PipelineInfoMain.Subpass = 0;
            info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
            info.UseDynamicRendering = false;
            ok = ImGui_ImplVulkan_Init(&info);
            if (!ok) reason = "the Vulkan renderer backend could not start";
            break;
        }
        case 3: {  // OpenGL 3.3
            ok = ImGui_ImplOpenGL3_Init("#version 330");
            if (!ok) reason = "the OpenGL renderer backend could not start";
            break;
        }
        default:
            reason = "this backend is not supported by std.imgui";
            break;
    }
    if (!ok) {
        ImGui_ImplWin32_Shutdown();
        if (bridge->srvHeap != nullptr) bridge->srvHeap->Release();
        delete bridge;
        error = reason.empty() ? std::string("imgui: the renderer backend could not start") : reason;
        return false;
    }
    device.imgui = bridge;
    return true;
}

// Shuts the backends of a device down again (the ImGui context itself belongs
// to rt_imgui.cpp and is destroyed there).
void imguiDetach(Device& device) {
    ImguiBridge* bridge = device.imgui;
    if (bridge == nullptr) return;
    switch (bridge->backend) {
        case 0:
            ImGui_ImplDX11_Shutdown();
            break;
        case 1:
            ImGui_ImplDX12_Shutdown();
            break;
        case 2:
            ImGui_ImplVulkan_Shutdown();
            break;
        case 3:
            ImGui_ImplOpenGL3_Shutdown();
            break;
        default:
            break;
    }
    if (bridge->platform) ImGui_ImplWin32_Shutdown();
    if (bridge->srvHeap != nullptr) bridge->srvHeap->Release();
    delete bridge;
    device.imgui = nullptr;
}

// The "new frame" half of every backend: window input and size for the platform
// backend, deferred device objects for the renderer.
bool imguiNewFrame(Device& device) {
    ImguiBridge* bridge = device.imgui;
    if (bridge == nullptr) return false;
    // The draw data of the last frame is gone once Dear ImGui starts a new one.
    bridge->pending = nullptr;
    ImGui_ImplWin32_NewFrame();
    switch (bridge->backend) {
        case 0:
            ImGui_ImplDX11_NewFrame();
            break;
        case 1:
            ImGui_ImplDX12_NewFrame();
            break;
        case 2:
            ImGui_ImplVulkan_NewFrame();
            break;
        case 3:
            ImGui_ImplOpenGL3_NewFrame();
            break;
        default:
            break;
    }
    return true;
}

// Dear ImGui binds a root signature and a descriptor heap of its own on Direct3D
// 12 (two root parameters, 64 descriptors). The state of std.gfx3d has to come
// back right after its draw: the post chain of the same frame writes the root
// parameters 1 and 2, which Dear ImGui's root signature does not have.
void imguiRestore(Device& device, ImguiBridge& bridge) {
    Dx12State* state = static_cast<Dx12State*>(device.impl);
    if (bridge.backend != 1 || state == nullptr || state->list == nullptr) return;
    ID3D12DescriptorHeap* heaps[1] = {state->srvHeap};
    state->list->SetDescriptorHeaps(1, heaps);
    state->list->SetGraphicsRootSignature(state->rootSignature);
    state->list->SetPipelineState(state->defaultPso);
    state->list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

// Draws the ImGui draw data into the target the device is rendering into. It
// must be called inside a frame (`device.begin` .. `device.end`), because that
// is where the Direct3D 12 command list and the Vulkan render pass are open.
bool imguiDrawNow(Device& device, ImguiBridge& bridge, ImDrawData* data) {
    if (bridge.backend == 2) {
        VkState* state = static_cast<VkState*>(device.impl);
        if (state == nullptr || !state->recording || state->command == VK_NULL_HANDLE) return false;
        // The interface is part of the scene pass: a frame that drew no 3D at all
        // has not begun it yet.
        vkEnsureScenePass(device, *state);
    }
    switch (bridge.backend) {
        case 0:
            ImGui_ImplDX11_RenderDrawData(data);
            return true;
        case 1: {
            Dx12State* state = static_cast<Dx12State*>(device.impl);
            if (state == nullptr || !state->recording || state->list == nullptr) return false;
            ImGui_ImplDX12_RenderDrawData(data, state->list);
            imguiRestore(device, bridge);
            return true;
        }
        case 2: {
            VkState* state = static_cast<VkState*>(device.impl);
            if (state == nullptr || !state->recording || state->command == VK_NULL_HANDLE) return false;
            ImGui_ImplVulkan_RenderDrawData(data, state->command);
            return true;
        }
        case 3: {
            GlState* state = static_cast<GlState*>(device.impl);
            if (state == nullptr) return false;
            // The OpenGL backend draws into whatever framebuffer is bound: the
            // colour target of std.gfx3d, which glEnd blits to the window.
            state->api.bindFramebuffer(kGlFramebuffer, state->fbo);
            ImGui_ImplOpenGL3_RenderDrawData(data);
            return true;
        }
        default:
            return false;
    }
}
// Draws the interface into the finished 8-bit image instead: the target the
// window, the read-back and `read_pixel` see. Used after the post chain, so the
// interface is not tone-mapped and no backend has to draw into a target of a
// format the pipeline of Dear ImGui was not built for.
bool imguiDrawFinished(Device& device, ImguiBridge& bridge, ImDrawData* data) {
    switch (bridge.backend) {
        case 0: {
            Dx11State* state = static_cast<Dx11State*>(device.impl);
            if (state == nullptr) return false;
            ID3D11RenderTargetView* target = state->rtv;
            state->context->OMSetRenderTargets(1, &target, state->dsv);
            D3D11_VIEWPORT viewport{};
            viewport.Width = static_cast<FLOAT>(device.width);
            viewport.Height = static_cast<FLOAT>(device.height);
            viewport.MaxDepth = 1.0f;
            state->context->RSSetViewports(1, &viewport);
            ImGui_ImplDX11_RenderDrawData(data);
            return true;
        }
        case 1: {
            Dx12State* state = static_cast<Dx12State*>(device.impl);
            if (state == nullptr || !state->recording || state->list == nullptr) return false;
            dx12Transition(*state, state->color, state->colorState,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
            state->colorState = D3D12_RESOURCE_STATE_RENDER_TARGET;
            state->list->OMSetRenderTargets(1, &state->rtv, FALSE, &state->dsv);
            D3D12_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(device.width);
            viewport.Height = static_cast<float>(device.height);
            viewport.MaxDepth = 1.0f;
            D3D12_RECT scissor{0, 0, device.width, device.height};
            state->list->RSSetViewports(1, &viewport);
            state->list->RSSetScissorRects(1, &scissor);
            ImGui_ImplDX12_RenderDrawData(data, state->list);
            imguiRestore(device, bridge);
            return true;
        }
        case 2: {
            VkState* state = static_cast<VkState*>(device.impl);
            if (state == nullptr || !state->recording || state->command == VK_NULL_HANDLE) return false;
            if (state->imguiPass == VK_NULL_HANDLE || state->imguiFramebuffer == VK_NULL_HANDLE) {
                return false;
            }
            // The composite pass wrote the 8-bit image: the load of the interface
            // pass has to see that write.
            VkImageMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = state->colorImage;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.layerCount = 1;
            barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.dstAccessMask =
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            state->vk.cmdPipelineBarrier(state->command,
                                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                                         nullptr, 0, nullptr, 1, &barrier);
            VkClearValue clears[2]{};
            VkRenderPassBeginInfo pass{};
            pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            pass.renderPass = state->imguiPass;
            pass.framebuffer = state->imguiFramebuffer;
            pass.renderArea.extent.width = static_cast<uint32_t>(device.width);
            pass.renderArea.extent.height = static_cast<uint32_t>(device.height);
            pass.clearValueCount = 2;
            pass.pClearValues = clears;
            state->vk.cmdBeginRenderPass(state->command, &pass, VK_SUBPASS_CONTENTS_INLINE);
            ImGui_ImplVulkan_RenderDrawData(data, state->command);
            state->vk.cmdEndRenderPass(state->command);
            // The image is the finished one again: the read-back and the present
            // read it as a transfer source.
            VkImageMemoryBarrier after{};
            after.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            after.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            after.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            after.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            after.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            after.image = state->colorImage;
            after.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            after.subresourceRange.levelCount = 1;
            after.subresourceRange.layerCount = 1;
            after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            state->vk.cmdPipelineBarrier(state->command,
                                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                         nullptr, 1, &after);
            return true;
        }
        case 3: {
            GlState* state = static_cast<GlState*>(device.impl);
            if (state == nullptr) return false;
            // The chain left its composite in `fbo`; the interface goes on top.
            state->api.bindFramebuffer(kGlFramebuffer, state->fbo);
            ImGui_ImplOpenGL3_RenderDrawData(data);
            return true;
        }
        default:
            return false;
    }
}



bool imguiRender(Device& device) {
    ImguiBridge* bridge = device.imgui;
    if (bridge == nullptr || !device.inFrame) return false;
    ImDrawData* data = ImGui::GetDrawData();
    if (data == nullptr) return false;
    // MKOD 1.0.7: with the post chain on, the scene is still in the HDR target at
    // this point. The interface waits for the finished 8-bit image and is drawn
    // by imguiFlushPending() from `device.end()`.
    if (device.post && device.api != nullptr && device.api->postChain != nullptr) {
        bridge->pending = data;
        return true;
    }
    bridge->pending = nullptr;
    return imguiDrawNow(device, *bridge, data);
}

// Draws the interface of the frame that `imgui.render()` handed over, now that
// the post chain has turned the scene into the 8-bit image. `device.end()` calls
// it before the frame is presented.
void imguiFlushPending(Device& device) {
    ImguiBridge* bridge = device.imgui;
    if (bridge == nullptr || bridge->pending == nullptr) return;
    ImDrawData* data = bridge->pending;
    bridge->pending = nullptr;
    imguiDrawFinished(device, *bridge, data);
}

// The ImTextureID of a std.gfx3d texture on the attached backend, so
// `imgui.image` draws the very same GPU texture the 3D scene samples.
uint64_t imguiTextureId(Device& device, Texture* texture) {
    ImguiBridge* bridge = device.imgui;
    if (bridge == nullptr || texture == nullptr || texture->gpu == nullptr) return 0;
    for (const auto& entry : bridge->textures) {
        if (entry.first == texture) return entry.second;
    }
    uint64_t id = 0;
    switch (bridge->backend) {
        case 0:
            id = reinterpret_cast<uint64_t>(static_cast<Dx11Texture*>(texture->gpu)->view);
            break;
        case 1: {  // a shader resource view in the descriptor heap of Dear ImGui
            Dx12State* state = static_cast<Dx12State*>(device.impl);
            Dx12Texture* gpu = static_cast<Dx12Texture*>(texture->gpu);
            D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
            D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle{};
            if (state == nullptr || !imguiDx12TakeSlot(*bridge, &cpu, &gpuHandle)) break;
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            state->device->CreateShaderResourceView(gpu->texture, &view, cpu);
            id = static_cast<uint64_t>(gpuHandle.ptr);
            break;
        }
        case 2: {
            VkState* state = static_cast<VkState*>(device.impl);
            VkTexture* gpu = static_cast<VkTexture*>(texture->gpu);
            if (state == nullptr) break;
            const VkDescriptorSet set = ImGui_ImplVulkan_AddTexture(
                state->sampler, gpu->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(set));
            break;
        }
        case 3:
            id = static_cast<uint64_t>(static_cast<GlTexture*>(texture->gpu)->id);
            break;
        default:
            break;
    }
    if (id != 0) bridge->textures.emplace_back(texture, id);
    return id;
}

// ---------------------------------------------------------------------------
// Backend selection
// ---------------------------------------------------------------------------

const BackendApi* const kBackends[4] = {&kDx11Api, &kDx12Api, &kVkApi, &kGlApi};

// "auto"/"" -> -1, otherwise the index into kBackendNames (or -1 when the name
// is unknown, which is treated as `auto` as well).
int32_t parseBackendName(const char* name) {
    if (name == nullptr || name[0] == '\0') return -1;
    for (int32_t index = 0; index < 4; ++index) {
        if (_stricmp(name, kBackendNames[index]) == 0) return index;
    }
    if (_stricmp(name, "auto") == 0) return -1;
    if (_stricmp(name, "d3d11") == 0 || _stricmp(name, "direct3d11") == 0) return 0;
    if (_stricmp(name, "d3d12") == 0 || _stricmp(name, "direct3d12") == 0) return 1;
    if (_stricmp(name, "vk") == 0) return 2;
    if (_stricmp(name, "gl") == 0) return 3;
    return -1;
}

bool startBackend(Device& device, int32_t index, std::string& error) {
    device.api = kBackends[index];
    device.impl = nullptr;
    std::string info;
    std::string failure;
    if (device.api->init(device, info, failure)) {
        device.backend = index;
        device.info = info;
        device.fallback = device.requested >= 0 && device.requested != index;
        device.error.clear();
        return true;
    }
    device.api = nullptr;
    device.impl = nullptr;
    if (error.empty()) {
        error = failure.empty() ? std::string("the backend could not start") : failure;
    }
    return false;
}

// Direct3D 11 first, then Direct3D 12, Vulkan and OpenGL. A backend the program
// asked for by name is tried first; when it cannot start the device degrades to
// the next working backend and sets `fallback`, so the program can say so.
bool selectBackend(Device& device, const char* name, std::string& error) {
    device.requested = parseBackendName(name);
    if (device.requested >= 0 && startBackend(device, device.requested, error)) return true;
    for (int32_t index = 0; index < 4; ++index) {
        if (index == device.requested) continue;
        if (startBackend(device, index, error)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Matrix helpers (row-vector convention, matching tools/shader/scene.hlsl)
// ---------------------------------------------------------------------------

void identityMatrix(float out[16]) {
    for (int index = 0; index < 16; ++index) out[index] = (index % 5) == 0 ? 1.0f : 0.0f;
}

void multiplyMatrix(const float left[16], const float right[16], float out[16]) {
    float result[16];
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += left[row * 4 + k] * right[k * 4 + column];
            result[row * 4 + column] = sum;
        }
    }
    std::memcpy(out, result, sizeof(result));
}

float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void cross3(const float a[3], const float b[3], float out[3]) {
    const float x = a[1] * b[2] - a[2] * b[1];
    const float y = a[2] * b[0] - a[0] * b[2];
    const float z = a[0] * b[1] - a[1] * b[0];
    out[0] = x;
    out[1] = y;
    out[2] = z;
}

bool normalize3(float value[3]) {
    const float length = std::sqrt(dot3(value, value));
    if (length < 1e-6f) return false;
    value[0] /= length;
    value[1] /= length;
    value[2] /= length;
    return true;
}

// Right-handed look-at times a 0..1 depth perspective projection, both in the
// row-vector layout the default shader multiplies with.
bool buildCamera(float out[16], const float eye[3], const float target[3], const float up[3],
                 float fovDegrees, float aspect, float nearZ, float farZ) {
    if (fovDegrees <= 0.0f || fovDegrees >= 180.0f) return false;
    if (aspect <= 0.0f || nearZ <= 0.0f || farZ <= nearZ) return false;
    float zaxis[3] = {eye[0] - target[0], eye[1] - target[1], eye[2] - target[2]};
    if (!normalize3(zaxis)) return false;
    float xaxis[3];
    cross3(up, zaxis, xaxis);
    if (!normalize3(xaxis)) return false;
    float yaxis[3];
    cross3(zaxis, xaxis, yaxis);
    float view[16];
    view[0] = xaxis[0];
    view[1] = yaxis[0];
    view[2] = zaxis[0];
    view[3] = 0.0f;
    view[4] = xaxis[1];
    view[5] = yaxis[1];
    view[6] = zaxis[1];
    view[7] = 0.0f;
    view[8] = xaxis[2];
    view[9] = yaxis[2];
    view[10] = zaxis[2];
    view[11] = 0.0f;
    view[12] = -dot3(xaxis, eye);
    view[13] = -dot3(yaxis, eye);
    view[14] = -dot3(zaxis, eye);
    view[15] = 1.0f;
    const float radians = fovDegrees * 3.14159265358979323846f / 180.0f;
    const float focal = 1.0f / std::tan(radians * 0.5f);
    float projection[16];
    identityMatrix(projection);
    projection[0] = focal / aspect;
    projection[5] = focal;
    projection[10] = farZ / (nearZ - farZ);
    projection[11] = -1.0f;
    projection[14] = farZ * nearZ / (nearZ - farZ);
    projection[15] = 0.0f;
    multiplyMatrix(view, projection, out);
    return true;
}

// The light's view-projection (what the shadow pass renders with) and the matrix
// that turns a world position into a shadow texture coordinate and a depth
// (what the scene pass samples with). Both are built from the directional light
// and an orthographic box around `shadowFocus` of half size `shadowRadius`.
//
// The sampling matrix carries the backend's conventions: Direct3D and Vulkan
// have the first row of a target at the top (v = 0.5 - 0.5 y) and a 0..1 depth
// range; OpenGL has the first row at the bottom (v = 0.5 + 0.5 y) and a -1..1
// clip range.
void computeShadowMatrices(Device& device) {
    // `lightDir` is the direction the light travels, so the light itself sits at
    // `-lightDir` (the shader shades with `-normalize(uLightDir)` too).
    float direction[3] = {-device.lightDir[0], -device.lightDir[1], -device.lightDir[2]};
    if (!normalize3(direction)) {
        direction[0] = 0.0f;
        direction[1] = 0.0f;
        direction[2] = -1.0f;
    }
    const float radius = device.shadowRadius > 0.05f ? device.shadowRadius : 0.05f;
    const float distance = radius * 2.0f;
    const float eye[3] = {device.shadowFocus[0] + direction[0] * distance,
                          device.shadowFocus[1] + direction[1] * distance,
                          device.shadowFocus[2] + direction[2] * distance};
    float up[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(direction[1]) > 0.99f) {
        up[0] = 1.0f;
        up[1] = 0.0f;
    }
    const float nearZ = 0.05f;
    const float farZ = distance * 2.0f + radius;
    float zaxis[3] = {eye[0] - device.shadowFocus[0], eye[1] - device.shadowFocus[1],
                      eye[2] - device.shadowFocus[2]};
    normalize3(zaxis);
    float xaxis[3];
    cross3(up, zaxis, xaxis);
    if (!normalize3(xaxis)) return;
    float yaxis[3];
    cross3(zaxis, xaxis, yaxis);
    float view[16];
    view[0] = xaxis[0];
    view[1] = yaxis[0];
    view[2] = zaxis[0];
    view[3] = 0.0f;
    view[4] = xaxis[1];
    view[5] = yaxis[1];
    view[6] = zaxis[1];
    view[7] = 0.0f;
    view[8] = xaxis[2];
    view[9] = yaxis[2];
    view[10] = zaxis[2];
    view[11] = 0.0f;
    view[12] = -dot3(xaxis, eye);
    view[13] = -dot3(yaxis, eye);
    view[14] = -dot3(zaxis, eye);
    view[15] = 1.0f;
    float projection[16];
    identityMatrix(projection);
    projection[0] = 1.0f / radius;
    projection[5] = 1.0f / radius;
    projection[10] = 1.0f / (nearZ - farZ);
    projection[14] = nearZ / (nearZ - farZ);
    projection[15] = 1.0f;
    multiplyMatrix(view, projection, device.lightViewProj);
    // The sampling matrix: the light's view-projection followed by the remap of
    // the clip space into a texture coordinate and a depth - the shader computes
    // `mul(float4(world, 1), uShadowMat)`, so the remap is a matrix multiplied on
    // the right: u = 0.5 x + 0.5 w, v = +-0.5 y + 0.5 w, depth = z (or 0.5 z +
    // 0.5 w on OpenGL, whose clip space runs from -1 to 1).
    float remap[16];
    identityMatrix(remap);
    remap[0] = 0.5f;
    remap[5] = device.backend == 3 ? 0.5f : -0.5f;
    remap[10] = device.backend == 3 ? 0.5f : 1.0f;
    remap[12] = 0.5f;
    remap[13] = 0.5f;
    remap[14] = device.backend == 3 ? 0.5f : 0.0f;
    multiplyMatrix(device.lightViewProj, remap, device.shadowMat);
}

// Pumps the messages of a visible window and reports whether it was closed.
bool pumpWindow(Device& device) {
    if (device.hwnd == nullptr) return false;
    MSG message{};
    while (PeekMessageW(&message, device.hwnd, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            device.closed = true;
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return device.closed;
}

}  // namespace

// ---------------------------------------------------------------------------
// The exported C API behind std/gfx3d.mkod
// ---------------------------------------------------------------------------

extern "C" {

void* mk_g3d_create(int32_t width, int32_t height, const char* backend, const char* title,
                    int32_t visible) {
    if (width <= 0 || height <= 0) {
        mk_rt_set_last_error("gfx3d: the width and height must be positive");
        return nullptr;
    }
    Device* device = new Device();
    device->width = width;
    device->height = height;
    device->visible = visible != 0;
    // Even an invisible device owns a hidden window: the OpenGL backend needs a
    // device context and every backend reports WM_CLOSE through the window.
    device->hwnd = createGfxWindow(device, title != nullptr ? title : "MKOD 3D", width, height,
                                   device->visible);
    if (device->hwnd == nullptr) {
        mk_rt_set_last_error("gfx3d: the window could not be created");
        delete device;
        return nullptr;
    }
    std::string error;
    if (!selectBackend(*device, backend, error)) {
        DestroyWindow(device->hwnd);
        mk_rt_set_last_error(error.c_str());
        delete device;
        return nullptr;
    }
    return device;
}

void mk_g3d_destroy(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    // MKOD 1.0.7: an attached std.imgui context is released before the backend
    // goes away, so closing the device without closing the UI leaks nothing.
    if (device->imgui != nullptr) mk_imgui_device_closing(device);
    if (device->api != nullptr) device->api->shutdown(*device);
    if (device->hwnd != nullptr) DestroyWindow(device->hwnd);
    delete device;
}

int32_t mk_g3d_valid(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr && device->api != nullptr ? 1 : 0;
}

// Index of the backend in use: 0 dx11, 1 dx12, 2 vulkan, 3 opengl, -1 invalid.
int32_t mk_g3d_backend(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || device->api == nullptr) return -1;
    return device->backend;
}

// Index the program asked for, or -1 when it left the choice to the runtime.
int32_t mk_g3d_requested(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || device->api == nullptr) return -1;
    return device->requested;
}

// 1 when the requested backend was unavailable and another one took over.
int32_t mk_g3d_fallback(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    return device->fallback ? 1 : 0;
}

void mk_g3d_backend_name(void* handle, void* out) {
    if (out == nullptr) return;
    const Device* device = static_cast<const Device*>(handle);
    std::string& text = *static_cast<std::string*>(out);
    text = device != nullptr && device->api != nullptr && device->backend >= 0 &&
                   device->backend < 4
               ? kBackendNames[device->backend]
               : "";
}

// Adapter and driver description ("NVIDIA ... | Direct3D 11").
void mk_g3d_info(void* handle, void* out) {
    if (out == nullptr) return;
    const Device* device = static_cast<const Device*>(handle);
    *static_cast<std::string*>(out) = device != nullptr ? device->info : std::string();
}

void mk_g3d_last_error(void* handle, void* out) {
    if (out == nullptr) return;
    const Device* device = static_cast<const Device*>(handle);
    *static_cast<std::string*>(out) = device != nullptr ? device->error : std::string();
}

// The GPUs the runtime can see, in system order (DXGI's adapter list: the
// integrated GPU first on most laptops, the discrete one after it).
int32_t mk_g3d_gpu_count() {
    return static_cast<int32_t>(gpuNames().size());
}

// The name of a GPU, for example "NVIDIA GeForce RTX 3060 Laptop GPU".
void mk_g3d_gpu_name(int32_t index, void* out) {
    if (out == nullptr) return;
    const std::vector<std::string> names = gpuNames();
    *static_cast<std::string*>(out) =
        index >= 0 && static_cast<size_t>(index) < names.size()
            ? names[static_cast<size_t>(index)]
            : std::string();
}

// Chooses the GPU of the devices created afterwards: -1 goes back to the
// automatic choice (the discrete GPU), any other index is one of the names
// above. 1 when the choice was accepted.
int32_t mk_g3d_use_gpu(int32_t index) {
    if (index < 0) {
        g_gpuChoice.clear();
        return 1;
    }
    const std::vector<std::string> names = gpuNames();
    if (static_cast<size_t>(index) >= names.size()) return 0;
    g_gpuChoice = names[static_cast<size_t>(index)];
    return 1;
}

// The index of the GPU the program chose, or -1 when the choice is automatic.
int32_t mk_g3d_gpu_choice() {
    const std::string wanted = gpuChoiceName();
    if (wanted.empty()) return -1;
    const std::vector<std::string> names = gpuNames();
    for (size_t index = 0; index < names.size(); ++index) {
        if (_stricmp(names[index].c_str(), wanted.c_str()) == 0) {
            return static_cast<int32_t>(index);
        }
    }
    // MKOD_GPU may name a part of the adapter ("NVIDIA"), the same way
    // `adapterChosen` matches it.
    for (size_t index = 0; index < names.size(); ++index) {
        if (containsNoCase(names[index], wanted)) return static_cast<int32_t>(index);
    }
    return -1;
}

// 1 when the backend can start on this machine. Tries a 16x16 hidden device, so
// it costs one adapter enumeration.
int32_t mk_g3d_available(const char* backend) {
    Device device;
    device.width = 16;
    device.height = 16;
    device.hwnd = createGfxWindow(nullptr, "MKOD 3D probe", 16, 16, false);
    if (device.hwnd == nullptr) return 0;
    const int32_t wanted = parseBackendName(backend);
    std::string error;
    bool ok = false;
    if (wanted >= 0) {
        ok = startBackend(device, wanted, error);
    } else {
        for (int32_t index = 0; index < 4 && !ok; ++index) {
            ok = startBackend(device, index, error);
        }
    }
    if (ok && device.api != nullptr) device.api->shutdown(device);
    DestroyWindow(device.hwnd);
    if (!ok && std::getenv("MKOD_GFX_PROBE") != nullptr) {
        std::fprintf(stderr, "gfx3d probe %s failed: %s\n", backend != nullptr ? backend : "auto",
                     error.c_str());
    }
    return ok ? 1 : 0;
}

int32_t mk_g3d_width(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr ? device->width : 0;
}

int32_t mk_g3d_height(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr ? device->height : 0;
}

// Pumps the window messages; 1 once the user closed the window.
int32_t mk_g3d_pump(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return 1;
    return pumpWindow(*device) ? 1 : 0;
}

int32_t mk_g3d_closed(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr && device->closed ? 1 : 0;
}

int32_t mk_g3d_resize(void* handle, int32_t width, int32_t height) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || width <= 0 || height <= 0) return 0;
    if (!device->api->resize(*device, width, height)) return 0;
    device->width = width;
    device->height = height;
    if (device->hwnd != nullptr && device->visible) {
        RECT rect{0, 0, width, height};
        AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos(device->hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return 1;
}

int32_t mk_g3d_begin(void* handle, int32_t clear) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || device->inFrame) return 0;
    if (device->visible) pumpWindow(*device);
    if (!device->api->begin(*device, static_cast<uint32_t>(clear))) return 0;
    device->clearColor = static_cast<uint32_t>(clear);
    device->inFrame = true;
    // MKOD 1.0.7: the shadow map is filled before the scene draws with it. The
    // casters are the meshes the last frame drew, seen from the light.
    if (device->shadows) {
        computeShadowMatrices(*device);

        if (device->api->beginShadow != nullptr && !device->casters.empty()) {
            float model[16];
            float viewProj[16];
            std::memcpy(model, device->model, sizeof(model));
            std::memcpy(viewProj, device->viewProj, sizeof(viewProj));
            std::memcpy(device->viewProj, device->lightViewProj, sizeof(viewProj));
            bool ok = device->api->beginShadow(*device);
            for (const Device::Caster& caster : device->casters) {
                if (!ok || caster.mesh == nullptr || caster.mesh->gpu == nullptr) continue;
                std::memcpy(device->model, caster.model, sizeof(model));
                ok = device->api->drawShadow(*device, *caster.mesh);
            }
            if (ok) device->api->endShadow(*device);
            std::memcpy(device->model, model, sizeof(model));
            std::memcpy(device->viewProj, viewProj, sizeof(viewProj));
        }
    }
    return 1;
}

int32_t mk_g3d_end(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || !device->inFrame) return 0;
    device->inFrame = false;
    // The HDR chain: the scene target becomes the final image in `color`.
    if (device->post && device->api->postChain != nullptr) device->api->postChain(*device);
    // MKOD 1.0.7: the interface of the frame goes on top of that final image.
    imguiFlushPending(*device);
    // What was drawn this frame becomes the shadow casters of the next one.
    device->casters.swap(device->nextCasters);
    device->nextCasters.clear();
    if (!device->api->end(*device)) return 0;
    if (device->visible) pumpWindow(*device);
    // MKOD 1.0.7: the frame is over, so the "went down" edges of the keyboard
    // and the mouse belong to the frame that just ended.
    for (int i = 0; i < 256; ++i) device->keyPressed[i] = false;
    for (int i = 0; i < 3; ++i) device->mousePressed[i] = false;
    return 1;
}

// --- MKOD 1.0.7: the keyboard and the mouse of the window --------------------

// True while `vk` (a Windows virtual-key code, for example 87 = 'W') is held.
int32_t mk_g3d_key_down(void* handle, int32_t vk) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || vk < 0 || vk > 255) return 0;
    return device->keyDown[vk] ? 1 : 0;
}

// True during the frame after `vk` went down.
int32_t mk_g3d_key_pressed(void* handle, int32_t vk) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || vk < 0 || vk > 255) return 0;
    return device->keyPressed[vk] ? 1 : 0;
}

// The mouse position in window pixels (the origin is the top-left corner).
int32_t mk_g3d_mouse_x(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr ? device->mouseX : 0;
}

int32_t mk_g3d_mouse_y(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr ? device->mouseY : 0;
}

// Mouse button 0 = left, 1 = right, 2 = middle.
int32_t mk_g3d_mouse_down(void* handle, int32_t button) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || button < 0 || button > 2) return 0;
    return device->mouseDown[button] ? 1 : 0;
}

int32_t mk_g3d_mouse_pressed(void* handle, int32_t button) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || button < 0 || button > 2) return 0;
    return device->mousePressed[button] ? 1 : 0;
}

// Reads one pixel of the colour target back: 0xAARRGGBB as a positive i64, or
// -1 when the coordinates are outside the target (so pure white, 0xFFFFFFFF,
// is still distinguishable from a failure).
int64_t mk_g3d_read_pixel(void* handle, int32_t x, int32_t y) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || device->inFrame) return -1;
    uint32_t color = 0;
    if (!device->api->readPixel(*device, x, y, color)) return -1;
    return static_cast<int64_t>(color);
}

// --- the bridge std.imgui uses (see gfx3d_imgui.hpp) ------------------------

int32_t mk_g3d_imgui_attach(void* handle, void* error) {
    Device* device = static_cast<Device*>(handle);
    std::string message;
    if (device == nullptr || device->api == nullptr) {
        message = "imgui: the device is not valid";
    } else if (imguiAttach(*device, message)) {
        return 1;
    }
    if (error != nullptr) *static_cast<std::string*>(error) = message;
    return 0;
}

void mk_g3d_imgui_detach(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device != nullptr) imguiDetach(*device);
}

int32_t mk_g3d_imgui_new_frame(void* handle) {
    Device* device = static_cast<Device*>(handle);
    return device != nullptr && imguiNewFrame(*device) ? 1 : 0;
}

int32_t mk_g3d_imgui_render(void* handle) {
    Device* device = static_cast<Device*>(handle);
    return device != nullptr && imguiRender(*device) ? 1 : 0;
}

void mk_g3d_imgui_window_size(void* handle, int32_t* width, int32_t* height) {
    Device* device = static_cast<Device*>(handle);
    int32_t w = 0;
    int32_t h = 0;
    if (device != nullptr) {
        if (device->hwnd != nullptr) {
            RECT rect{};
            if (GetClientRect(device->hwnd, &rect) && rect.right > 0 && rect.bottom > 0) {
                w = rect.right;
                h = rect.bottom;
            }
        }
        if (w <= 0 || h <= 0) {
            w = device->width;
            h = device->height;
        }
    }
    if (width != nullptr) *width = w;
    if (height != nullptr) *height = h;
}

int32_t mk_g3d_imgui_visible(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr && device->visible ? 1 : 0;
}

float mk_g3d_imgui_dpi_scale(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr || device->hwnd == nullptr) return 1.0f;
    const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(device->hwnd);
    return scale > 0.0f ? scale : 1.0f;
}

uint64_t mk_g3d_imgui_texture_id(void* handle, void* texture) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return 0;
    return imguiTextureId(*device, static_cast<Texture*>(texture));
}

// --- transforms, camera and lighting ---------------------------------------

// Packs a 0xAARRGGBB colour from its components (kept in the runtime so the
// MKOD side never has to shift into the sign bit).
int32_t mk_g3d_argb(int32_t red, int32_t green, int32_t blue, int32_t alpha) {
    return static_cast<int32_t>(packArgb(static_cast<uint8_t>(red & 0xFF),
                                         static_cast<uint8_t>(green & 0xFF),
                                         static_cast<uint8_t>(blue & 0xFF),
                                         static_cast<uint8_t>(alpha & 0xFF)));
}


void mk_g3d_model_identity(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device != nullptr) identityMatrix(device->model);
}

// Replaces one row (0..3) of the model matrix, four values per row.
void mk_g3d_model_row(void* handle, int32_t row, double a, double b, double c, double d) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || row < 0 || row > 3) return;
    device->model[row * 4 + 0] = static_cast<float>(a);
    device->model[row * 4 + 1] = static_cast<float>(b);
    device->model[row * 4 + 2] = static_cast<float>(c);
    device->model[row * 4 + 3] = static_cast<float>(d);
}

// Multiplies the model matrix by a translation.
void mk_g3d_model_translate(void* handle, double x, double y, double z) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    float translation[16];
    identityMatrix(translation);
    translation[12] = static_cast<float>(x);
    translation[13] = static_cast<float>(y);
    translation[14] = static_cast<float>(z);
    multiplyMatrix(device->model, translation, device->model);
}

void mk_g3d_model_scale(void* handle, double x, double y, double z) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    float scale[16];
    identityMatrix(scale);
    scale[0] = static_cast<float>(x);
    scale[5] = static_cast<float>(y);
    scale[10] = static_cast<float>(z);
    multiplyMatrix(device->model, scale, device->model);
}

// Multiplies the model matrix by a rotation of `degrees` around `axis`.
void mk_g3d_model_rotate(void* handle, double axis_x, double axis_y, double axis_z,
                         double degrees) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    float axis[3] = {static_cast<float>(axis_x), static_cast<float>(axis_y),
                     static_cast<float>(axis_z)};
    if (!normalize3(axis)) return;
    const float radians = static_cast<float>(degrees) * 3.14159265358979323846f / 180.0f;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    const float t = 1.0f - c;
    float rotation[16];
    identityMatrix(rotation);
    rotation[0] = t * axis[0] * axis[0] + c;
    rotation[1] = t * axis[0] * axis[1] + s * axis[2];
    rotation[2] = t * axis[0] * axis[2] - s * axis[1];
    rotation[4] = t * axis[0] * axis[1] - s * axis[2];
    rotation[5] = t * axis[1] * axis[1] + c;
    rotation[6] = t * axis[1] * axis[2] + s * axis[0];
    rotation[8] = t * axis[0] * axis[2] + s * axis[1];
    rotation[9] = t * axis[1] * axis[2] - s * axis[0];
    rotation[10] = t * axis[2] * axis[2] + c;
    multiplyMatrix(device->model, rotation, device->model);
}

// Sets view * projection from a camera; `aspect` <= 0 uses the target's shape.
int32_t mk_g3d_camera(void* handle, double eye_x, double eye_y, double eye_z, double at_x,
                      double at_y, double at_z, double fov_degrees, double aspect,
                      double near_z, double far_z) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return 0;
    const float eye[3] = {static_cast<float>(eye_x), static_cast<float>(eye_y),
                          static_cast<float>(eye_z)};
    const float at[3] = {static_cast<float>(at_x), static_cast<float>(at_y),
                         static_cast<float>(at_z)};
    const float up[3] = {0.0f, 1.0f, 0.0f};
    float ratio = static_cast<float>(aspect);
    if (ratio <= 0.0f) {
        ratio = device->height > 0
                    ? static_cast<float>(device->width) / static_cast<float>(device->height)
                    : 1.0f;
    }
    float viewProj[16];
    if (!buildCamera(viewProj, eye, at, up, static_cast<float>(fov_degrees), ratio,
                     static_cast<float>(near_z), static_cast<float>(far_z))) {
        return 0;
    }
    std::memcpy(device->viewProj, viewProj, sizeof(viewProj));
    // MKOD 1.0.7: the PBR path needs the eye position for the view vector.
    device->cameraPos[0] = eye[0];
    device->cameraPos[1] = eye[1];
    device->cameraPos[2] = eye[2];
    device->cameraPos[3] = 1.0f;
    // The skybox turns a pixel into a ray with the basis of this camera - the
    // same axes `buildCamera` builds the view matrix from - plus the half
    // tangents of the field of view.
    float back[3] = {eye[0] - at[0], eye[1] - at[1], eye[2] - at[2]};
    if (normalize3(back)) {
        float upAxis[3] = {0.0f, 1.0f, 0.0f};
        float right[3];
        cross3(upAxis, back, right);
        if (normalize3(right)) {
            float up[3];
            cross3(back, right, up);
            for (int i = 0; i < 3; ++i) {
                device->camFwd[i] = -back[i];
                device->camRight[i] = right[i];
                device->camUp[i] = up[i];
            }
            const float radians = static_cast<float>(fov_degrees) * 3.14159265358979323846f /
                                  180.0f;
            const float tanY = std::tan(radians * 0.5f);
            device->camTanY = tanY;
            device->camTanX = tanY * ratio;
        }
    }
    return 1;
}

// Direction to the light (need not be normalised), ambient and colour/intensity.
void mk_g3d_light(void* handle, double dir_x, double dir_y, double dir_z, double ambient,
                  double red, double green, double blue, double intensity) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    device->lightDir[0] = static_cast<float>(dir_x);
    device->lightDir[1] = static_cast<float>(dir_y);
    device->lightDir[2] = static_cast<float>(dir_z);
    device->lightDir[3] = static_cast<float>(ambient);
    device->lightColor[0] = static_cast<float>(red);
    device->lightColor[1] = static_cast<float>(green);
    device->lightColor[2] = static_cast<float>(blue);
    device->lightColor[3] = static_cast<float>(intensity);
}

// Surface colour; a bound texture multiplies it (see `mk_g3d_draw_mesh`).
void mk_g3d_tint(void* handle, double red, double green, double blue) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    device->tint[0] = static_cast<float>(red);
    device->tint[1] = static_cast<float>(green);
    device->tint[2] = static_cast<float>(blue);
}

// --- MKOD 1.0.7: PBR shading and point lights --------------------------------

// Turns the physically based shading path of the default shader on (1) or off
// (0, the classic lambert path). The path uses the material, the emissive
// colour, the directional light, the ambient term and the point lights.
int32_t mk_g3d_pbr(void* handle, int32_t on) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return 0;
    device->material[2] = on != 0 ? 1.0f : 0.0f;
    return 1;
}

// The metallic-roughness material of the PBR path: metallic 0 = dielectric,
// 1 = metal; roughness 0 = mirror, 1 = completely rough.
int32_t mk_g3d_material(void* handle, double metallic, double roughness) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return 0;
    device->material[0] = static_cast<float>(metallic);
    device->material[1] = static_cast<float>(roughness);
    return 1;
}

// The emissive colour of the following draws (added after lighting).
void mk_g3d_emissive(void* handle, double red, double green, double blue) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    device->emissive[0] = static_cast<float>(red);
    device->emissive[1] = static_cast<float>(green);
    device->emissive[2] = static_cast<float>(blue);
}

// Sets point light `index` (0..7): position, radius of influence, colour and
// intensity. Point lights are counted from 0 up, so lighting index 0 and 1
// makes two of them.
int32_t mk_g3d_point_light(void* handle, int32_t index, double x, double y, double z,
                           double radius, double red, double green, double blue,
                           double intensity) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || index < 0 || index > 7) return 0;
    device->pointPos[index][0] = static_cast<float>(x);
    device->pointPos[index][1] = static_cast<float>(y);
    device->pointPos[index][2] = static_cast<float>(z);
    device->pointPos[index][3] = static_cast<float>(radius);
    device->pointColor[index][0] = static_cast<float>(red);
    device->pointColor[index][1] = static_cast<float>(green);
    device->pointColor[index][2] = static_cast<float>(blue);
    device->pointColor[index][3] = static_cast<float>(intensity);
    if (index + 1 > device->pointCount) device->pointCount = index + 1;
    return 1;
}

// Turns every point light off.
void mk_g3d_clear_lights(void* handle) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr) return;
    device->pointCount = 0;
    for (int i = 0; i < 8; ++i) {
        for (int k = 0; k < 4; ++k) {
            device->pointPos[i][k] = 0.0f;
            device->pointColor[i][k] = 0.0f;
        }
    }
}

int32_t mk_g3d_point_light_count(void* handle) {
    const Device* device = static_cast<const Device*>(handle);
    return device != nullptr ? device->pointCount : 0;
}

// --- MKOD 1.0.7: frustum culling and instancing ------------------------------

int32_t mk_g3d_draw_mesh(void* handle, void* mesh_handle, void* texture_handle);

// True when the axis-aligned box (min .. max) is at least partly inside the view
// volume of the current camera - the frustum culling test a game runs before
// it draws a mesh. The six planes come from the device's view * projection.
int32_t mk_g3d_visible_box(void* handle, double min_x, double min_y, double min_z, double max_x,
                           double max_y, double max_z) {
    const Device* device = static_cast<const Device*>(handle);
    if (device == nullptr) return 0;
    const float* m = device->viewProj;
    const float xs[2] = {static_cast<float>(min_x), static_cast<float>(max_x)};
    const float ys[2] = {static_cast<float>(min_y), static_cast<float>(max_y)};
    const float zs[2] = {static_cast<float>(min_z), static_cast<float>(max_z)};
    // clip = p * M with row vectors: x' = p . column0, and so on.
    const float planes[6][4] = {
        {m[3] - m[0], m[7] - m[4], m[11] - m[8], m[15] - m[12]},   // x <= w
        {m[3] + m[0], m[7] + m[4], m[11] + m[8], m[15] + m[12]},   // x >= -w
        {m[3] - m[1], m[7] - m[5], m[11] - m[9], m[15] - m[13]},   // y <= w
        {m[3] + m[1], m[7] + m[5], m[11] + m[9], m[15] + m[13]},   // y >= -w
        {m[3] - m[2], m[7] - m[6], m[11] - m[10], m[15] - m[14]},  // z <= w (far)
        {m[2], m[6], m[10], m[14]},                                // z >= 0 (near)
    };
    for (int p = 0; p < 6; ++p) {
        bool anyInside = false;
        for (int k = 0; k < 8 && !anyInside; ++k) {
            const float x = xs[k & 1];
            const float y = ys[(k >> 1) & 1];
            const float z = zs[(k >> 2) & 1];
            const float d = planes[p][0] * x + planes[p][1] * y + planes[p][2] * z + planes[p][3];
            if (d >= 0.0f) anyInside = true;
        }
        if (!anyInside) return 0;
    }
    return 1;
}

// Draws one mesh `count` times: `matrices` holds `count` model matrices of 16
// floats each (row-major, the convention of std.gfx3d) and the device's own
// model matrix is restored afterwards. Returns the number of draws issued.
int32_t mk_g3d_draw_instanced(void* handle, void* mesh_handle, void* texture_handle,
                              const float* matrices, int32_t count) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || matrices == nullptr || count <= 0) return 0;
    float saved[16];
    for (int k = 0; k < 16; ++k) saved[k] = device->model[k];
    int32_t drawn = 0;
    for (int32_t i = 0; i < count; ++i) {
        const float* matrix = matrices + static_cast<size_t>(i) * 16;
        bool usable = true;
        for (int k = 0; k < 16; ++k) {
            if (!(matrix[k] > -1.0e30f && matrix[k] < 1.0e30f)) usable = false;
        }
        if (!usable) continue;
        for (int k = 0; k < 16; ++k) device->model[k] = matrix[k];
        if (mk_g3d_draw_mesh(handle, mesh_handle, texture_handle) == 1) drawn += 1;
    }
    for (int k = 0; k < 16; ++k) device->model[k] = saved[k];
    return drawn;
}

// --- meshes ----------------------------------------------------------------

namespace {

// Appends one quad (two triangles) with a shared normal and 0..1 texture
// coordinates. Corners are given in order around the face.
void appendQuad(Mesh& mesh, float x0, float y0, float z0, float x1, float y1, float z1,
                float x2, float y2, float z2, float x3, float y3, float z3, float nx, float ny,
                float nz) {
    const float positions[4][3] = {{x0, y0, z0}, {x1, y1, z1}, {x2, y2, z2}, {x3, y3, z3}};
    const float uvs[4][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    for (int corner = 0; corner < 4; ++corner) {
        Vertex vertex{};
        vertex.position[0] = positions[corner][0];
        vertex.position[1] = positions[corner][1];
        vertex.position[2] = positions[corner][2];
        vertex.normal[0] = nx;
        vertex.normal[1] = ny;
        vertex.normal[2] = nz;
        vertex.uv[0] = uvs[corner][0];
        vertex.uv[1] = uvs[corner][1];
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.push_back(base + 0);
    mesh.indices.push_back(base + 1);
    mesh.indices.push_back(base + 2);
    mesh.indices.push_back(base + 0);
    mesh.indices.push_back(base + 2);
    mesh.indices.push_back(base + 3);
}

// A cube centred on the origin: 24 vertices (4 per face, so every face keeps
// its own normal and texture square) and 36 indices.
void buildCube(Mesh& mesh, float half) {
    appendQuad(mesh, half, -half, -half, half, -half, half, half, half, half, half, half, -half, 1,
               0, 0);
    appendQuad(mesh, -half, -half, half, -half, -half, -half, -half, half, -half, -half, half, half,
               -1, 0, 0);
    appendQuad(mesh, -half, half, -half, half, half, -half, half, half, half, -half, half, half, 0,
               1, 0);
    appendQuad(mesh, -half, -half, half, half, -half, half, half, -half, -half, -half, -half, -half,
               0, -1, 0);
    appendQuad(mesh, -half, -half, half, half, -half, half, half, half, half, -half, half, half, 0,
               0, 1);
    appendQuad(mesh, half, -half, -half, -half, -half, -half, -half, half, -half, half, half, -half,
               0, 0, -1);
}

// A flat square in the XZ plane facing +Y.
void buildPlane(Mesh& mesh, float half) {
    appendQuad(mesh, -half, 0.0f, half, half, 0.0f, half, half, 0.0f, -half, -half, 0.0f, -half, 0,
               1, 0);
}

void releaseMesh(Device& device, Mesh* mesh) {
    if (mesh == nullptr) return;
    if (mesh->gpu != nullptr && device.api != nullptr) device.api->destroyMesh(device, *mesh);
    delete mesh;
}

}  // namespace

void* mk_g3d_mesh_new(void* handle) {
    (void)handle;
    return new Mesh();
}

void mk_g3d_mesh_vertex(void* mesh_handle, double x, double y, double z, double nx, double ny,
                        double nz, double u, double v) {
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr) return;
    Vertex vertex{};
    vertex.position[0] = static_cast<float>(x);
    vertex.position[1] = static_cast<float>(y);
    vertex.position[2] = static_cast<float>(z);
    vertex.normal[0] = static_cast<float>(nx);
    vertex.normal[1] = static_cast<float>(ny);
    vertex.normal[2] = static_cast<float>(nz);
    vertex.uv[0] = static_cast<float>(u);
    vertex.uv[1] = static_cast<float>(v);
    mesh->vertices.push_back(vertex);
}

void mk_g3d_mesh_triangle(void* mesh_handle, int32_t a, int32_t b, int32_t c) {
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr) return;
    mesh->indices.push_back(static_cast<uint32_t>(a));
    mesh->indices.push_back(static_cast<uint32_t>(b));
    mesh->indices.push_back(static_cast<uint32_t>(c));
}

void mk_g3d_mesh_quad(void* mesh_handle, int32_t a, int32_t b, int32_t c, int32_t d) {
    mk_g3d_mesh_triangle(mesh_handle, a, b, c);
    mk_g3d_mesh_triangle(mesh_handle, a, c, d);
}

// MKOD 1.0.7: appends a whole primitive at once - `vertexCount` vertices
// (positions xyz, normals xyz, uv) and `indexCount` indices. This is the fast
// path std.assets uses to turn a glTF primitive into a mesh; the per-vertex
// calls above do the same one vertex at a time.
int32_t mk_g3d_mesh_add_arrays(void* mesh_handle, const float* positions, const float* normals,
                               const float* uvs, int32_t vertex_count, const uint32_t* indices,
                               int32_t index_count) {
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr || positions == nullptr || vertex_count <= 0 || index_count < 0) return 0;
    const uint32_t base = static_cast<uint32_t>(mesh->vertices.size());
    for (int32_t i = 0; i < vertex_count; ++i) {
        Vertex vertex{};
        vertex.position[0] = positions[i * 3 + 0];
        vertex.position[1] = positions[i * 3 + 1];
        vertex.position[2] = positions[i * 3 + 2];
        if (normals != nullptr) {
            vertex.normal[0] = normals[i * 3 + 0];
            vertex.normal[1] = normals[i * 3 + 1];
            vertex.normal[2] = normals[i * 3 + 2];
        } else {
            vertex.normal[1] = 1.0f;
        }
        if (uvs != nullptr) {
            vertex.uv[0] = uvs[i * 2 + 0];
            vertex.uv[1] = uvs[i * 2 + 1];
        }
        mesh->vertices.push_back(vertex);
    }
    if (indices != nullptr && index_count > 0) {
        for (int32_t i = 0; i + 2 < index_count; i += 3) {
            mesh->indices.push_back(base + indices[i]);
            mesh->indices.push_back(base + indices[i + 1]);
            mesh->indices.push_back(base + indices[i + 2]);
        }
    } else {
        for (int32_t i = 0; i + 2 < vertex_count; i += 3) {
            mesh->indices.push_back(base + static_cast<uint32_t>(i));
            mesh->indices.push_back(base + static_cast<uint32_t>(i + 1));
            mesh->indices.push_back(base + static_cast<uint32_t>(i + 2));
        }
    }
    return 1;
}

int32_t mk_g3d_mesh_vertex_count(void* mesh_handle) {
    const Mesh* mesh = static_cast<const Mesh*>(mesh_handle);
    return mesh != nullptr ? static_cast<int32_t>(mesh->vertices.size()) : 0;
}

int32_t mk_g3d_mesh_triangle_count(void* mesh_handle) {
    const Mesh* mesh = static_cast<const Mesh*>(mesh_handle);
    return mesh != nullptr ? static_cast<int32_t>(mesh->indices.size() / 3) : 0;
}

// Uploads the vertices and indices; 1 on success.
int32_t mk_g3d_mesh_upload(void* handle, void* mesh_handle) {
    Device* device = static_cast<Device*>(handle);
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (device == nullptr || device->api == nullptr || mesh == nullptr) return 0;
    if ((mesh->vertices.empty() && mesh->skin.empty()) || mesh->indices.empty()) return 0;
    if (mesh->gpu != nullptr) {
        device->api->destroyMesh(*device, *mesh);
        mesh->gpu = nullptr;
    }
    mesh->gpu = device->api->createMesh(*device, *mesh);
    return mesh->gpu != nullptr ? 1 : 0;
}

// MKOD 1.0.7: one skinned vertex - position, normal, texture coordinate, four
// bone indices and four weights. The weights should add up to one.
void mk_g3d_mesh_skin_vertex(void* mesh_handle, double x, double y, double z, double nx,
                             double ny, double nz, double u, double v, int32_t bone0,
                             int32_t bone1, int32_t bone2, int32_t bone3, double w0, double w1,
                             double w2, double w3) {
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr) return;
    SkinVertex vertex{};
    vertex.position[0] = static_cast<float>(x);
    vertex.position[1] = static_cast<float>(y);
    vertex.position[2] = static_cast<float>(z);
    vertex.normal[0] = static_cast<float>(nx);
    vertex.normal[1] = static_cast<float>(ny);
    vertex.normal[2] = static_cast<float>(nz);
    vertex.uv[0] = static_cast<float>(u);
    vertex.uv[1] = static_cast<float>(v);
    vertex.bones[0] = static_cast<uint32_t>(bone0 < 0 ? 0 : bone0);
    vertex.bones[1] = static_cast<uint32_t>(bone1 < 0 ? 0 : bone1);
    vertex.bones[2] = static_cast<uint32_t>(bone2 < 0 ? 0 : bone2);
    vertex.bones[3] = static_cast<uint32_t>(bone3 < 0 ? 0 : bone3);
    vertex.weights[0] = static_cast<float>(w0);
    vertex.weights[1] = static_cast<float>(w1);
    vertex.weights[2] = static_cast<float>(w2);
    vertex.weights[3] = static_cast<float>(w3);
    mesh->skin.push_back(vertex);
}

// The fast path for a skinned primitive: positions, normals and uvs as the
// unskinned one, plus four bone indices and four weights per vertex (as the
// arrays of a glTF primitive carry them).
int32_t mk_g3d_mesh_add_skin_arrays(void* mesh_handle, const float* positions,
                                    const float* normals, const float* uvs,
                                    const float* bones, const float* weights,
                                    int32_t vertex_count, const uint32_t* indices,
                                    int32_t index_count) {
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr || positions == nullptr || bones == nullptr || weights == nullptr ||
        vertex_count <= 0 || index_count < 0) {
        return 0;
    }
    const uint32_t base = static_cast<uint32_t>(mesh->skin.size());
    for (int32_t i = 0; i < vertex_count; ++i) {
        SkinVertex vertex{};
        vertex.position[0] = positions[i * 3 + 0];
        vertex.position[1] = positions[i * 3 + 1];
        vertex.position[2] = positions[i * 3 + 2];
        if (normals != nullptr) {
            vertex.normal[0] = normals[i * 3 + 0];
            vertex.normal[1] = normals[i * 3 + 1];
            vertex.normal[2] = normals[i * 3 + 2];
        } else {
            vertex.normal[1] = 1.0f;
        }
        if (uvs != nullptr) {
            vertex.uv[0] = uvs[i * 2 + 0];
            vertex.uv[1] = uvs[i * 2 + 1];
        }
        for (int slot = 0; slot < 4; ++slot) {
            const float bone = bones[i * 4 + slot];
            vertex.bones[slot] = static_cast<uint32_t>(bone < 0.0f ? 0.0f : bone);
            vertex.weights[slot] = weights[i * 4 + slot];
        }
        mesh->skin.push_back(vertex);
    }
    if (indices != nullptr && index_count > 0) {
        for (int32_t i = 0; i + 2 < index_count; i += 3) {
            mesh->indices.push_back(base + indices[i]);
            mesh->indices.push_back(base + indices[i + 1]);
            mesh->indices.push_back(base + indices[i + 2]);
        }
    } else {
        for (int32_t i = 0; i + 2 < vertex_count; i += 3) {
            mesh->indices.push_back(base + static_cast<uint32_t>(i));
            mesh->indices.push_back(base + static_cast<uint32_t>(i + 1));
            mesh->indices.push_back(base + static_cast<uint32_t>(i + 2));
        }
    }
    return 1;
}

// True when the mesh carries bone indices and weights.
int32_t mk_g3d_mesh_is_skinned(void* mesh_handle) {
    const Mesh* mesh = static_cast<const Mesh*>(mesh_handle);
    return mesh != nullptr && mesh->skinned() ? 1 : 0;
}

// A cube of the given edge length, already uploaded.
void* mk_g3d_mesh_cube(void* handle, double size) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || size <= 0.0) return nullptr;
    Mesh* mesh = new Mesh();
    buildCube(*mesh, static_cast<float>(size) * 0.5f);
    mesh->gpu = device->api->createMesh(*device, *mesh);
    if (mesh->gpu == nullptr) {
        delete mesh;
        return nullptr;
    }
    return mesh;
}

// A flat square of the given edge length in the XZ plane, facing +Y.
void* mk_g3d_mesh_plane(void* handle, double size) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || size <= 0.0) return nullptr;
    Mesh* mesh = new Mesh();
    buildPlane(*mesh, static_cast<float>(size) * 0.5f);
    mesh->gpu = device->api->createMesh(*device, *mesh);
    if (mesh->gpu == nullptr) {
        delete mesh;
        return nullptr;
    }
    return mesh;
}

// Loads a Wavefront OBJ file (v/vn/vt/f) and uploads it.
void* mk_g3d_mesh_load_obj(void* handle, const char* path) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || path == nullptr) return nullptr;
    std::vector<uint8_t> bytes;
    if (!readFileBytes(path, bytes)) {
        setError(*device, std::string("cannot read the OBJ file: ") + path);
        return nullptr;
    }
    std::string text(bytes.begin(), bytes.end());
    Mesh* mesh = new Mesh();
    std::string error;
    if (!parseObj(text.c_str(), *mesh, error)) {
        setError(*device, error);
        delete mesh;
        return nullptr;
    }
    mesh->gpu = device->api->createMesh(*device, *mesh);
    if (mesh->gpu == nullptr) {
        delete mesh;
        return nullptr;
    }
    return mesh;
}

void mk_g3d_mesh_free(void* handle, void* mesh_handle) {
    Device* device = static_cast<Device*>(handle);
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (mesh == nullptr) return;
    if (device == nullptr) {
        delete mesh;
        return;
    }
    releaseMesh(*device, mesh);
}

// --- textures --------------------------------------------------------------

namespace {

bool uploadTexture(Device& device, Texture& texture) {
    if (device.api == nullptr) return false;
    texture.gpu = device.api->createTexture(device, texture);
    return texture.gpu != nullptr;
}

void releaseTexture(Device& device, Texture* texture) {
    if (texture == nullptr) return;
    if (texture->gpu != nullptr && device.api != nullptr) {
        device.api->destroyTexture(device, *texture);
    }
    delete texture;
}

// Fills an RGBA8 buffer from a 0xAARRGGBB colour.
void fillTexture(Texture& texture, int32_t color) {
    const uint8_t red = static_cast<uint8_t>((color >> 16) & 0xFF);
    const uint8_t green = static_cast<uint8_t>((color >> 8) & 0xFF);
    const uint8_t blue = static_cast<uint8_t>(color & 0xFF);
    const uint8_t alpha = static_cast<uint8_t>((color >> 24) & 0xFF);
    const size_t pixels = static_cast<size_t>(texture.width) * static_cast<size_t>(texture.height);
    texture.rgba.resize(pixels * 4);
    for (size_t index = 0; index < pixels; ++index) {
        texture.rgba[index * 4 + 0] = red;
        texture.rgba[index * 4 + 1] = green;
        texture.rgba[index * 4 + 2] = blue;
        texture.rgba[index * 4 + 3] = alpha;
    }
}

}  // namespace

// A solid-colour texture.
void* mk_g3d_texture_solid(void* handle, int32_t width, int32_t height, int32_t color) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || width <= 0 || height <= 0) return nullptr;
    Texture* texture = new Texture();
    texture->width = width;
    texture->height = height;
    fillTexture(*texture, color);
    if (!uploadTexture(*device, *texture)) {
        delete texture;
        return nullptr;
    }
    return texture;
}

// A square chequerboard of two colours - handy for checking that a texture is
// sampled and that the coordinates are the right way up.
// MKOD 1.0.7: a texture from an RGBA8 buffer (width * height * 4 bytes) - the
// path std.assets uses for a PNG/JPEG decoded by stb_image, or for the pixels
// of an embedded glTF image. The bytes are copied, so the caller frees its
// buffer whenever it likes.
void* mk_g3d_texture_from_rgba(void* handle, int32_t width, int32_t height,
                               const void* rgba_in) {
    const uint8_t* rgba = static_cast<const uint8_t*>(rgba_in);
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || width <= 0 || height <= 0 ||
        rgba == nullptr) {
        return nullptr;
    }
    Texture* texture = new Texture();
    texture->width = width;
    texture->height = height;
    texture->rgba.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
    if (!uploadTexture(*device, *texture)) {
        delete texture;
        return nullptr;
    }
    return texture;
}

// A square chequerboard of two colours - handy for checking that a texture is
// sampled and that the coordinates are the right way up.
void* mk_g3d_texture_checker(void* handle, int32_t size, int32_t color_a, int32_t color_b) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || size <= 0) return nullptr;
    Texture* texture = new Texture();
    texture->width = size;
    texture->height = size;
    texture->rgba.resize(static_cast<size_t>(size) * static_cast<size_t>(size) * 4);
    const int32_t cell = size >= 8 ? size / 8 : 1;
    for (int32_t y = 0; y < size; ++y) {
        for (int32_t x = 0; x < size; ++x) {
            const bool even = ((x / cell) + (y / cell)) % 2 == 0;
            const int32_t color = even ? color_a : color_b;
            const size_t offset =
                (static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4;
            texture->rgba[offset + 0] = static_cast<uint8_t>((color >> 16) & 0xFF);
            texture->rgba[offset + 1] = static_cast<uint8_t>((color >> 8) & 0xFF);
            texture->rgba[offset + 2] = static_cast<uint8_t>(color & 0xFF);
            texture->rgba[offset + 3] = static_cast<uint8_t>((color >> 24) & 0xFF);
        }
    }
    if (!uploadTexture(*device, *texture)) {
        delete texture;
        return nullptr;
    }
    return texture;
}

// MKOD 1.0.7: a cubemap from six face textures - +X, -X, +Y, -Y, +Z, -Z - laid
// out in one 3x2 atlas (the first three faces on the top row). The skybox
// shader picks the face from the ray it casts through the pixel, so all four
// backends sample the same ordinary 2D texture. A face whose size differs from
// `face_size` is resampled with nearest neighbours.
void* mk_g3d_texture_cubemap(void* handle, void* face0, void* face1, void* face2, void* face3,
                             void* face4, void* face5, int32_t face_size) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || face_size <= 0 || face_size > 2048) {
        return nullptr;
    }
    Texture* faces[6] = {static_cast<Texture*>(face0), static_cast<Texture*>(face1),
                         static_cast<Texture*>(face2), static_cast<Texture*>(face3),
                         static_cast<Texture*>(face4), static_cast<Texture*>(face5)};
    Texture* atlas = new Texture();
    atlas->width = face_size * 3;
    atlas->height = face_size * 2;
    atlas->rgba.assign(static_cast<size_t>(atlas->width) * static_cast<size_t>(atlas->height) * 4,
                       0);
    for (int face = 0; face < 6; ++face) {
        const Texture* source = faces[face];
        if (source == nullptr || source->width <= 0 || source->height <= 0 ||
            source->rgba.size() < static_cast<size_t>(source->width) *
                                     static_cast<size_t>(source->height) * 4) {
            continue;
        }
        const int32_t cellX = face % 3;
        const int32_t cellY = face / 3;
        for (int32_t y = 0; y < face_size; ++y) {
            for (int32_t x = 0; x < face_size; ++x) {
                const int32_t sx = x * source->width / face_size;
                const int32_t sy = y * source->height / face_size;
                const size_t from =
                    (static_cast<size_t>(sy) * static_cast<size_t>(source->width) +
                     static_cast<size_t>(sx)) * 4;
                const size_t to = (static_cast<size_t>(cellY * face_size + y) *
                                       static_cast<size_t>(atlas->width) +
                                   static_cast<size_t>(cellX * face_size + x)) * 4;
                for (int channel = 0; channel < 4; ++channel) {
                    atlas->rgba[to + channel] = source->rgba[from + channel];
                }
            }
        }
    }
    if (!uploadTexture(*device, *atlas)) {
        delete atlas;
        return nullptr;
    }
    return atlas;
}

// Decodes a PNG/BMP/JPEG/GIF/TIFF through Windows Imaging Component.
void* mk_g3d_texture_load(void* handle, const char* path) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || path == nullptr) return nullptr;
    Texture* texture = new Texture();
    std::string error;
    if (!loadTextureFile(path, *texture, error)) {
        setError(*device, error);
        delete texture;
        return nullptr;
    }
    if (!uploadTexture(*device, *texture)) {
        delete texture;
        return nullptr;
    }
    return texture;
}

void mk_g3d_texture_free(void* handle, void* texture_handle) {
    Device* device = static_cast<Device*>(handle);
    Texture* texture = static_cast<Texture*>(texture_handle);
    if (texture == nullptr) return;
    if (device == nullptr) {
        delete texture;
        return;
    }
    releaseTexture(*device, texture);
}

// --- custom buffers --------------------------------------------------------

void* mk_g3d_buffer_new(void* handle, int32_t kind) {
    (void)handle;
    if (kind < 0 || kind > 3) return nullptr;
    RawBuffer* buffer = new RawBuffer();
    buffer->kind = kind;
    return buffer;
}

void mk_g3d_buffer_vertex(void* buffer_handle, double x, double y, double z, double nx, double ny,
                          double nz, double u, double v) {
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (buffer == nullptr) return;
    Vertex vertex{};
    vertex.position[0] = static_cast<float>(x);
    vertex.position[1] = static_cast<float>(y);
    vertex.position[2] = static_cast<float>(z);
    vertex.normal[0] = static_cast<float>(nx);
    vertex.normal[1] = static_cast<float>(ny);
    vertex.normal[2] = static_cast<float>(nz);
    vertex.uv[0] = static_cast<float>(u);
    vertex.uv[1] = static_cast<float>(v);
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&vertex);
    buffer->data.insert(buffer->data.end(), bytes, bytes + sizeof(Vertex));
}

int32_t mk_g3d_buffer_bytes(void* buffer_handle, const void* data, int32_t count) {
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (buffer == nullptr || data == nullptr || count <= 0) return 0;
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    buffer->data.insert(buffer->data.end(), bytes, bytes + count);
    return static_cast<int32_t>(buffer->data.size());
}

int32_t mk_g3d_buffer_size(void* buffer_handle) {
    const RawBuffer* buffer = static_cast<const RawBuffer*>(buffer_handle);
    return buffer != nullptr ? static_cast<int32_t>(buffer->data.size()) : 0;
}

// Creates the GPU buffer from the bytes collected so far; 1 on success.
int32_t mk_g3d_buffer_upload(void* handle, void* buffer_handle) {
    Device* device = static_cast<Device*>(handle);
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (device == nullptr || device->api == nullptr || buffer == nullptr) return 0;
    if (buffer->data.empty()) return 0;
    if (buffer->gpu != nullptr) {
        device->api->destroyBuffer(*device, *buffer);
        buffer->gpu = nullptr;
    }
    void* gpu = device->api->createBuffer(*device, *buffer);
    if (gpu == nullptr) return 0;
    buffer->gpu = gpu;
    return 1;
}

// Replaces the first `count` bytes of an uploaded buffer (count must not exceed
// the size the buffer was created with).
int32_t mk_g3d_buffer_update(void* handle, void* buffer_handle, const void* data,
                             int32_t count) {
    Device* device = static_cast<Device*>(handle);
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (device == nullptr || device->api == nullptr || buffer == nullptr) return 0;
    if (buffer->gpu == nullptr || data == nullptr || count <= 0) return 0;
    if (static_cast<size_t>(count) > buffer->data.size()) return 0;
    std::memcpy(buffer->data.data(), data, static_cast<size_t>(count));
    return device->api->updateBuffer(*device, *buffer) ? 1 : 0;
}

void mk_g3d_buffer_free(void* handle, void* buffer_handle) {
    Device* device = static_cast<Device*>(handle);
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (buffer == nullptr) return;
    if (device != nullptr && device->api != nullptr && buffer->gpu != nullptr) {
        device->api->destroyBuffer(*device, *buffer);
    }
    delete buffer;
}

// --- custom shaders --------------------------------------------------------

// Loads a .g3dpack written by tools\shader\translate_shaders.ps1 -Pack. The pack
// carries DXBC, SPIR-V and GLSL, so the same file works on every backend.
void* mk_g3d_shader_load(void* handle, const char* path) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || path == nullptr) return nullptr;
    ShaderProgram* shader = new ShaderProgram();
    std::string error;
    if (!loadShaderPack(path, *shader, error)) {
        setError(*device, error);
        delete shader;
        return nullptr;
    }
    shader->gpu = device->api->createShader(*device, *shader);
    if (shader->gpu == nullptr) {
        setError(*device, "the shader pack has no code for the active backend");
        delete shader;
        return nullptr;
    }
    return shader;
}

void mk_g3d_shader_free(void* handle, void* shader_handle) {
    Device* device = static_cast<Device*>(handle);
    ShaderProgram* shader = static_cast<ShaderProgram*>(shader_handle);
    if (shader == nullptr) return;
    if (device != nullptr && shader->gpu != nullptr && device->api != nullptr) {
        device->api->destroyShader(*device, *shader);
    }
    if (device != nullptr && device->shader == shader) device->shader = nullptr;
    delete shader;
}

// Binds a shader for the following draws; null goes back to the default shader.
void mk_g3d_use_shader(void* handle, void* shader_handle) {
    Device* device = static_cast<Device*>(handle);
    if (device != nullptr) device->shader = static_cast<ShaderProgram*>(shader_handle);
}

// --- draws -----------------------------------------------------------------

int32_t mk_g3d_draw_mesh(void* handle, void* mesh_handle, void* texture_handle) {
    Device* device = static_cast<Device*>(handle);
    Mesh* mesh = static_cast<Mesh*>(mesh_handle);
    if (device == nullptr || device->api == nullptr || mesh == nullptr || mesh->gpu == nullptr) {
        return 0;
    }
    Texture* texture = static_cast<Texture*>(texture_handle);
    if (texture != nullptr && texture->gpu == nullptr) texture = nullptr;
    device->tint[3] = texture != nullptr ? 1.0f : 0.0f;
    const bool drawn = device->api->drawMesh(*device, *mesh, texture);
    device->tint[3] = 0.0f;
    // MKOD 1.0.7: every mesh drawn this frame casts a shadow in the next one.
    if (drawn && device->shadows && !mesh->skinned()) {
        Device::Caster caster;
        caster.mesh = mesh;
        std::memcpy(caster.model, device->model, sizeof(caster.model));
        device->nextCasters.push_back(caster);
    }
    return drawn ? 1 : 0;
}

// --- MKOD 1.0.7: shadows, skinning, skybox and post-processing --------------

// DEBUG: reads one texel of the shadow map back (Direct3D 11 only).
int32_t mk_g3d_debug_shadow(void* handle, int32_t x, int32_t y) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->backend != 0) return -1;
    Dx11State* state = static_cast<Dx11State*>(device->impl);
    if (state == nullptr || state->shadowTex == nullptr) return -1;
    const int32_t size = device->shadowSize;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(size);
    desc.Height = static_cast<UINT>(size);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(state->device->CreateTexture2D(&desc, nullptr, &staging))) return -2;
    state->context->CopyResource(staging, state->shadowTex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(state->context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        staging->Release();
        return -3;
    }
    const float value = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) +
                                                        static_cast<size_t>(y) * mapped.RowPitch +
                                                        static_cast<size_t>(x) * 4);
    state->context->Unmap(staging, 0);
    staging->Release();
    return static_cast<int32_t>(value * 10000.0f);
}

// Turns the shadow map of the directional light on or off.
int32_t mk_g3d_shadows(void* handle, int32_t on) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    device->shadows = on != 0;
    if (device->shadows) computeShadowMatrices(*device);
    return 1;
}

// Size of the shadow map in pixels (256 .. 4096).
int32_t mk_g3d_shadow_size(void* handle, int32_t size) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr || size < 256 || size > 4096) return 0;
    if (size == device->shadowSize) return 1;
    device->shadowSize = size;
    if (device->api->resize != nullptr) device->api->resize(*device, device->width, device->height);
    return 1;
}

// The box the shadow map covers: its centre, its half size, the depth bias and
// how dark the shadow is (1 = black).
int32_t mk_g3d_shadow_setup(void* handle, double x, double y, double z, double radius,
                            double bias, double strength) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    device->shadowFocus[0] = static_cast<float>(x);
    device->shadowFocus[1] = static_cast<float>(y);
    device->shadowFocus[2] = static_cast<float>(z);
    device->shadowRadius = static_cast<float>(radius > 0.0 ? radius : 10.0);
    device->shadowBias = static_cast<float>(bias >= 0.0 ? bias : 0.004);
    device->shadowStrength = static_cast<float>(strength < 0.0 ? 0.0 : (strength > 1.0 ? 1.0 : strength));
    if (device->shadows) computeShadowMatrices(*device);
    return 1;
}

// The bone matrices of the skinned meshes drawn next: `count` matrices of 16
// floats (row-major, translation in row 3, the layout `model_row` uses).
int32_t mk_g3d_bones(void* handle, const float* matrices, int32_t count) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    if (matrices == nullptr || count <= 0) {
        device->boneCount = 0;
        return 1;
    }
    const int32_t limit = count > 64 ? 64 : count;
    for (int32_t bone = 0; bone < limit; ++bone) {
        std::memcpy(device->bones[bone], matrices + static_cast<size_t>(bone) * 16,
                    16 * sizeof(float));
    }
    device->boneCount = limit;
    return limit;
}

// Draws the skybox: a triangle over the whole target that turns every pixel
// into a ray and samples the cubemap atlas. The depth test keeps whatever the
// scene already drew in front of it.
int32_t mk_g3d_skybox(void* handle, void* texture_handle) {
    Device* device = static_cast<Device*>(handle);
    Texture* texture = static_cast<Texture*>(texture_handle);
    if (device == nullptr || device->api == nullptr || device->api->drawSky == nullptr) return 0;
    if (texture == nullptr || texture->gpu == nullptr) return 0;
    return device->api->drawSky(*device, texture) ? 1 : 0;
}

// Turns the HDR post-processing chain on or off: the scene renders into a
// floating point target and a bloom, a tonemap and an antialias pass turn it
// into the final image.
int32_t mk_g3d_post(void* handle, int32_t on) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    device->post = on != 0;
    return 1;
}

// The scalars of the chain: exposure, the brightness a pixel needs to bloom,
// how much bloom is added, and the tonemap and FXAA switches.
int32_t mk_g3d_post_setup(void* handle, double exposure, double threshold, double strength,
                          int32_t tonemap, int32_t fxaa) {
    Device* device = static_cast<Device*>(handle);
    if (device == nullptr || device->api == nullptr) return 0;
    device->exposure = static_cast<float>(exposure > 0.0 ? exposure : 1.0);
    device->bloomThreshold = static_cast<float>(threshold < 0.0 ? 0.0 : threshold);
    device->bloomStrength = static_cast<float>(strength < 0.0 ? 0.0 : strength);
    device->tonemap = tonemap != 0;
    device->fxaa = fxaa != 0;
    return 1;
}

int32_t mk_g3d_draw_buffer(void* handle, void* buffer_handle, int32_t first, int32_t count) {
    Device* device = static_cast<Device*>(handle);
    RawBuffer* buffer = static_cast<RawBuffer*>(buffer_handle);
    if (device == nullptr || device->api == nullptr || buffer == nullptr ||
        buffer->gpu == nullptr || first < 0 || count <= 0) {
        return 0;
    }
    device->tint[3] = 0.0f;
    return device->api->drawRaw(*device, *buffer, static_cast<uint32_t>(first),
                                static_cast<uint32_t>(count))
               ? 1
               : 0;
}

}  // extern "C"



