// rt_graphics.cpp - MKOD runtime: software canvas, image I/O and GPU backends.
//
// The canvas is an opaque 32-bit ARGB pixel buffer (memory order B,G,R,A), which
// is exactly the Windows DIB layout: GDI can therefore draw text straight into
// it and the same buffer can be blitted to a window with StretchDIBits.
//
// Backend checks are real, not registry lookups:
//   * Direct3D 11 - device + texture + ClearRenderTargetView + read-back,
//   * Direct3D 12 - device creation on the primary adapter,
//   * OpenGL     - hidden window + wgl context + glClear + glReadPixels,
//   * Vulkan     - loader, instance and physical-device enumeration.
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3d12.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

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

struct Canvas {
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint32_t> pixels;  // 0xAARRGGBB
};

Canvas* canvasOf(void* handle) { return static_cast<Canvas*>(handle); }

uint32_t makeArgb(int32_t r, int32_t g, int32_t b, int32_t a) {
    const uint32_t rr = static_cast<uint32_t>(std::clamp(r, 0, 255));
    const uint32_t gg = static_cast<uint32_t>(std::clamp(g, 0, 255));
    const uint32_t bb = static_cast<uint32_t>(std::clamp(b, 0, 255));
    const uint32_t aa = static_cast<uint32_t>(std::clamp(a, 0, 255));
    return (aa << 24) | (rr << 16) | (gg << 8) | bb;
}

void putPixel(Canvas& canvas, int32_t x, int32_t y, uint32_t color) {
    if (x < 0 || y < 0 || x >= canvas.width || y >= canvas.height) return;
    canvas.pixels[static_cast<size_t>(y) * static_cast<size_t>(canvas.width) +
                  static_cast<size_t>(x)] = color;
}

uint32_t readPixel(const Canvas& canvas, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= canvas.width || y >= canvas.height) return 0;
    return canvas.pixels[static_cast<size_t>(y) * static_cast<size_t>(canvas.width) +
                         static_cast<size_t>(x)];
}

void drawLine(Canvas& canvas, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
              uint32_t color) {
    int32_t dx = std::abs(x1 - x0);
    int32_t dy = -std::abs(y1 - y0);
    const int32_t sx = x0 < x1 ? 1 : -1;
    const int32_t sy = y0 < y1 ? 1 : -1;
    int32_t error = dx + dy;
    for (;;) {
        putPixel(canvas, x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        const int32_t twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

void drawRect(Canvas& canvas, int32_t x, int32_t y, int32_t w, int32_t h,
              uint32_t color) {
    if (w <= 0 || h <= 0) return;
    drawLine(canvas, x, y, x + w - 1, y, color);
    drawLine(canvas, x, y + h - 1, x + w - 1, y + h - 1, color);
    drawLine(canvas, x, y, x, y + h - 1, color);
    drawLine(canvas, x + w - 1, y, x + w - 1, y + h - 1, color);
}

void fillRect(Canvas& canvas, int32_t x, int32_t y, int32_t w, int32_t h,
              uint32_t color) {
    if (w <= 0 || h <= 0) return;
    const int32_t x0 = std::max(0, x);
    const int32_t y0 = std::max(0, y);
    const int32_t x1 = std::min(canvas.width, x + w);
    const int32_t y1 = std::min(canvas.height, y + h);
    for (int32_t row = y0; row < y1; ++row) {
        if (x1 <= x0) break;
        auto* line = canvas.pixels.data() + static_cast<size_t>(row) * canvas.width;
        std::fill(line + x0, line + x1, color);
    }
}

void drawEllipse(Canvas& canvas, int32_t cx, int32_t cy, int32_t rx, int32_t ry,
                 uint32_t color) {
    if (rx <= 0 || ry <= 0) return;
    const int32_t steps = std::max(16, std::max(rx, ry) * 8);
    int32_t previousX = cx + rx;
    int32_t previousY = cy;
    for (int32_t i = 1; i <= steps; ++i) {
        const double angle = 6.283185307179586 * static_cast<double>(i) / steps;
        const int32_t x = cx + static_cast<int32_t>(std::lround(rx * std::cos(angle)));
        const int32_t y = cy + static_cast<int32_t>(std::lround(ry * std::sin(angle)));
        drawLine(canvas, previousX, previousY, x, y, color);
        previousX = x;
        previousY = y;
    }
}

void fillEllipse(Canvas& canvas, int32_t cx, int32_t cy, int32_t rx, int32_t ry,
                 uint32_t color) {
    if (rx <= 0 || ry <= 0) return;
    for (int32_t dy = -ry; dy <= ry; ++dy) {
        const double ratio = static_cast<double>(dy) / static_cast<double>(ry);
        const double span = rx * std::sqrt(std::max(0.0, 1.0 - ratio * ratio));
        const int32_t half = static_cast<int32_t>(std::lround(span));
        fillRect(canvas, cx - half, cy + dy, half * 2 + 1, 1, color);
    }
}

void fillTriangle(Canvas& canvas, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                  int32_t x3, int32_t y3, uint32_t color) {
    const int32_t minX = std::max(0, std::min(x1, std::min(x2, x3)));
    const int32_t maxX = std::min(canvas.width - 1, std::max(x1, std::max(x2, x3)));
    const int32_t minY = std::max(0, std::min(y1, std::min(y2, y3)));
    const int32_t maxY = std::min(canvas.height - 1, std::max(y1, std::max(y2, y3)));
    auto edge = [](int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t px, int32_t py) {
        return static_cast<int64_t>(bx - ax) * (py - ay) -
               static_cast<int64_t>(by - ay) * (px - ax);
    };
    const int64_t area = edge(x1, y1, x2, y2, x3, y3);
    if (area == 0) return;
    for (int32_t y = minY; y <= maxY; ++y) {
        for (int32_t x = minX; x <= maxX; ++x) {
            const int64_t w0 = edge(x2, y2, x3, y3, x, y);
            const int64_t w1 = edge(x3, y3, x1, y1, x, y);
            const int64_t w2 = edge(x1, y1, x2, y2, x, y);
            const bool inside = area > 0 ? (w0 >= 0 && w1 >= 0 && w2 >= 0)
                                         : (w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (inside) putPixel(canvas, x, y, color);
        }
    }
}

void drawText(Canvas& canvas, int32_t x, int32_t y, const char* utf8, int32_t size,
              uint32_t color) {
    if (utf8 == nullptr || *utf8 == '\0' || canvas.width <= 0 || canvas.height <= 0) return;
    HDC screen = CreateCompatibleDC(nullptr);
    if (screen == nullptr) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = canvas.width;
    info.bmiHeader.biHeight = -canvas.height;  // top-down DIB
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr) {
        if (dib != nullptr) DeleteObject(dib);
        DeleteDC(screen);
        return;
    }
    const size_t bytes = static_cast<size_t>(canvas.width) * canvas.height * 4;
    std::memcpy(bits, canvas.pixels.data(), bytes);
    HGDIOBJ oldBitmap = SelectObject(screen, dib);
    SetBkMode(screen, TRANSPARENT);
    SetTextColor(screen, RGB((color >> 16) & 0xFFu, (color >> 8) & 0xFFu, color & 0xFFu));
    const int32_t height = size <= 0 ? 16 : size;
    HFONT font = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
    HGDIOBJ oldFont = font != nullptr ? SelectObject(screen, font) : nullptr;
    const std::wstring wide = toWide(utf8);
    TextOutW(screen, x, y, wide.c_str(), static_cast<int>(wide.size()));
    GdiFlush();
    std::memcpy(canvas.pixels.data(), bits, bytes);
    // GDI leaves the alpha byte of glyph pixels at zero; the canvas is opaque.
    for (uint32_t& pixel : canvas.pixels) pixel |= 0xFF000000u;
    if (oldFont != nullptr) SelectObject(screen, oldFont);
    if (font != nullptr) DeleteObject(font);
    SelectObject(screen, oldBitmap);
    DeleteObject(dib);
    DeleteDC(screen);
}

// --- image encoding -------------------------------------------------------

uint32_t crcTableEntry(uint32_t index) {
    uint32_t value = index;
    for (int bit = 0; bit < 8; ++bit)
        value = (value & 1u) ? 0xEDB88320u ^ (value >> 1) : value >> 1;
    return value;
}

uint32_t crcOf(const uint8_t* data, size_t length) {
    static uint32_t table[256];
    static const bool ready = [] {
        for (uint32_t i = 0; i < 256; ++i) table[i] = crcTableEntry(i);
        return true;
    }();
    (void)ready;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; ++i)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

uint32_t adlerOf(const uint8_t* data, size_t length) {
    uint32_t a = 1;
    uint32_t b = 0;
    for (size_t i = 0; i < length; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void putBigEndian(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void writeChunk(std::vector<uint8_t>& file, const char type[4],
                const std::vector<uint8_t>& payload) {
    putBigEndian(file, static_cast<uint32_t>(payload.size()));
    std::vector<uint8_t> body;
    body.reserve(4 + payload.size());
    for (int i = 0; i < 4; ++i) body.push_back(static_cast<uint8_t>(type[i]));
    body.insert(body.end(), payload.begin(), payload.end());
    file.insert(file.end(), body.begin(), body.end());
    putBigEndian(file, crcOf(body.data(), body.size()));
}

// zlib stream made of stored (uncompressed) DEFLATE blocks: valid output for any
// conforming decoder, with no compression library needed.
void appendStoredZlib(std::vector<uint8_t>& out, const std::vector<uint8_t>& raw) {
    out.push_back(0x78);
    out.push_back(0x01);
    size_t offset = 0;
    do {
        const size_t chunk = std::min<size_t>(65535, raw.size() - offset);
        const bool last = offset + chunk >= raw.size();
        out.push_back(last ? 1 : 0);
        out.push_back(static_cast<uint8_t>(chunk & 0xFF));
        out.push_back(static_cast<uint8_t>(chunk >> 8));
        out.push_back(static_cast<uint8_t>((~chunk) & 0xFF));
        out.push_back(static_cast<uint8_t>(((~chunk) >> 8) & 0xFF));
        out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(offset),
                   raw.begin() + static_cast<ptrdiff_t>(offset + chunk));
        offset += chunk;
    } while (offset < raw.size());
    putBigEndian(out, adlerOf(raw.data(), raw.size()));
}

bool savePng(const Canvas& canvas, const char* path) {
    if (canvas.width <= 0 || canvas.height <= 0 || path == nullptr) return false;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(canvas.height) *
                (1 + static_cast<size_t>(canvas.width) * 4));
    for (int32_t y = 0; y < canvas.height; ++y) {
        raw.push_back(0);  // filter: none
        for (int32_t x = 0; x < canvas.width; ++x) {
            const uint32_t pixel = canvas.pixels[static_cast<size_t>(y) * canvas.width + x];
            raw.push_back(static_cast<uint8_t>(pixel >> 16));  // R
            raw.push_back(static_cast<uint8_t>(pixel >> 8));   // G
            raw.push_back(static_cast<uint8_t>(pixel));        // B
            raw.push_back(static_cast<uint8_t>(pixel >> 24));  // A
        }
    }
    std::vector<uint8_t> file = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> header;
    putBigEndian(header, static_cast<uint32_t>(canvas.width));
    putBigEndian(header, static_cast<uint32_t>(canvas.height));
    header.push_back(8);  // bit depth
    header.push_back(6);  // colour type: RGBA
    header.push_back(0);  // deflate
    header.push_back(0);  // adaptive filtering
    header.push_back(0);  // no interlace
    writeChunk(file, "IHDR", header);
    std::vector<uint8_t> image;
    appendStoredZlib(image, raw);
    writeChunk(file, "IDAT", image);
    writeChunk(file, "IEND", {});
    const std::wstring wide = toWide(path);
    HANDLE handle = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        mk_rt_set_last_error("cannot create PNG file");
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(handle, file.data(), static_cast<DWORD>(file.size()), &written,
                              nullptr) != 0 &&
                    written == file.size();
    CloseHandle(handle);
    if (!ok) mk_rt_set_last_error("cannot write PNG file");
    return ok;
}

bool saveBmp(const Canvas& canvas, const char* path) {
    if (canvas.width <= 0 || canvas.height <= 0 || path == nullptr) return false;
    const int32_t stride = (canvas.width * 3 + 3) & ~3;
    const uint32_t pixelBytes =
        static_cast<uint32_t>(stride) * static_cast<uint32_t>(canvas.height);
    BITMAPFILEHEADER fileHeader{};
    BITMAPINFOHEADER infoHeader{};
    fileHeader.bfType = 0x4D42;  // "BM"
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + pixelBytes;
    infoHeader.biSize = sizeof(BITMAPINFOHEADER);
    infoHeader.biWidth = canvas.width;
    infoHeader.biHeight = canvas.height;  // bottom-up
    infoHeader.biPlanes = 1;
    infoHeader.biBitCount = 24;
    infoHeader.biCompression = BI_RGB;
    infoHeader.biSizeImage = pixelBytes;
    std::vector<uint8_t> pixels(pixelBytes, 0);
    for (int32_t y = 0; y < canvas.height; ++y) {
        const int32_t sourceRow = canvas.height - 1 - y;
        uint8_t* target = pixels.data() + static_cast<size_t>(y) * stride;
        for (int32_t x = 0; x < canvas.width; ++x) {
            const uint32_t pixel =
                canvas.pixels[static_cast<size_t>(sourceRow) * canvas.width + x];
            target[x * 3 + 0] = static_cast<uint8_t>(pixel);
            target[x * 3 + 1] = static_cast<uint8_t>(pixel >> 8);
            target[x * 3 + 2] = static_cast<uint8_t>(pixel >> 16);
        }
    }
    const std::wstring wide = toWide(path);
    HANDLE handle = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        mk_rt_set_last_error("cannot create BMP file");
        return false;
    }
    DWORD written = 0;
    const bool ok =
        WriteFile(handle, &fileHeader, sizeof(fileHeader), &written, nullptr) != 0 &&
        WriteFile(handle, &infoHeader, sizeof(infoHeader), &written, nullptr) != 0 &&
        WriteFile(handle, pixels.data(), static_cast<DWORD>(pixels.size()), &written,
                  nullptr) != 0;
    CloseHandle(handle);
    if (!ok) mk_rt_set_last_error("cannot write BMP file");
    return ok;
}

// --- image decoding (WIC: PNG, BMP, JPEG, GIF, TIFF) -----------------------

bool ensureCom() {
    static const bool ready = [] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }();
    return ready;
}

Canvas* loadImage(const char* path) {
    if (path == nullptr || *path == '\0') return nullptr;
    if (!ensureCom()) {
        mk_rt_set_last_error("COM initialisation failed");
        return nullptr;
    }
    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr) || factory == nullptr) {
        mk_rt_set_last_error("WIC factory unavailable");
        return nullptr;
    }
    IWICBitmapDecoder* decoder = nullptr;
    const std::wstring wide = toWide(path);
    hr = factory->CreateDecoderFromFilename(wide.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr) || decoder == nullptr) {
        factory->Release();
        mk_rt_set_last_error("cannot open image file");
        return nullptr;
    }
    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || frame == nullptr) {
        decoder->Release();
        factory->Release();
        mk_rt_set_last_error("cannot decode image frame");
        return nullptr;
    }
    UINT width = 0;
    UINT height = 0;
    frame->GetSize(&width, &height);
    IWICFormatConverter* converter = nullptr;
    hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr) && converter != nullptr) {
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    Canvas* canvas = nullptr;
    if (SUCCEEDED(hr) && converter != nullptr && width > 0 && height > 0) {
        canvas = new Canvas();
        canvas->width = static_cast<int32_t>(width);
        canvas->height = static_cast<int32_t>(height);
        canvas->pixels.resize(static_cast<size_t>(width) * height);
        hr = converter->CopyPixels(nullptr, width * 4, width * height * 4,
                                   reinterpret_cast<BYTE*>(canvas->pixels.data()));
        if (FAILED(hr)) {
            delete canvas;
            canvas = nullptr;
        }
    }
    if (converter != nullptr) converter->Release();
    frame->Release();
    decoder->Release();
    factory->Release();
    if (canvas == nullptr) mk_rt_set_last_error("cannot convert image pixels");
    return canvas;
}

// --- Direct3D 11: device + render target + clear + read-back ----------------

int32_t d3d11Check(uint32_t clearColor, std::string& adapterName) {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const D3D_DRIVER_TYPE drivers[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP,
                                       D3D_DRIVER_TYPE_REFERENCE};
    HRESULT hr = E_FAIL;
    for (const D3D_DRIVER_TYPE type : drivers) {
        hr = D3D11CreateDevice(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                               &level, &context);
        if (SUCCEEDED(hr) && device != nullptr && context != nullptr) break;
        device = nullptr;
        context = nullptr;
    }
    if (FAILED(hr) || device == nullptr || context == nullptr) {
        mk_rt_set_last_error("D3D11 device creation failed");
        return 0;
    }
    IDXGIDevice* dxgiDevice = nullptr;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) adapterName = toUtf8(desc.Description);
            adapter->Release();
        }
        dxgiDevice->Release();
    }
    int32_t result = 0;
    D3D11_TEXTURE2D_DESC targetDesc{};
    targetDesc.Width = 4;
    targetDesc.Height = 4;
    targetDesc.MipLevels = 1;
    targetDesc.ArraySize = 1;
    targetDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    targetDesc.SampleDesc.Count = 1;
    targetDesc.Usage = D3D11_USAGE_DEFAULT;
    targetDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* target = nullptr;
    if (SUCCEEDED(device->CreateTexture2D(&targetDesc, nullptr, &target))) {
        ID3D11RenderTargetView* view = nullptr;
        if (SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view))) {
            const float color[4] = {
                static_cast<float>((clearColor >> 16) & 0xFFu) / 255.0f,
                static_cast<float>((clearColor >> 8) & 0xFFu) / 255.0f,
                static_cast<float>(clearColor & 0xFFu) / 255.0f,
                static_cast<float>((clearColor >> 24) & 0xFFu) / 255.0f};
            context->ClearRenderTargetView(view, color);
            D3D11_TEXTURE2D_DESC stagingDesc = targetDesc;
            stagingDesc.Usage = D3D11_USAGE_STAGING;
            stagingDesc.BindFlags = 0;
            stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* staging = nullptr;
            if (SUCCEEDED(device->CreateTexture2D(&stagingDesc, nullptr, &staging))) {
                context->CopyResource(staging, target);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                    const auto* pixel = static_cast<const uint8_t*>(mapped.pData);
                    const int32_t blue = static_cast<int32_t>(clearColor & 0xFFu);
                    const int32_t green = static_cast<int32_t>((clearColor >> 8) & 0xFFu);
                    const int32_t red = static_cast<int32_t>((clearColor >> 16) & 0xFFu);
                    const int32_t delta = std::abs(static_cast<int32_t>(pixel[0]) - blue) +
                                          std::abs(static_cast<int32_t>(pixel[1]) - green) +
                                          std::abs(static_cast<int32_t>(pixel[2]) - red);
                    if (delta <= 3) result = 1;
                    context->Unmap(staging, 0);
                }
                staging->Release();
            }
            view->Release();
        }
        target->Release();
    }
    context->Release();
    device->Release();
    if (result == 0) mk_rt_set_last_error("D3D11 clear/read-back mismatch");
    return result;
}

// --- Direct3D 12: device creation on an enumerated adapter ------------------

int32_t d3d12Check(std::string& adapterName) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || factory == nullptr) {
        mk_rt_set_last_error("DXGI factory unavailable");
        return 0;
    }
    int32_t result = 0;
    for (UINT index = 0; index < 16; ++index) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND || adapter == nullptr)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        ID3D12Device* device = nullptr;
        if (SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) &&
            device != nullptr) {
            adapterName = toUtf8(desc.Description);
            device->Release();
            result = 1;
            adapter->Release();
            break;
        }
        adapter->Release();
    }
    factory->Release();
    if (result == 0) mk_rt_set_last_error("D3D12 device creation failed");
    return result;
}

// --- OpenGL: hidden window, wgl context, clear and read-back ----------------

typedef const unsigned char* (WINAPI* GlGetStringProc)(unsigned int);
typedef void (WINAPI* GlClearColorProc)(float, float, float, float);
typedef void (WINAPI* GlClearProc)(unsigned int);
typedef void (WINAPI* GlFinishProc)(void);
typedef void (WINAPI* GlReadPixelsProc)(int, int, int, int, unsigned int, unsigned int, void*);
typedef HGLRC (WINAPI* WglCreateContextProc)(HDC);
typedef BOOL (WINAPI* WglDeleteContextProc)(HGLRC);
typedef BOOL (WINAPI* WglMakeCurrentProc)(HDC, HGLRC);

LRESULT CALLBACK glWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int32_t openglCheck(std::string& info) {
    HMODULE gl = LoadLibraryA("opengl32.dll");
    if (gl == nullptr) {
        mk_rt_set_last_error("opengl32.dll not found");
        return 0;
    }
    auto getString = reinterpret_cast<GlGetStringProc>(GetProcAddress(gl, "glGetString"));
    auto clearColor = reinterpret_cast<GlClearColorProc>(GetProcAddress(gl, "glClearColor"));
    auto clear = reinterpret_cast<GlClearProc>(GetProcAddress(gl, "glClear"));
    auto finish = reinterpret_cast<GlFinishProc>(GetProcAddress(gl, "glFinish"));
    auto readPixels = reinterpret_cast<GlReadPixelsProc>(GetProcAddress(gl, "glReadPixels"));
    auto createContext =
        reinterpret_cast<WglCreateContextProc>(GetProcAddress(gl, "wglCreateContext"));
    auto deleteContext =
        reinterpret_cast<WglDeleteContextProc>(GetProcAddress(gl, "wglDeleteContext"));
    auto makeCurrent = reinterpret_cast<WglMakeCurrentProc>(GetProcAddress(gl, "wglMakeCurrent"));
    if (getString == nullptr || clearColor == nullptr || clear == nullptr || finish == nullptr ||
        readPixels == nullptr || createContext == nullptr || deleteContext == nullptr ||
        makeCurrent == nullptr) {
        FreeLibrary(gl);
        mk_rt_set_last_error("OpenGL entry points missing");
        return 0;
    }
    const wchar_t* className = L"MKODGfxGLWindow";
    WNDCLASSW cls{};
    cls.lpfnWndProc = glWindowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = className;
    cls.style = CS_OWNDC;
    RegisterClassW(&cls);  // fails harmlessly when already registered
    HWND hwnd = CreateWindowExW(0, className, L"mkod-gl", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                                nullptr, nullptr, cls.hInstance, nullptr);
    if (hwnd == nullptr) {
        FreeLibrary(gl);
        mk_rt_set_last_error("OpenGL window creation failed");
        return 0;
    }
    HDC dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;
    const int format = ChoosePixelFormat(dc, &pfd);
    int32_t result = 0;
    if (format != 0 && SetPixelFormat(dc, format, &pfd)) {
        HGLRC context = createContext(dc);
        if (context != nullptr && makeCurrent(dc, context)) {
            const char* version = reinterpret_cast<const char*>(getString(0x1F02));  // GL_VERSION
            const char* renderer = reinterpret_cast<const char*>(getString(0x1F01));  // GL_RENDERER
            if (version != nullptr) {
                info = std::string("OpenGL ") + version + " | " +
                       (renderer != nullptr ? renderer : "unknown renderer");
                clearColor(1.0f, 0.0f, 0.0f, 1.0f);
                clear(0x00004000u);  // GL_COLOR_BUFFER_BIT
                finish();
                unsigned char pixel[4] = {0, 0, 0, 0};
                readPixels(1, 1, 1, 1, 0x1908u, 0x1401u, pixel);  // GL_RGBA, GL_UNSIGNED_BYTE
                result = (pixel[0] > 200 && pixel[1] < 50) ? 1 : 2;
            }
            makeCurrent(dc, nullptr);
            deleteContext(context);
        }
        if (result == 0) mk_rt_set_last_error("OpenGL context or render failed");
    } else {
        mk_rt_set_last_error("OpenGL pixel format unavailable");
    }
    ReleaseDC(hwnd, dc);
    DestroyWindow(hwnd);
    FreeLibrary(gl);
    return result;
}

// --- Vulkan: loader, instance and physical devices (no SDK required) --------

struct VkAppInfo {
    int32_t sType;
    const void* pNext;
    const char* appName;
    uint32_t appVersion;
    const char* engineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceInfo {
    int32_t sType;
    const void* pNext;
    uint32_t flags;
    const VkAppInfo* appInfo;
    uint32_t layerCount;
    const char* const* layerNames;
    uint32_t extensionCount;
    const char* const* extensionNames;
};

typedef int32_t (*PfnVkCreateInstance)(const VkInstanceInfo*, void**);
typedef int32_t (*PfnVkEnumeratePhysicalDevices)(void*, uint32_t*, void**);
typedef void (*PfnVkDestroyInstance)(void*, const void*);

// A Vulkan ICD can fault inside the loader (third-party driver code). These
// guards keep the probe alive so a broken driver is reported, not fatal. They use
// only POD types, which is what structured exception handling requires.
int32_t vkCreateGuarded(PfnVkCreateInstance create, const VkInstanceInfo* info,
                        void** instance) {
    __try {
        return create(info, instance);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1000;
    }
}

int32_t vkEnumerateGuarded(PfnVkEnumeratePhysicalDevices enumerate, void* instance,
                           uint32_t* count) {
    __try {
        return enumerate(instance, count, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1000;
    }
}

void vkDestroyGuarded(PfnVkDestroyInstance destroy, void* instance) {
    __try {
        destroy(instance, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
}

int32_t vulkanCheck(std::string& info) {
    HMODULE loader = LoadLibraryA("vulkan-1.dll");
    if (loader == nullptr) {
        info = "vulkan-1.dll not installed";
        return 0;
    }
    auto getInstanceProc = reinterpret_cast<void* (*)(void*, const char*)>(
        GetProcAddress(loader, "vkGetInstanceProcAddr"));
    if (getInstanceProc == nullptr) {
        FreeLibrary(loader);
        info = "vkGetInstanceProcAddr missing";
        return 0;
    }
    std::string loaderText = "vulkan loader";
    auto queryLoaderVersion = reinterpret_cast<int32_t (*)(uint32_t*)>(
        getInstanceProc(nullptr, "vkEnumerateInstanceVersion"));
    uint32_t loaderVersion = 0;
    if (queryLoaderVersion != nullptr && queryLoaderVersion(&loaderVersion) == 0) {
        loaderText = "vulkan loader " + std::to_string((loaderVersion >> 22) & 0x7Fu) + "." +
                     std::to_string((loaderVersion >> 12) & 0x3FFu) + "." +
                     std::to_string(loaderVersion & 0xFFFu);
    }
    auto createInstance =
        reinterpret_cast<PfnVkCreateInstance>(getInstanceProc(nullptr, "vkCreateInstance"));
    if (createInstance == nullptr) {
        FreeLibrary(loader);
        info = loaderText + ", vkCreateInstance missing";
        return 0;
    }
    VkAppInfo app{};
    app.sType = 0;  // VK_STRUCTURE_TYPE_APPLICATION_INFO
    app.appName = "MKOD";
    app.appVersion = 1;
    app.engineName = "MKOD runtime";
    app.engineVersion = 1;
    app.apiVersion = 0;  // let the loader pick its supported version
    VkInstanceInfo createInfo{};
    createInfo.sType = 1;  // VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO
    createInfo.appInfo = &app;
    void* instance = nullptr;
    const int32_t created = vkCreateGuarded(createInstance, &createInfo, &instance);
    if (created == -1000) {
        // A faulty ICD faulted inside the loader; report it and keep the module
        // loaded so the damaged state is never unloaded under us.
        info = loaderText + ", vkCreateInstance faulted inside the driver";
        return 0;
    }
    if (created != 0 || instance == nullptr) {
        FreeLibrary(loader);
        info = loaderText + ", instance creation failed (" + std::to_string(created) + ")";
        return 0;
    }
    uint32_t count = 0;
    int32_t result = 0;
    auto enumerateDevices = reinterpret_cast<PfnVkEnumeratePhysicalDevices>(
        getInstanceProc(instance, "vkEnumeratePhysicalDevices"));
    if (enumerateDevices != nullptr &&
        vkEnumerateGuarded(enumerateDevices, instance, &count) == 0 && count > 0) {
        result = 1;
    }
    info = loaderText + ", instance created, " + std::to_string(count) + " physical device(s)";
    auto destroyInstance = reinterpret_cast<PfnVkDestroyInstance>(
        getInstanceProc(instance, "vkDestroyInstance"));
    if (destroyInstance != nullptr) vkDestroyGuarded(destroyInstance, instance);
    FreeLibrary(loader);
    return result;
}

// --- windowed presentation of a canvas -------------------------------------

struct PresentState {
    const Canvas* canvas = nullptr;
};

LRESULT CALLBACK presentProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<PresentState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            if (state != nullptr && state->canvas != nullptr && state->canvas->width > 0 &&
                state->canvas->height > 0) {
                BITMAPINFO info{};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = state->canvas->width;
                info.bmiHeader.biHeight = -state->canvas->height;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                info.bmiHeader.biCompression = BI_RGB;
                StretchDIBits(dc, 0, 0, state->canvas->width, state->canvas->height, 0, 0,
                              state->canvas->width, state->canvas->height,
                              state->canvas->pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
            }
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int32_t present(const Canvas& canvas, const char* title, int32_t autoCloseMs) {
    const wchar_t* className = L"MKODGfxCanvasWindow";
    WNDCLASSW cls{};
    cls.lpfnWndProc = presentProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = className;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&cls);  // fails harmlessly when already registered
    RECT rect{0, 0, canvas.width, canvas.height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    PresentState state{&canvas};
    const std::wstring wideTitle = toWide(title != nullptr ? title : "MKOD graphics");
    HWND hwnd = CreateWindowExW(0, className, wideTitle.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, cls.hInstance, nullptr);
    if (hwnd == nullptr) {
        mk_rt_set_last_error("graphics window creation failed");
        return 0;
    }
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    const ULONGLONG start = GetTickCount64();
    const int32_t budget = autoCloseMs <= 0 ? 1000 : autoCloseMs;
    for (;;) {
        MSG message{};
        bool quit = false;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                quit = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (quit) break;
        if (!IsWindow(hwnd)) break;
        if (GetTickCount64() - start >= static_cast<ULONGLONG>(budget)) break;
        Sleep(10);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    return 1;
}

}  // namespace

extern "C" {

void* mk_gfx_create(int32_t width, int32_t height) {
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        mk_rt_set_last_error("invalid canvas size");
        return nullptr;
    }
    auto* canvas = new Canvas();
    canvas->width = width;
    canvas->height = height;
    canvas->pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height),
                          0xFF000000u);
    return canvas;
}

void mk_gfx_free(void* handle) { delete canvasOf(handle); }

int32_t mk_gfx_width(void* handle) {
    Canvas* canvas = canvasOf(handle);
    return canvas == nullptr ? 0 : canvas->width;
}

int32_t mk_gfx_height(void* handle) {
    Canvas* canvas = canvasOf(handle);
    return canvas == nullptr ? 0 : canvas->height;
}

int32_t mk_gfx_argb(int32_t r, int32_t g, int32_t b, int32_t a) {
    return static_cast<int32_t>(makeArgb(r, g, b, a));
}

void mk_gfx_clear(void* handle, int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    std::fill(canvas->pixels.begin(), canvas->pixels.end(), static_cast<uint32_t>(color));
}

void mk_gfx_set_pixel(void* handle, int32_t x, int32_t y, int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    putPixel(*canvas, x, y, static_cast<uint32_t>(color));
}

int32_t mk_gfx_get_pixel(void* handle, int32_t x, int32_t y) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return 0;
    return static_cast<int32_t>(readPixel(*canvas, x, y));
}

void mk_gfx_line(void* handle, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                 int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    drawLine(*canvas, x0, y0, x1, y1, static_cast<uint32_t>(color));
}

void mk_gfx_rect(void* handle, int32_t x, int32_t y, int32_t w, int32_t h, int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    drawRect(*canvas, x, y, w, h, static_cast<uint32_t>(color));
}

void mk_gfx_fill_rect(void* handle, int32_t x, int32_t y, int32_t w, int32_t h,
                      int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    fillRect(*canvas, x, y, w, h, static_cast<uint32_t>(color));
}

void mk_gfx_ellipse(void* handle, int32_t cx, int32_t cy, int32_t rx, int32_t ry,
                    int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    drawEllipse(*canvas, cx, cy, rx, ry, static_cast<uint32_t>(color));
}

void mk_gfx_fill_ellipse(void* handle, int32_t cx, int32_t cy, int32_t rx, int32_t ry,
                         int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    fillEllipse(*canvas, cx, cy, rx, ry, static_cast<uint32_t>(color));
}

void mk_gfx_fill_triangle(void* handle, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                          int32_t x3, int32_t y3, int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    fillTriangle(*canvas, x1, y1, x2, y2, x3, y3, static_cast<uint32_t>(color));
}

void mk_gfx_text(void* handle, int32_t x, int32_t y, const char* text, int32_t size,
                 int32_t color) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return;
    drawText(*canvas, x, y, text, size, static_cast<uint32_t>(color));
}

int32_t mk_gfx_blit(void* destination, int32_t x, int32_t y, void* source) {
    Canvas* target = canvasOf(destination);
    Canvas* origin = canvasOf(source);
    if (target == nullptr || origin == nullptr) return 0;
    for (int32_t row = 0; row < origin->height; ++row) {
        const int32_t targetRow = y + row;
        if (targetRow < 0 || targetRow >= target->height) continue;
        for (int32_t col = 0; col < origin->width; ++col) {
            const int32_t targetCol = x + col;
            if (targetCol < 0 || targetCol >= target->width) continue;
            target->pixels[static_cast<size_t>(targetRow) * target->width + targetCol] =
                origin->pixels[static_cast<size_t>(row) * origin->width + col];
        }
    }
    return 1;
}

int32_t mk_gfx_save_bmp(void* handle, const char* path) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return 0;
    return saveBmp(*canvas, path) ? 1 : 0;
}

int32_t mk_gfx_save_png(void* handle, const char* path) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return 0;
    return savePng(*canvas, path) ? 1 : 0;
}

void* mk_gfx_load_image(const char* path) { return loadImage(path); }

int32_t mk_gfx_present(void* handle, const char* title, int32_t auto_close_ms) {
    Canvas* canvas = canvasOf(handle);
    if (canvas == nullptr) return 0;
    return present(*canvas, title, auto_close_ms);
}

int32_t mk_gfx_d3d11_check(void* out_adapter) {
    std::string adapter;
    const int32_t result = d3d11Check(0xFF204080u, adapter);
    if (out_adapter != nullptr) *static_cast<std::string*>(out_adapter) = adapter;
    return result;
}

int32_t mk_gfx_d3d11_render(void* out_adapter, int32_t color) {
    std::string adapter;
    const int32_t result = d3d11Check(static_cast<uint32_t>(color), adapter);
    if (out_adapter != nullptr) *static_cast<std::string*>(out_adapter) = adapter;
    return result;
}

int32_t mk_gfx_d3d12_check(void* out_adapter) {
    std::string adapter;
    const int32_t result = d3d12Check(adapter);
    if (out_adapter != nullptr) *static_cast<std::string*>(out_adapter) = adapter;
    return result;
}

int32_t mk_gfx_opengl_check(void* out_info) {
    std::string info;
    const int32_t result = openglCheck(info);
    if (out_info != nullptr) *static_cast<std::string*>(out_info) = info;
    return result;
}

int32_t mk_gfx_vulkan_check(void* out_info) {
    std::string info;
    const int32_t result = vulkanCheck(info);
    if (out_info != nullptr) *static_cast<std::string*>(out_info) = info;
    return result;
}

// Captures the primary screen into a new canvas (MKOD 1.0.4). Returns nullptr
// when the screen cannot be read (for example in a non-interactive session).
void* mk_gfx_capture_screen() {
    const int32_t width = GetSystemMetrics(SM_CXSCREEN);
    const int32_t height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0) return nullptr;
    HDC screen = GetDC(nullptr);
    if (screen == nullptr) return nullptr;
    HDC memory = CreateCompatibleDC(screen);
    if (memory == nullptr) {
        ReleaseDC(nullptr, screen);
        return nullptr;
    }
    BITMAPINFO header{};
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = width;
    header.bmiHeader.biHeight = -height;  // top-down rows
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 32;
    header.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &header, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap == nullptr || bits == nullptr) {
        if (bitmap != nullptr) DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return nullptr;
    }
    HGDIOBJ previous = SelectObject(memory, bitmap);
    const BOOL copied = BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    auto* canvas = new Canvas();
    canvas->width = width;
    canvas->height = height;
    canvas->pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    if (copied) {
        const auto* source = static_cast<const uint8_t*>(bits);
        for (size_t index = 0; index < canvas->pixels.size(); ++index) {
            // The DIB holds B,G,R,X; canvases hold 0xAARRGGBB.
            const uint32_t blue = source[index * 4 + 0];
            const uint32_t green = source[index * 4 + 1];
            const uint32_t red = source[index * 4 + 2];
            canvas->pixels[index] = 0xFF000000u | (red << 16) | (green << 8) | blue;
        }
    }
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    if (!copied) {
        delete canvas;
        return nullptr;
    }
    return canvas;
}

}  // extern "C"