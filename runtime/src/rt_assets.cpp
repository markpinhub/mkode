// rt_assets.cpp - MKOD runtime: game assets (MKOD 1.0.7).
//
//   * images  - PNG/JPEG/BMP/TGA/GIF/PSD/HDR decoded to RGBA8 by stb_image
//               (github.com/nothings/stb, public domain / MIT, vendored in
//               runtime/third_party/stb with its LICENSE);
//   * models  - glTF 2.0 and GLB parsed by cgltf (github.com/jkuhlmann/cgltf,
//               MIT, vendored in runtime/third_party/cgltf with its LICENSE):
//               mesh primitives with positions/normals/uvs/indices and skin
//               data, materials (base colour, metallic, roughness, emissive and
//               the texture URIs), the node hierarchy with the world matrix of
//               every node, and the animation clips;
//   * async   - a load job runs the parse on a worker thread, the main thread
//               polls it and takes the finished model without blocking.
//
// Everything is compiled into the runtime (mkod_rtlib.lib / mkod_rt.dll), so a
// program installs nothing.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::string g_lastError;

void setError(const char* message) {
    g_lastError = message != nullptr ? message : "";
    mk_rt_set_last_error(g_lastError.c_str());
}

// Directory part of a path, with the trailing separator, or "".
std::string directoryOf(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    if (slash == std::string::npos) return std::string();
    return path.substr(0, slash + 1);
}

std::string resolveUri(const std::string& base, const char* uri) {
    if (uri == nullptr) return std::string();
    std::string text(uri);
    // Percent-decoding of the URIs glTF writers produce (%20 and friends).
    std::string decoded;
    decoded.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int a = hex(text[i + 1]);
            const int b = hex(text[i + 2]);
            if (a >= 0 && b >= 0) {
                decoded.push_back(static_cast<char>(a * 16 + b));
                i += 2;
                continue;
            }
        }
        decoded.push_back(text[i]);
    }
    if (decoded.find("://") != std::string::npos) return decoded;
    if (decoded.size() > 1 && (decoded[0] == '\\' || decoded[0] == '/')) return decoded;
    if (decoded.size() > 1 && decoded[1] == ':') return decoded;
    return base + decoded;
}

// --- 4x4 matrices, row-major, row vectors, translation in row 3 --------------
// glTF stores its node matrices column-major for column vectors. Reading those
// 16 floats in order gives exactly the transposed matrix, which is what the
// row-vector convention of std.gfx3d wants, so a glTF matrix is copied as it is.
using Mat4 = float[16];

void matIdentity(Mat4 m) {
    for (int i = 0; i < 16; ++i) m[i] = 0.0f;
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

void matMultiply(const Mat4 a, const Mat4 b, Mat4 out) {
    Mat4 result;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a[r * 4 + k] * b[k * 4 + c];
            result[r * 4 + c] = sum;
        }
    }
    for (int i = 0; i < 16; ++i) out[i] = result[i];
}

// Row-vector local matrix of a glTF node: scale, then rotate, then translate.
void matFromTrs(const float t[3], const float q[4], const float s[3], Mat4 out) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;
    // Row-vector rotation = transpose of the column-vector one.
    out[0] = (1.0f - 2.0f * (yy + zz)) * s[0];
    out[1] = (2.0f * (xy + wz)) * s[0];
    out[2] = (2.0f * (xz - wy)) * s[0];
    out[3] = 0.0f;
    out[4] = (2.0f * (xy - wz)) * s[1];
    out[5] = (1.0f - 2.0f * (xx + zz)) * s[1];
    out[6] = (2.0f * (yz + wx)) * s[1];
    out[7] = 0.0f;
    out[8] = (2.0f * (xz + wy)) * s[2];
    out[9] = (2.0f * (yz - wx)) * s[2];
    out[10] = (1.0f - 2.0f * (xx + yy)) * s[2];
    out[11] = 0.0f;
    out[12] = t[0];
    out[13] = t[1];
    out[14] = t[2];
    out[15] = 1.0f;
}

// Splits a row-vector local matrix back into translation, rotation and scale, so
// a node that stores a matrix in the file can still be driven by a clip.
void decomposeTrs(const Mat4 m, float t[3], float q[4], float s[3]) {
    t[0] = m[12];
    t[1] = m[13];
    t[2] = m[14];
    s[0] = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    s[1] = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
    s[2] = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
    if (s[0] < 1e-12f) s[0] = 1.0f;
    if (s[1] < 1e-12f) s[1] = 1.0f;
    if (s[2] < 1e-12f) s[2] = 1.0f;
    // The matrix holds the transposed column-vector rotation scaled by the scale
    // of its row: r[i][j] = m[j * 4 + i] / s[j].
    float r[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i][j] = m[j * 4 + i] / s[j];
    }
    const float det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
                      r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                      r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (det < 0.0f) {  // a mirror: fold the flip into the first scale
        s[0] = -s[0];
        for (int j = 0; j < 3; ++j) r[0][j] = -r[0][j];
    }
    const float trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0.0f) {
        const float k = std::sqrt(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * k;
        q[0] = (r[2][1] - r[1][2]) / k;
        q[1] = (r[0][2] - r[2][0]) / k;
        q[2] = (r[1][0] - r[0][1]) / k;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float k = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q[3] = (r[2][1] - r[1][2]) / k;
        q[0] = 0.25f * k;
        q[1] = (r[0][1] + r[1][0]) / k;
        q[2] = (r[0][2] + r[2][0]) / k;
    } else if (r[1][1] > r[2][2]) {
        const float k = std::sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q[3] = (r[0][2] - r[2][0]) / k;
        q[0] = (r[0][1] + r[1][0]) / k;
        q[1] = 0.25f * k;
        q[2] = (r[1][2] + r[2][1]) / k;
    } else {
        const float k = std::sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q[3] = (r[1][0] - r[0][1]) / k;
        q[0] = (r[0][2] + r[2][0]) / k;
        q[1] = (r[1][2] + r[2][1]) / k;
        q[2] = 0.25f * k;
    }
    const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (length > 1e-12f) {
        for (int i = 0; i < 4; ++i) q[i] /= length;
    } else {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
    }
}

// Blends two rotations along the shortest arc and normalises the result.
void quatBlend(const float a[4], const float b[4], float alpha, float out[4]) {
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    float sign = 1.0f;
    if (dot < 0.0f) {
        sign = -1.0f;
        dot = -dot;
    }
    // Near opposite the arc is ambiguous; fall back to a straight lerp.
    float t = alpha;
    if (dot < 0.9995f) {
        const float theta = std::acos(dot < 1.0f ? dot : 1.0f);
        const float sinTheta = std::sin(theta);
        if (sinTheta > 1e-6f) {
            const float wa = std::sin((1.0f - alpha) * theta) / sinTheta;
            const float wb = std::sin(alpha * theta) / sinTheta;
            out[0] = wa * a[0] + wb * sign * b[0];
            out[1] = wa * a[1] + wb * sign * b[1];
            out[2] = wa * a[2] + wb * sign * b[2];
            out[3] = wa * a[3] + wb * sign * b[3];
            t = -1.0f;
        }
    }
    if (t >= 0.0f) {
        for (int i = 0; i < 4; ++i) out[i] = a[i] + (sign * b[i] - a[i]) * t;
    }
    const float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] +
                                   out[3] * out[3]);
    if (length > 1e-12f) {
        for (int i = 0; i < 4; ++i) out[i] /= length;
    } else {
        out[0] = out[1] = out[2] = 0.0f;
        out[3] = 1.0f;
    }
}

// --- the parsed model -------------------------------------------------------

// One image of the file: either a path on disk or the bytes stored in the file.
struct AssetImage {
    std::string name;
    std::string path;            // resolved path, "" when the image is embedded
    std::vector<uint8_t> bytes;  // embedded bytes, empty when the image is a file
    std::string mimeType;
};

struct AssetMesh {
    std::string name;
    std::vector<float> positions;  // 3 per vertex
    std::vector<float> normals;    // 3 per vertex
    std::vector<float> uvs;        // 2 per vertex
    std::vector<float> joints;     // 4 per vertex (empty when the mesh is not skinned)
    std::vector<float> weights;    // 4 per vertex
    std::vector<uint32_t> indices;
    int32_t material = -1;
    float bounds[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};  // min xyz, max xyz
};

struct AssetMaterial {
    std::string name;
    float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float metallic = 1.0f;
    float roughness = 1.0f;
    float emissive[3] = {0.0f, 0.0f, 0.0f};
    std::string baseColorTexture;
    std::string normalTexture;
    std::string metallicRoughnessTexture;
    std::string emissiveTexture;
    std::string occlusionTexture;
    int32_t baseColorImage = -1;
    int32_t normalImage = -1;
    int32_t metallicRoughnessImage = -1;
    int32_t emissiveImage = -1;
    int32_t occlusionImage = -1;
    int32_t alphaMode = 0;  // 0 opaque, 1 mask, 2 blend
    float alphaCutoff = 0.5f;
    int32_t doubleSided = 0;
};

struct AssetNode {
    std::string name;
    int32_t parent = -1;
    int32_t mesh = -1;           // first primitive of the node's mesh
    int32_t primitiveCount = 0;  // primitives that belong to the node
    int32_t skin = -1;
    Mat4 local;
    Mat4 world;
    // The rest pose of the node: what a clip that does not animate it keeps.
    float baseT[3] = {0.0f, 0.0f, 0.0f};
    float baseQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float baseS[3] = {1.0f, 1.0f, 1.0f};
    std::vector<int32_t> children;
};

// One channel of a clip: the node it drives, which part of the node (0
// translation, 1 rotation, 2 scale), how the keys are read and the keyframes.
struct AnimTrack {
    int32_t node = -1;
    int32_t path = 0;
    int32_t interpolation = 0;  // 0 linear, 1 step, 2 cubic spline
    std::vector<float> times;   // one per key
    std::vector<float> values;  // 3 or 4 per key (9 or 12 for a cubic spline key)
};

struct AssetAnimation {
    std::string name;
    float duration = 0.0f;
    int32_t channels = 0;
    int32_t samplers = 0;
    std::vector<AnimTrack> tracks;
};

struct AssetModel {
    std::string path;
    std::vector<AssetMesh> meshes;
    std::vector<AssetMaterial> materials;
    std::vector<AssetNode> nodes;
    std::vector<AssetImage> images;
    std::vector<AssetAnimation> animations;
    std::vector<int32_t> roots;
    std::vector<std::string> extensionsUsed;
    int32_t skinCount = 0;
    int32_t jointCount = 0;
    int32_t imageCount = 0;
    std::string generator;
};

// --- async load job ---------------------------------------------------------

enum class JobKind { Model = 0, Image = 1 };

struct AssetJob {
    JobKind kind = JobKind::Model;
    std::string path;
    std::atomic<int32_t> state{0};  // 0 pending, 1 ready, 2 failed
    std::thread worker;
    AssetModel* model = nullptr;
    uint8_t* pixels = nullptr;
    int32_t width = 0;
    int32_t height = 0;
    int32_t channels = 0;
    std::string error;
};

AssetModel* loadModelFile(const std::string& path, std::string& error);
uint8_t* loadImageFile(const std::string& path, int32_t& width, int32_t& height, int32_t& channels,
                       std::string& error);

// --- images -----------------------------------------------------------------

uint8_t* loadImageFile(const std::string& path, int32_t& width, int32_t& height, int32_t& channels,
                       std::string& error) {
    int w = 0, h = 0, c = 0;
    stbi_uc* pixels = stbi_load(path.c_str(), &w, &h, &c, 4);
    if (pixels == nullptr) {
        const char* why = stbi_failure_reason();
        error = "cannot decode image '" + path + "': " + (why != nullptr ? why : "unknown error");
        return nullptr;
    }
    if (w <= 0 || h <= 0) {
        stbi_image_free(pixels);
        error = "image '" + path + "' has no pixels";
        return nullptr;
    }
    width = w;
    height = h;
    channels = 4;
    return reinterpret_cast<uint8_t*>(pixels);
}

// --- glTF -------------------------------------------------------------------

const char* cgltfResultName(cgltf_result result) {
    switch (result) {
        case cgltf_result_success: return "success";
        case cgltf_result_data_too_short: return "the file is too short";
        case cgltf_result_unknown_format: return "unknown format (not glTF 2.0 or GLB)";
        case cgltf_result_invalid_json: return "invalid JSON";
        case cgltf_result_invalid_gltf: return "invalid glTF";
        case cgltf_result_invalid_options: return "invalid options";
        case cgltf_result_file_not_found: return "file not found";
        case cgltf_result_io_error: return "I/O error";
        case cgltf_result_out_of_memory: return "out of memory";
        case cgltf_result_legacy_gltf: return "legacy glTF 1.0 is not supported";
        default: return "unknown error";
    }
}

// Minimal base64 decoder for `data:` URIs in glTF images.
std::vector<uint8_t> decodeBase64(const std::string& text) {
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int values[256];
    for (int i = 0; i < 256; ++i) values[i] = -1;
    for (int i = 0; i < 64; ++i) values[static_cast<unsigned char>(table[i])] = i;
    std::vector<uint8_t> out;
    int accumulator = 0;
    int bits = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch == '=') break;
        const int value = values[ch];
        if (value < 0) continue;
        accumulator = (accumulator << 6) | value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((accumulator >> bits) & 0xFF));
        }
    }
    return out;
}

}  // namespace

namespace {

// Reads every float component of an accessor into `out` (count * components).
bool readFloats(const cgltf_accessor* accessor, cgltf_size components, std::vector<float>& out) {
    if (accessor == nullptr || accessor->count == 0) return false;
    out.resize(static_cast<size_t>(accessor->count) * components);
    for (cgltf_size i = 0; i < accessor->count; ++i) {
        if (cgltf_accessor_read_float(accessor, i, &out[static_cast<size_t>(i) * components],
                                      components) == 0) {
            return false;
        }
    }
    return true;
}

const cgltf_attribute* findAttribute(const cgltf_primitive* primitive, cgltf_attribute_type type) {
    for (cgltf_size i = 0; i < primitive->attributes_count; ++i) {
        if (primitive->attributes[i].type == type) return &primitive->attributes[i];
    }
    return nullptr;
}

int32_t imageIndexOf(const cgltf_texture_view& view, const cgltf_data* data) {
    if (!view.texture || view.texture->image == nullptr || data->images == nullptr) return -1;
    return static_cast<int32_t>(view.texture->image - data->images);
}

std::string texturePathOf(const cgltf_texture_view& view, const std::vector<AssetImage>& images,
                          const cgltf_data* data) {
    const int32_t index = imageIndexOf(view, data);
    if (index < 0 || static_cast<size_t>(index) >= images.size()) return std::string();
    return images[static_cast<size_t>(index)].path;
}

// Flat normals from the triangles of a mesh that has no NORMAL attribute.
void computeNormals(AssetMesh& mesh) {
    const size_t vertexCount = mesh.positions.size() / 3;
    mesh.normals.assign(vertexCount * 3, 0.0f);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        if (a >= vertexCount || b >= vertexCount || c >= vertexCount) continue;
        const float* pa = &mesh.positions[a * 3];
        const float* pb = &mesh.positions[b * 3];
        const float* pc = &mesh.positions[c * 3];
        const float ux = pb[0] - pa[0], uy = pb[1] - pa[1], uz = pb[2] - pa[2];
        const float vx = pc[0] - pa[0], vy = pc[1] - pa[1], vz = pc[2] - pa[2];
        const float nx = uy * vz - uz * vy;
        const float ny = uz * vx - ux * vz;
        const float nz = ux * vy - uy * vx;
        for (uint32_t index : {a, b, c}) {
            mesh.normals[index * 3 + 0] += nx;
            mesh.normals[index * 3 + 1] += ny;
            mesh.normals[index * 3 + 2] += nz;
        }
    }
    for (size_t i = 0; i < vertexCount; ++i) {
        float* n = &mesh.normals[i * 3];
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (length > 1e-12f) {
            n[0] /= length;
            n[1] /= length;
            n[2] /= length;
        } else {
            n[0] = 0.0f;
            n[1] = 1.0f;
            n[2] = 0.0f;
        }
    }
}

void computeBounds(AssetMesh& mesh) {
    if (mesh.positions.empty()) {
        for (int i = 0; i < 6; ++i) mesh.bounds[i] = 0.0f;
        return;
    }
    for (int axis = 0; axis < 3; ++axis) {
        mesh.bounds[axis] = mesh.positions[static_cast<size_t>(axis)];
        mesh.bounds[3 + axis] = mesh.positions[static_cast<size_t>(axis)];
    }
    for (size_t i = 0; i + 2 < mesh.positions.size(); i += 3) {
        for (int axis = 0; axis < 3; ++axis) {
            const float value = mesh.positions[i + static_cast<size_t>(axis)];
            if (value < mesh.bounds[axis]) mesh.bounds[axis] = value;
            if (value > mesh.bounds[3 + axis]) mesh.bounds[3 + axis] = value;
        }
    }
}

void computeWorldMatrices(AssetModel& model) {
    std::vector<int32_t> stack;
    std::vector<int32_t> visited(model.nodes.size(), 0);
    for (int32_t root : model.roots) {
        if (root < 0 || static_cast<size_t>(root) >= model.nodes.size()) continue;
        stack.push_back(root);
        while (!stack.empty()) {
            const int32_t index = stack.back();
            stack.pop_back();
            if (index < 0 || static_cast<size_t>(index) >= model.nodes.size()) continue;
            if (visited[static_cast<size_t>(index)] != 0) continue;
            visited[static_cast<size_t>(index)] = 1;
            AssetNode& node = model.nodes[static_cast<size_t>(index)];
            if (node.parent >= 0 && static_cast<size_t>(node.parent) < model.nodes.size()) {
                matMultiply(node.local, model.nodes[static_cast<size_t>(node.parent)].world,
                            node.world);
            } else {
                for (int i = 0; i < 16; ++i) node.world[i] = node.local[i];
            }
            for (int32_t child : node.children) stack.push_back(child);
        }
    }
    // A node that no scene mentions keeps its local matrix as its world matrix.
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        if (visited[i] == 0) {
            for (int k = 0; k < 16; ++k) model.nodes[i].world[k] = model.nodes[i].local[k];
        }
    }
}

AssetModel* loadModelFile(const std::string& path, std::string& error) {
    cgltf_options options{};
    cgltf_data* data = nullptr;
    cgltf_result result = cgltf_parse_file(&options, path.c_str(), &data);
    if (result != cgltf_result_success) {
        error = "cannot read '" + path + "': " + cgltfResultName(result);
        return nullptr;
    }
    result = cgltf_load_buffers(&options, data, path.c_str());
    if (result != cgltf_result_success) {
        error = "cannot load the buffers of '" + path + "': " + cgltfResultName(result);
        cgltf_free(data);
        return nullptr;
    }
    if (cgltf_validate(data) != cgltf_result_success) {
        error = "'" + path + "' is not a valid glTF 2.0 file";
        cgltf_free(data);
        return nullptr;
    }

    AssetModel* model = new AssetModel();
    model->path = path;
    const std::string base = directoryOf(path);
    if (data->asset.generator != nullptr) model->generator = data->asset.generator;

    // Images: a path next to the model, or bytes inside the file.
    for (cgltf_size i = 0; i < data->images_count; ++i) {
        const cgltf_image& source = data->images[i];
        AssetImage image;
        if (source.name != nullptr) image.name = source.name;
        if (source.mime_type != nullptr) image.mimeType = source.mime_type;
        if (source.buffer_view != nullptr && source.buffer_view->buffer != nullptr &&
            source.buffer_view->buffer->data != nullptr) {
            const uint8_t* start = static_cast<const uint8_t*>(source.buffer_view->buffer->data) +
                                   source.buffer_view->offset;
            image.bytes.assign(start, start + source.buffer_view->size);
        } else if (source.uri != nullptr) {
            const std::string uri(source.uri);
            if (uri.rfind("data:", 0) == 0) {
                const size_t comma = uri.find(',');
                if (comma != std::string::npos) {
                    image.bytes = decodeBase64(uri.substr(comma + 1));
                }
            } else {
                image.path = resolveUri(base, source.uri);
            }
        }
        model->images.push_back(std::move(image));
    }
    model->imageCount = static_cast<int32_t>(model->images.size());

    // Materials.
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material& source = data->materials[i];
        AssetMaterial material;
        if (source.name != nullptr) material.name = source.name;
        const cgltf_pbr_metallic_roughness& pbr = source.pbr_metallic_roughness;
        for (int k = 0; k < 4; ++k) material.baseColor[k] = pbr.base_color_factor[k];
        material.metallic = pbr.metallic_factor;
        material.roughness = pbr.roughness_factor;
        for (int k = 0; k < 3; ++k) material.emissive[k] = source.emissive_factor[k];
        material.baseColorImage = imageIndexOf(pbr.base_color_texture, data);
        material.normalImage = imageIndexOf(source.normal_texture, data);
        material.metallicRoughnessImage = imageIndexOf(pbr.metallic_roughness_texture, data);
        material.emissiveImage = imageIndexOf(source.emissive_texture, data);
        material.occlusionImage = imageIndexOf(source.occlusion_texture, data);
        material.baseColorTexture = texturePathOf(pbr.base_color_texture, model->images, data);
        material.normalTexture = texturePathOf(source.normal_texture, model->images, data);
        material.metallicRoughnessTexture =
            texturePathOf(pbr.metallic_roughness_texture, model->images, data);
        material.emissiveTexture = texturePathOf(source.emissive_texture, model->images, data);
        material.occlusionTexture = texturePathOf(source.occlusion_texture, model->images, data);
        if (source.alpha_mode == cgltf_alpha_mode_mask) material.alphaMode = 1;
        else if (source.alpha_mode == cgltf_alpha_mode_blend) material.alphaMode = 2;
        material.alphaCutoff = source.alpha_cutoff;
        material.doubleSided = source.double_sided != 0 ? 1 : 0;
        model->materials.push_back(std::move(material));
    }

    // Meshes: one entry per primitive, so a material never spans two draws.
    std::vector<int32_t> meshStart(data->meshes_count, -1);
    std::vector<int32_t> meshPrimitives(data->meshes_count, 0);
    for (cgltf_size m = 0; m < data->meshes_count; ++m) {
        const cgltf_mesh& sourceMesh = data->meshes[m];
        meshStart[m] = static_cast<int32_t>(model->meshes.size());
        for (cgltf_size p = 0; p < sourceMesh.primitives_count; ++p) {
            const cgltf_primitive& primitive = sourceMesh.primitives[p];
            if (primitive.type != cgltf_primitive_type_triangles) continue;
            const cgltf_attribute* positions =
                findAttribute(&primitive, cgltf_attribute_type_position);
            if (positions == nullptr || positions->data == nullptr) continue;
            AssetMesh mesh;
            if (sourceMesh.name != nullptr) mesh.name = sourceMesh.name;
            if (sourceMesh.primitives_count > 1) {
                mesh.name += "." + std::to_string(static_cast<int>(p));
            }
            if (!readFloats(positions->data, 3, mesh.positions)) continue;
            const size_t vertexCount = mesh.positions.size() / 3;
            const cgltf_attribute* normals = findAttribute(&primitive, cgltf_attribute_type_normal);
            if (normals != nullptr && normals->data != nullptr &&
                normals->data->count == positions->data->count) {
                readFloats(normals->data, 3, mesh.normals);
            }
            const cgltf_attribute* uvs = findAttribute(&primitive, cgltf_attribute_type_texcoord);
            if (uvs != nullptr && uvs->data != nullptr &&
                uvs->data->count == positions->data->count) {
                readFloats(uvs->data, 2, mesh.uvs);
            }
            if (primitive.indices != nullptr) {
                mesh.indices.reserve(static_cast<size_t>(primitive.indices->count));
                for (cgltf_size k = 0; k < primitive.indices->count; ++k) {
                    mesh.indices.push_back(
                        static_cast<uint32_t>(cgltf_accessor_read_index(primitive.indices, k)));
                }
            } else {
                mesh.indices.reserve(vertexCount);
                for (size_t k = 0; k < vertexCount; ++k) {
                    mesh.indices.push_back(static_cast<uint32_t>(k));
                }
            }
            const cgltf_attribute* joints = findAttribute(&primitive, cgltf_attribute_type_joints);
            const cgltf_attribute* weights =
                findAttribute(&primitive, cgltf_attribute_type_weights);
            if (joints != nullptr && weights != nullptr && joints->data != nullptr &&
                weights->data != nullptr && joints->data->count == positions->data->count &&
                weights->data->count == positions->data->count) {
                readFloats(joints->data, 4, mesh.joints);
                readFloats(weights->data, 4, mesh.weights);
            }
            mesh.material = primitive.material != nullptr
                                ? static_cast<int32_t>(primitive.material - data->materials)
                                : -1;
            if (mesh.normals.size() != vertexCount * 3) computeNormals(mesh);
            if (mesh.uvs.size() != vertexCount * 2) mesh.uvs.assign(vertexCount * 2, 0.0f);
            computeBounds(mesh);
            model->meshes.push_back(std::move(mesh));
            meshPrimitives[m] += 1;
        }
    }

    // Nodes.
    model->nodes.resize(data->nodes_count);
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& source = data->nodes[i];
        AssetNode& node = model->nodes[i];
        if (source.name != nullptr) node.name = source.name;
        if (source.has_matrix) {
            for (int k = 0; k < 16; ++k) node.local[k] = source.matrix[k];
            decomposeTrs(node.local, node.baseT, node.baseQ, node.baseS);
        } else {
            const float t[3] = {source.has_translation ? source.translation[0] : 0.0f,
                                source.has_translation ? source.translation[1] : 0.0f,
                                source.has_translation ? source.translation[2] : 0.0f};
            const float q[4] = {source.has_rotation ? source.rotation[0] : 0.0f,
                                source.has_rotation ? source.rotation[1] : 0.0f,
                                source.has_rotation ? source.rotation[2] : 0.0f,
                                source.has_rotation ? source.rotation[3] : 1.0f};
            const float s[3] = {source.has_scale ? source.scale[0] : 1.0f,
                                source.has_scale ? source.scale[1] : 1.0f,
                                source.has_scale ? source.scale[2] : 1.0f};
            matFromTrs(t, q, s, node.local);
            for (int k = 0; k < 3; ++k) {
                node.baseT[k] = t[k];
                node.baseS[k] = s[k];
            }
            const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (length > 1e-12f) {
                for (int k = 0; k < 4; ++k) node.baseQ[k] = q[k] / length;
            }
        }
        if (source.mesh != nullptr) {
            const int32_t meshIndex = static_cast<int32_t>(source.mesh - data->meshes);
            node.mesh = meshStart[static_cast<size_t>(meshIndex)];
            node.primitiveCount = meshPrimitives[static_cast<size_t>(meshIndex)];
        }
        if (source.skin != nullptr) node.skin = static_cast<int32_t>(source.skin - data->skins);
        for (cgltf_size c = 0; c < source.children_count; ++c) {
            const int32_t child = static_cast<int32_t>(source.children[c] - data->nodes);
            node.children.push_back(child);
            model->nodes[static_cast<size_t>(child)].parent = static_cast<int32_t>(i);
        }
    }
    if (data->scene != nullptr) {
        for (cgltf_size i = 0; i < data->scene->nodes_count; ++i) {
            model->roots.push_back(static_cast<int32_t>(data->scene->nodes[i] - data->nodes));
        }
    } else {
        for (cgltf_size i = 0; i < data->nodes_count; ++i) {
            if (model->nodes[i].parent < 0) model->roots.push_back(static_cast<int32_t>(i));
        }
    }
    computeWorldMatrices(*model);

    // Animations: name, channel count, the length of the longest sampler input
    // and the keyframes of every channel that drives a node transform.
    for (cgltf_size i = 0; i < data->animations_count; ++i) {
        const cgltf_animation& source = data->animations[i];
        AssetAnimation animation;
        if (source.name != nullptr) animation.name = source.name;
        animation.channels = static_cast<int32_t>(source.channels_count);
        animation.samplers = static_cast<int32_t>(source.samplers_count);
        for (cgltf_size s = 0; s < source.samplers_count; ++s) {
            const cgltf_accessor* input = source.samplers[s].input;
            if (input != nullptr && input->has_max && input->count > 0) {
                const float last = static_cast<float>(input->max[0]);
                if (last > animation.duration) animation.duration = last;
            }
        }
        for (cgltf_size c = 0; c < source.channels_count; ++c) {
            const cgltf_animation_channel& channel = source.channels[c];
            if (channel.sampler == nullptr || channel.target_node == nullptr) continue;
            AnimTrack track;
            if (channel.target_path == cgltf_animation_path_type_translation) {
                track.path = 0;
            } else if (channel.target_path == cgltf_animation_path_type_rotation) {
                track.path = 1;
            } else if (channel.target_path == cgltf_animation_path_type_scale) {
                track.path = 2;
            } else {
                continue;  // morph target weights: std.gfx3d has no morph targets
            }
            if (channel.sampler->interpolation == cgltf_interpolation_type_step) {
                track.interpolation = 1;
            } else if (channel.sampler->interpolation == cgltf_interpolation_type_cubic_spline) {
                track.interpolation = 2;
            } else {
                track.interpolation = 0;
            }
            const cgltf_size components = track.path == 1 ? 4 : 3;
            if (!readFloats(channel.sampler->input, 1, track.times)) continue;
            if (!readFloats(channel.sampler->output, components, track.values)) continue;
            // A cubic spline stores an in-tangent, the value and an out-tangent
            // per key; the value of the last key has to exist as well.
            const cgltf_size perKey =
                track.interpolation == 2 ? 3 : 1;
            if (track.values.size() < track.times.size() * static_cast<size_t>(components * perKey)) {
                continue;
            }
            track.node = static_cast<int32_t>(channel.target_node - data->nodes);
            animation.tracks.push_back(std::move(track));
        }
        model->animations.push_back(std::move(animation));
    }
    for (cgltf_size i = 0; i < data->extensions_used_count; ++i) {
        if (data->extensions_used[i] != nullptr) {
            model->extensionsUsed.emplace_back(data->extensions_used[i]);
        }
    }
    model->skinCount = static_cast<int32_t>(data->skins_count);
    int32_t joints = 0;
    for (cgltf_size i = 0; i < data->skins_count; ++i) {
        joints += static_cast<int32_t>(data->skins[i].joints_count);
    }
    model->jointCount = joints;

    cgltf_free(data);
    return model;
}

}  // namespace

// --- animation playback -----------------------------------------------------
//
// A pose is ten floats per node - translation (3), rotation (4), scale (3) -
// and is turned into one local matrix per node and then into the world matrix
// of every node. A player keeps the pose of the clip it plays, the pose it is
// fading out of and the matrices of the mix, so a transition between two clips
// costs one extra pose sample per frame.

namespace {

const size_t kPoseStride = 10;

// The pose a clip that animates nothing would show: the rest pose of the file.
void poseBind(const AssetModel& model, std::vector<float>& pose) {
    pose.assign(model.nodes.size() * kPoseStride, 0.0f);
    for (size_t i = 0; i < model.nodes.size(); ++i) {
        float* p = &pose[i * kPoseStride];
        const AssetNode& node = model.nodes[i];
        for (int k = 0; k < 3; ++k) p[k] = node.baseT[k];
        for (int k = 0; k < 4; ++k) p[3 + k] = node.baseQ[k];
        for (int k = 0; k < 3; ++k) p[7 + k] = node.baseS[k];
    }
}

// Samples one channel at `time` and writes it into the pose of its node.
void poseSampleTrack(const AnimTrack& track, float time, std::vector<float>& pose) {
    if (track.node < 0 || track.path < 0 || track.path > 2) return;
    if (static_cast<size_t>(track.node) * kPoseStride + kPoseStride > pose.size()) return;
    if (track.times.empty()) return;
    const size_t components = track.path == 1 ? 4 : 3;
    const size_t keys = track.times.size();
    const size_t perKey = track.interpolation == 2 ? 3 : 1;
    if (track.values.size() < keys * components * perKey) return;

    float t = time;
    if (t < track.times.front()) t = track.times.front();
    if (t > track.times.back()) t = track.times.back();
    size_t key = 0;
    if (keys > 1) {
        size_t lo = 0, hi = keys - 1;
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) / 2;
            if (track.times[mid] <= t) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        key = lo;
    }
    const size_t next = key + 1 < keys ? key + 1 : key;
    const float t0 = track.times[key];
    const float t1 = track.times[next];
    const float span = t1 - t0;
    const float u = span > 1e-9f ? (t - t0) / span : 0.0f;

    float value[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (track.interpolation == 1 || next == key) {
        // STEP, or the last key of the clip.
        for (size_t c = 0; c < components; ++c) {
            value[c] = track.values[key * components + c];
        }
    } else if (track.interpolation == 2) {
        // CUBICSPLINE: in-tangent, value, out-tangent for every key.
        const size_t base0 = key * 3 * components;
        const size_t base1 = next * 3 * components;
        const float u2 = u * u;
        const float u3 = u2 * u;
        const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
        const float h10 = u3 - 2.0f * u2 + u;
        const float h01 = -2.0f * u3 + 3.0f * u2;
        const float h11 = u3 - u2;
        for (size_t c = 0; c < components; ++c) {
            value[c] = h00 * track.values[base0 + components + c] +
                       h10 * span * track.values[base0 + 2 * components + c] +
                       h01 * track.values[base1 + components + c] +
                       h11 * span * track.values[base1 + c];
        }
    } else {
        for (size_t c = 0; c < components; ++c) {
            const float a = track.values[key * components + c];
            const float b = track.values[next * components + c];
            value[c] = a + (b - a) * u;
        }
    }

    float* p = &pose[static_cast<size_t>(track.node) * kPoseStride];
    if (track.path == 0) {
        for (int c = 0; c < 3; ++c) p[c] = value[c];
    } else if (track.path == 1) {
        const float length = std::sqrt(value[0] * value[0] + value[1] * value[1] +
                                       value[2] * value[2] + value[3] * value[3]);
        if (length > 1e-12f) {
            for (int c = 0; c < 4; ++c) p[3 + c] = value[c] / length;
        } else {
            p[3] = p[4] = p[5] = 0.0f;
            p[6] = 1.0f;
        }
    } else {
        for (int c = 0; c < 3; ++c) p[7 + c] = value[c];
    }
}

// The pose of one clip at `time`: the rest pose with the clip's channels on top.
void poseClip(const AssetModel& model, int32_t clip, float time, std::vector<float>& pose) {
    poseBind(model, pose);
    if (clip < 0 || static_cast<size_t>(clip) >= model.animations.size()) return;
    for (const AnimTrack& track : model.animations[static_cast<size_t>(clip)].tracks) {
        poseSampleTrack(track, time, pose);
    }
}

// Blends two poses: `alpha` 0 is `a`, 1 is `b`. Translations and scales are
// mixed linearly, rotations along the shortest arc.
void poseBlend(const std::vector<float>& a, const std::vector<float>& b, float alpha,
               std::vector<float>& out) {
    const size_t count = a.size() < b.size() ? a.size() : b.size();
    const size_t nodes = count / kPoseStride;
    out.assign(nodes * kPoseStride, 0.0f);
    for (size_t i = 0; i < nodes; ++i) {
        const float* pa = &a[i * kPoseStride];
        const float* pb = &b[i * kPoseStride];
        float* po = &out[i * kPoseStride];
        for (int k = 0; k < 3; ++k) po[k] = pa[k] + (pb[k] - pa[k]) * alpha;
        for (int k = 0; k < 3; ++k) po[7 + k] = pa[7 + k] + (pb[7 + k] - pa[7 + k]) * alpha;
        quatBlend(&pa[3], &pb[3], alpha, &po[3]);
    }
}

// The world matrix of every node for a pose, in the same row-major layout
// `mk_assets_model_node_world` reports (translation in row 3).
void poseMatrices(const AssetModel& model, const std::vector<float>& pose,
                  std::vector<float>& world) {
    const size_t count = model.nodes.size();
    world.assign(count * 16, 0.0f);
    if (pose.size() < count * kPoseStride) return;
    std::vector<float> local(count * 16, 0.0f);
    for (size_t i = 0; i < count; ++i) {
        const float* p = &pose[i * kPoseStride];
        matFromTrs(p, p + 3, p + 7, &local[i * 16]);
    }
    std::vector<int32_t> stack;
    std::vector<uint8_t> visited(count, 0);
    for (int32_t root : model.roots) {
        stack.push_back(root);
        while (!stack.empty()) {
            const int32_t index = stack.back();
            stack.pop_back();
            if (index < 0 || static_cast<size_t>(index) >= count) continue;
            if (visited[static_cast<size_t>(index)] != 0) continue;
            visited[static_cast<size_t>(index)] = 1;
            float* out = &world[static_cast<size_t>(index) * 16];
            const float* mine = &local[static_cast<size_t>(index) * 16];
            const int32_t parent = model.nodes[static_cast<size_t>(index)].parent;
            if (parent >= 0 && static_cast<size_t>(parent) < count) {
                matMultiply(mine, &world[static_cast<size_t>(parent) * 16], out);
            } else {
                for (int k = 0; k < 16; ++k) out[k] = mine[k];
            }
            for (int32_t child : model.nodes[static_cast<size_t>(index)].children) {
                stack.push_back(child);
            }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (visited[i] == 0) {
            for (int k = 0; k < 16; ++k) world[i * 16 + k] = local[i * 16 + k];
        }
    }
}

float clipDurationOf(const AssetModel& model, int32_t clip) {
    if (clip < 0 || static_cast<size_t>(clip) >= model.animations.size()) return 0.0f;
    return model.animations[static_cast<size_t>(clip)].duration;
}

// Wraps a clip time into its length when the player loops.
float wrapTime(float time, float duration, bool looping) {
    if (duration <= 0.0f) return 0.0f;
    if (!looping) {
        if (time < 0.0f) return 0.0f;
        if (time > duration) return duration;
        return time;
    }
    float wrapped = std::fmod(time, duration);
    if (wrapped < 0.0f) wrapped += duration;
    return wrapped;
}

// One playing model: the clip, the clip it is fading out of, the two clocks and
// the poses and matrices of the last evaluation.
struct AssetAnimPlayer {
    const AssetModel* model = nullptr;
    int32_t clip = -1;
    int32_t fromClip = -1;
    float time = 0.0f;
    float fromTime = 0.0f;
    float speed = 1.0f;
    bool looping = true;
    float blend = 0.0f;    // length of the running cross-fade in seconds
    float blended = 0.0f;  // how much of it has run
    std::vector<float> pose;
    std::vector<float> fromPose;
    std::vector<float> mixed;
    std::vector<float> world;
};

bool playerBlending(const AssetAnimPlayer& player) {
    return player.blend > 0.0f && player.blended < player.blend && player.fromClip >= 0;
}

void playerEvaluate(AssetAnimPlayer& player) {
    if (player.model == nullptr) return;
    const AssetModel& model = *player.model;
    poseClip(model, player.clip, player.time, player.pose);
    if (playerBlending(player)) {
        poseClip(model, player.fromClip, player.fromTime, player.fromPose);
        float alpha = player.blended / player.blend;
        if (alpha < 0.0f) alpha = 0.0f;
        if (alpha > 1.0f) alpha = 1.0f;
        poseBlend(player.fromPose, player.pose, alpha, player.mixed);
        poseMatrices(model, player.mixed, player.world);
    } else {
        poseMatrices(model, player.pose, player.world);
    }
}


}  // namespace

// --- the C ABI --------------------------------------------------------------

extern "C" {

// The message of the last failed call ("" after a success).
void mk_assets_last_error(void* out) {
    if (out != nullptr) *static_cast<std::string*>(out) = g_lastError;
}

// --- images -----------------------------------------------------------------

// Decodes an image file to RGBA8 (`width * height * 4` bytes). Returns the
// pixels (free with mk_assets_image_free) or null; `channels` is always 4.
void* mk_assets_image_load(const char* path, int32_t* width, int32_t* height, int32_t* channels) {
    if (path == nullptr || *path == '\0') {
        setError("image path is empty");
        return nullptr;
    }
    std::string error;
    int32_t w = 0, h = 0, c = 0;
    uint8_t* pixels = loadImageFile(path, w, h, c, error);
    if (pixels == nullptr) {
        setError(error.c_str());
        return nullptr;
    }
    if (width != nullptr) *width = w;
    if (height != nullptr) *height = h;
    if (channels != nullptr) *channels = c;
    g_lastError.clear();
    return pixels;
}

// Decodes an image held in memory (the bytes of a PNG inside a zip, an
// embedded glTF image, a downloaded file).
void* mk_assets_image_decode(const void* data_in, int32_t size, int32_t* width, int32_t* height,
                             int32_t* channels) {
    const uint8_t* data = static_cast<const uint8_t*>(data_in);
    if (data == nullptr || size <= 0) {
        setError("no image bytes to decode");
        return nullptr;
    }
    int w = 0, h = 0, c = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, size, &w, &h, &c, 4);
    if (pixels == nullptr) {
        const char* why = stbi_failure_reason();
        setError(why != nullptr ? why : "cannot decode the image");
        return nullptr;
    }
    if (width != nullptr) *width = w;
    if (height != nullptr) *height = h;
    if (channels != nullptr) *channels = 4;
    g_lastError.clear();
    return pixels;
}

// Only the size of an image, without decoding the pixels.
int32_t mk_assets_image_info(const char* path, int32_t* width, int32_t* height, int32_t* channels) {
    if (path == nullptr || *path == '\0') return 0;
    int w = 0, h = 0, c = 0;
    if (stbi_info(path, &w, &h, &c) == 0) {
        const char* why = stbi_failure_reason();
        setError(why != nullptr ? why : "not an image");
        return 0;
    }
    if (width != nullptr) *width = w;
    if (height != nullptr) *height = h;
    if (channels != nullptr) *channels = c;
    g_lastError.clear();
    return 1;
}

void mk_assets_image_free(void* pixels) {
    if (pixels != nullptr) stbi_image_free(pixels);
}

// One pixel of an RGBA8 buffer as 0xAARRGGBB (the packing std.gfx3d uses), or
// -1 when (x, y) is outside the image.
int64_t mk_assets_image_pixel(const void* pixels_in, int32_t width, int32_t height, int32_t x,
                              int32_t y) {
    const uint8_t* pixels = static_cast<const uint8_t*>(pixels_in);
    if (pixels == nullptr || x < 0 || y < 0 || x >= width || y >= height) return -1;
    const uint8_t* p = pixels + (static_cast<size_t>(y) * width + x) * 4;
    return (static_cast<int64_t>(p[3]) << 24) | (static_cast<int64_t>(p[0]) << 16) |
           (static_cast<int64_t>(p[1]) << 8) | static_cast<int64_t>(p[2]);
}

// Fills an RGBA8 buffer with one 0xAARRGGBB colour.
void mk_assets_image_fill(void* pixels_in, int32_t width, int32_t height, int32_t argb) {
    uint8_t* pixels = static_cast<uint8_t*>(pixels_in);
    if (pixels == nullptr || width <= 0 || height <= 0) return;
    const uint8_t a = static_cast<uint8_t>((argb >> 24) & 0xFF);
    const uint8_t r = static_cast<uint8_t>((argb >> 16) & 0xFF);
    const uint8_t g = static_cast<uint8_t>((argb >> 8) & 0xFF);
    const uint8_t b = static_cast<uint8_t>(argb & 0xFF);
    const size_t count = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < count; ++i) {
        pixels[i * 4 + 0] = r;
        pixels[i * 4 + 1] = g;
        pixels[i * 4 + 2] = b;
        pixels[i * 4 + 3] = a;
    }
}

// Writes an RGBA8 buffer as a PNG file (stb_image_write is part of the runtime
// for screenshots and generated textures).
int32_t mk_assets_image_save_png(const char* path, int32_t width, int32_t height,
                                 const void* rgba_in) {
    const uint8_t* rgba = static_cast<const uint8_t*>(rgba_in);
    if (path == nullptr || *path == '\0' || rgba == nullptr || width <= 0 || height <= 0) {
        setError("image_save_png needs a path, a size and pixels");
        return 0;
    }
    if (stbi_write_png(path, width, height, 4, rgba, width * 4) == 0) {
        setError("cannot write the PNG file");
        return 0;
    }
    g_lastError.clear();
    return 1;
}

// --- models -----------------------------------------------------------------

void* mk_assets_model_load(const char* path) {
    if (path == nullptr || *path == '\0') {
        setError("model path is empty");
        return nullptr;
    }
    std::string error;
    AssetModel* model = loadModelFile(path, error);
    if (model == nullptr) {
        setError(error.c_str());
        return nullptr;
    }
    g_lastError.clear();
    return model;
}

void mk_assets_model_free(void* handle) {
    delete static_cast<AssetModel*>(handle);
}

int32_t mk_assets_model_mesh_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->meshes.size()) : 0;
}

const AssetMesh* meshAt(void* handle, int32_t index) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || index < 0 || static_cast<size_t>(index) >= model->meshes.size()) {
        return nullptr;
    }
    return &model->meshes[static_cast<size_t>(index)];
}

const AssetMaterial* materialAt(void* handle, int32_t index) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || index < 0 || static_cast<size_t>(index) >= model->materials.size()) {
        return nullptr;
    }
    return &model->materials[static_cast<size_t>(index)];
}

const AssetNode* nodeAt(void* handle, int32_t index) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || index < 0 || static_cast<size_t>(index) >= model->nodes.size()) {
        return nullptr;
    }
    return &model->nodes[static_cast<size_t>(index)];
}

const AssetAnimation* animationAt(void* handle, int32_t index) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || index < 0 ||
        static_cast<size_t>(index) >= model->animations.size()) {
        return nullptr;
    }
    return &model->animations[static_cast<size_t>(index)];
}

const AssetImage* imageAt(void* handle, int32_t index) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || index < 0 || static_cast<size_t>(index) >= model->images.size()) {
        return nullptr;
    }
    return &model->images[static_cast<size_t>(index)];
}

void mk_assets_model_mesh_name(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetMesh* mesh = meshAt(handle, index);
    *static_cast<std::string*>(out) = mesh != nullptr ? mesh->name : std::string();
}

int32_t mk_assets_model_mesh_vertices(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr ? static_cast<int32_t>(mesh->positions.size() / 3) : 0;
}

int32_t mk_assets_model_mesh_indices(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr ? static_cast<int32_t>(mesh->indices.size()) : 0;
}

int32_t mk_assets_model_mesh_material(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr ? mesh->material : -1;
}

float* mk_assets_model_mesh_positions(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->positions.empty() ? const_cast<float*>(mesh->positions.data()) : nullptr;
}

float* mk_assets_model_mesh_normals(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->normals.empty() ? const_cast<float*>(mesh->normals.data()) : nullptr;
}

float* mk_assets_model_mesh_uvs(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->uvs.empty() ? const_cast<float*>(mesh->uvs.data()) : nullptr;
}

uint32_t* mk_assets_model_mesh_index_data(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->indices.empty() ? const_cast<uint32_t*>(mesh->indices.data()) : nullptr;
}

void mk_assets_model_mesh_bounds(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetMesh* mesh = meshAt(handle, index);
    for (int i = 0; i < 6; ++i) out[i] = mesh != nullptr ? mesh->bounds[i] : 0.0f;
}

int32_t mk_assets_model_mesh_skinned(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->joints.empty() && !mesh->weights.empty() ? 1 : 0;
}

float* mk_assets_model_mesh_joints(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->joints.empty() ? const_cast<float*>(mesh->joints.data()) : nullptr;
}

float* mk_assets_model_mesh_weights(void* handle, int32_t index) {
    const AssetMesh* mesh = meshAt(handle, index);
    return mesh != nullptr && !mesh->weights.empty() ? const_cast<float*>(mesh->weights.data()) : nullptr;
}

int32_t mk_assets_model_material_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->materials.size()) : 0;
}

void mk_assets_model_material_name(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetMaterial* material = materialAt(handle, index);
    *static_cast<std::string*>(out) = material != nullptr ? material->name : std::string();
}

void mk_assets_model_material_color(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetMaterial* material = materialAt(handle, index);
    for (int i = 0; i < 4; ++i) out[i] = material != nullptr ? material->baseColor[i] : 0.0f;
}

// metallic in out[0], roughness in out[1].
void mk_assets_model_material_pbr(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetMaterial* material = materialAt(handle, index);
    out[0] = material != nullptr ? material->metallic : 0.0f;
    out[1] = material != nullptr ? material->roughness : 0.0f;
}

void mk_assets_model_material_emissive(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetMaterial* material = materialAt(handle, index);
    for (int i = 0; i < 3; ++i) out[i] = material != nullptr ? material->emissive[i] : 0.0f;
}

// --- scalar accessors -------------------------------------------------------
// MKOD 1.0.7: the native backend has no fixed-size arrays (`[T; N]` is a dynamic
// array there and indexing it panics), so std.assets reads the small value sets
// one component at a time instead of filling a `[f32; N]`.

float mk_assets_model_material_color_at(void* handle, int32_t index, int32_t channel) {
    const AssetMaterial* material = materialAt(handle, index);
    if (material == nullptr || channel < 0 || channel > 3) return 0.0f;
    return material->baseColor[channel];
}

float mk_assets_model_material_pbr_at(void* handle, int32_t index, int32_t channel) {
    const AssetMaterial* material = materialAt(handle, index);
    if (material == nullptr) return 0.0f;
    return channel == 0 ? material->metallic : material->roughness;
}

float mk_assets_model_material_emissive_at(void* handle, int32_t index, int32_t channel) {
    const AssetMaterial* material = materialAt(handle, index);
    if (material == nullptr || channel < 0 || channel > 2) return 0.0f;
    return material->emissive[channel];
}

float mk_assets_model_mesh_bounds_at(void* handle, int32_t index, int32_t slot) {
    const AssetMesh* mesh = meshAt(handle, index);
    if (mesh == nullptr || slot < 0 || slot > 5) return 0.0f;
    return mesh->bounds[slot];
}

float mk_assets_model_node_local_at(void* handle, int32_t index, int32_t slot) {
    const AssetNode* node = nodeAt(handle, index);
    if (node == nullptr || slot < 0 || slot > 15) return 0.0f;
    return node->local[slot];
}

float mk_assets_model_node_world_at(void* handle, int32_t index, int32_t slot) {
    const AssetNode* node = nodeAt(handle, index);
    if (node == nullptr || slot < 0 || slot > 15) return 0.0f;
    return node->world[slot];
}

// kind: 0 base colour, 1 normal, 2 metallic-roughness, 3 emissive, 4 occlusion.
void mk_assets_model_material_texture(void* handle, int32_t index, int32_t kind, void* out) {
    if (out == nullptr) return;
    const AssetMaterial* material = materialAt(handle, index);
    std::string* text = static_cast<std::string*>(out);
    if (material == nullptr) {
        text->clear();
        return;
    }
    switch (kind) {
        case 0: *text = material->baseColorTexture; break;
        case 1: *text = material->normalTexture; break;
        case 2: *text = material->metallicRoughnessTexture; break;
        case 3: *text = material->emissiveTexture; break;
        case 4: *text = material->occlusionTexture; break;
        default: text->clear(); break;
    }
}

int32_t mk_assets_model_material_image(void* handle, int32_t index, int32_t kind) {
    const AssetMaterial* material = materialAt(handle, index);
    if (material == nullptr) return -1;
    switch (kind) {
        case 0: return material->baseColorImage;
        case 1: return material->normalImage;
        case 2: return material->metallicRoughnessImage;
        case 3: return material->emissiveImage;
        case 4: return material->occlusionImage;
        default: return -1;
    }
}

int32_t mk_assets_model_material_alpha_mode(void* handle, int32_t index) {
    const AssetMaterial* material = materialAt(handle, index);
    return material != nullptr ? material->alphaMode : 0;
}

float mk_assets_model_material_alpha_cutoff(void* handle, int32_t index) {
    const AssetMaterial* material = materialAt(handle, index);
    return material != nullptr ? material->alphaCutoff : 0.0f;
}

int32_t mk_assets_model_material_double_sided(void* handle, int32_t index) {
    const AssetMaterial* material = materialAt(handle, index);
    return material != nullptr ? material->doubleSided : 0;
}

int32_t mk_assets_model_node_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->nodes.size()) : 0;
}

void mk_assets_model_node_name(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetNode* node = nodeAt(handle, index);
    *static_cast<std::string*>(out) = node != nullptr ? node->name : std::string();
}

int32_t mk_assets_model_node_parent(void* handle, int32_t index) {
    const AssetNode* node = nodeAt(handle, index);
    return node != nullptr ? node->parent : -1;
}

int32_t mk_assets_model_node_mesh(void* handle, int32_t index) {
    const AssetNode* node = nodeAt(handle, index);
    return node != nullptr ? node->mesh : -1;
}

int32_t mk_assets_model_node_primitives(void* handle, int32_t index) {
    const AssetNode* node = nodeAt(handle, index);
    return node != nullptr ? node->primitiveCount : 0;
}

int32_t mk_assets_model_node_children(void* handle, int32_t index) {
    const AssetNode* node = nodeAt(handle, index);
    return node != nullptr ? static_cast<int32_t>(node->children.size()) : 0;
}

int32_t mk_assets_model_node_child(void* handle, int32_t index, int32_t slot) {
    const AssetNode* node = nodeAt(handle, index);
    if (node == nullptr || slot < 0 || static_cast<size_t>(slot) >= node->children.size()) {
        return -1;
    }
    return node->children[static_cast<size_t>(slot)];
}

int32_t mk_assets_model_node_skin(void* handle, int32_t index) {
    const AssetNode* node = nodeAt(handle, index);
    return node != nullptr ? node->skin : -1;
}

void mk_assets_model_node_local(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetNode* node = nodeAt(handle, index);
    for (int i = 0; i < 16; ++i) out[i] = node != nullptr ? node->local[i] : 0.0f;
}

void mk_assets_model_node_world(void* handle, int32_t index, float* out) {
    if (out == nullptr) return;
    const AssetNode* node = nodeAt(handle, index);
    for (int i = 0; i < 16; ++i) out[i] = node != nullptr ? node->world[i] : 0.0f;
}

int32_t mk_assets_model_root_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->roots.size()) : 0;
}

int32_t mk_assets_model_root(void* handle, int32_t slot) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr || slot < 0 || static_cast<size_t>(slot) >= model->roots.size()) return -1;
    return model->roots[static_cast<size_t>(slot)];
}

int32_t mk_assets_model_animation_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->animations.size()) : 0;
}

void mk_assets_model_animation_name(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetAnimation* animation = animationAt(handle, index);
    *static_cast<std::string*>(out) = animation != nullptr ? animation->name : std::string();
}

float mk_assets_model_animation_duration(void* handle, int32_t index) {
    const AssetAnimation* animation = animationAt(handle, index);
    return animation != nullptr ? animation->duration : 0.0f;
}

int32_t mk_assets_model_animation_channels(void* handle, int32_t index) {
    const AssetAnimation* animation = animationAt(handle, index);
    return animation != nullptr ? animation->channels : 0;
}

// The keyframe channels of a clip that drive a node transform.
int32_t mk_assets_model_animation_track_count(void* handle, int32_t index) {
    const AssetAnimation* animation = animationAt(handle, index);
    return animation != nullptr ? static_cast<int32_t>(animation->tracks.size()) : 0;
}

// The node one channel drives.
int32_t mk_assets_model_animation_track_node(void* handle, int32_t index, int32_t track) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return -1;
    }
    return animation->tracks[static_cast<size_t>(track)].node;
}

// 0 translation, 1 rotation, 2 scale, -1 when there is no such channel.
int32_t mk_assets_model_animation_track_path(void* handle, int32_t index, int32_t track) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return -1;
    }
    return animation->tracks[static_cast<size_t>(track)].path;
}

// 0 linear, 1 step, 2 cubic spline.
int32_t mk_assets_model_animation_track_interpolation(void* handle, int32_t index, int32_t track) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return -1;
    }
    return animation->tracks[static_cast<size_t>(track)].interpolation;
}

// How many keyframes the channel has.
int32_t mk_assets_model_animation_track_key_count(void* handle, int32_t index, int32_t track) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return 0;
    }
    return static_cast<int32_t>(animation->tracks[static_cast<size_t>(track)].times.size());
}

// The time of one keyframe in seconds (0 when the key is not there).
float mk_assets_model_animation_track_key_time(void* handle, int32_t index, int32_t track,
                                               int32_t key) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return 0.0f;
    }
    const AnimTrack& source = animation->tracks[static_cast<size_t>(track)];
    if (key < 0 || static_cast<size_t>(key) >= source.times.size()) return 0.0f;
    return source.times[static_cast<size_t>(key)];
}

// One number of a keyframe value: three per key for a translation or a scale,
// four for a rotation (the tangents of a cubic spline key are not exposed - the
// player evaluates them). 0 for a slot that is not there.
float mk_assets_model_animation_track_key_value(void* handle, int32_t index, int32_t track,
                                                int32_t key, int32_t slot) {
    const AssetAnimation* animation = animationAt(handle, index);
    if (animation == nullptr || track < 0 || static_cast<size_t>(track) >= animation->tracks.size()) {
        return 0.0f;
    }
    const AnimTrack& source = animation->tracks[static_cast<size_t>(track)];
    if (key < 0 || static_cast<size_t>(key) >= source.times.size()) return 0.0f;
    const size_t components = source.path == 1 ? 4 : 3;
    const size_t perKey = source.interpolation == 2 ? 3 : 1;
    if (slot < 0 || static_cast<size_t>(slot) >= components) return 0.0f;
    if (source.values.size() < source.times.size() * components * perKey) return 0.0f;
    const size_t value = static_cast<size_t>(key) * perKey + (perKey == 3 ? 1 : 0);
    return source.values[value * components + static_cast<size_t>(slot)];
}

// --- animation playback -----------------------------------------------------

// A player owns a pose and a copy of the matrices of its last evaluation; it
// borrows the model, so it has to be freed before the model is closed.
void* mk_assets_player_create(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    if (model == nullptr) return nullptr;
    AssetAnimPlayer* player = new AssetAnimPlayer();
    player->model = model;
    playerEvaluate(*player);
    return player;
}

void mk_assets_player_free(void* handle) {
    delete static_cast<AssetAnimPlayer*>(handle);
}

// Starts a clip from its first frame. With `blend` above zero the clip that is
// playing fades out over that many seconds while the new one fades in; with 0
// the switch is immediate. Returns 1 when the clip exists.
int32_t mk_assets_player_play(void* handle, int32_t clip, float blend) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || player->model == nullptr) return 0;
    if (clip < 0 || static_cast<size_t>(clip) >= player->model->animations.size()) return 0;
    const bool fade = blend > 0.0f && (player->clip >= 0 || playerBlending(*player));
    if (fade) {
        player->fromClip = player->clip >= 0 ? player->clip : player->fromClip;
        player->fromTime = player->clip >= 0 ? player->time : player->fromTime;
        player->blend = blend;
        player->blended = 0.0f;
    } else {
        player->fromClip = -1;
        player->blend = 0.0f;
        player->blended = 0.0f;
    }
    player->clip = clip;
    player->time = 0.0f;
    playerEvaluate(*player);
    return 1;
}

// Stops the clip, fading it out over `blend` seconds when that is above zero.
int32_t mk_assets_player_stop(void* handle, float blend) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || player->model == nullptr) return 0;
    if (player->clip < 0) return 1;
    if (blend > 0.0f) {
        player->fromClip = player->clip;
        player->fromTime = player->time;
        player->blend = blend;
        player->blended = 0.0f;
    } else {
        player->fromClip = -1;
        player->blend = 0.0f;
        player->blended = 0.0f;
    }
    player->clip = -1;
    player->time = 0.0f;
    playerEvaluate(*player);
    return 1;
}

// Advances both clocks by `dt` seconds (the speed and the loop setting apply)
// and evaluates the pose.
int32_t mk_assets_player_update(void* handle, float dt) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || player->model == nullptr) return 0;
    const AssetModel& model = *player->model;
    const float step = dt * player->speed;
    player->time += step;
    player->fromTime += step;
    player->time = wrapTime(player->time, clipDurationOf(model, player->clip), player->looping);
    if (player->fromClip >= 0) {
        player->fromTime =
            wrapTime(player->fromTime, clipDurationOf(model, player->fromClip), player->looping);
    }
    if (playerBlending(*player)) {
        player->blended += dt;
        if (player->blended >= player->blend) {
            player->blended = player->blend;
            player->fromClip = -1;
        }
    }
    playerEvaluate(*player);
    return 1;
}

// Jumps the playing clip to `seconds` (not wrapped: the next update wraps it).
int32_t mk_assets_player_set_time(void* handle, float seconds) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || player->model == nullptr) return 0;
    player->time = seconds;
    playerEvaluate(*player);
    return 1;
}


void mk_assets_player_set_speed(void* handle, float speed) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr) return;
    player->speed = speed;
}

void mk_assets_player_set_looping(void* handle, int32_t looping) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr) return;
    player->looping = looping != 0;
}

// The clip that is playing, or -1.
int32_t mk_assets_player_clip(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    return player != nullptr ? player->clip : -1;
}

// The clip that is fading out, or -1 when no transition is running.
int32_t mk_assets_player_from_clip(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || !playerBlending(*player)) return -1;
    return player->fromClip;
}

// 1 while a cross-fade is running.
int32_t mk_assets_player_blending(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    return player != nullptr && playerBlending(*player) ? 1 : 0;
}

// The seconds the running cross-fade still needs (0 when there is none).
float mk_assets_player_blend_left(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || !playerBlending(*player)) return 0.0f;
    const float left = player->blend - player->blended;
    return left > 0.0f ? left : 0.0f;
}

float mk_assets_player_time(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    return player != nullptr ? player->time : 0.0f;
}

// The length of the clip the player is showing (0 for a clip that is not there).
float mk_assets_player_duration(void* handle) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || player->model == nullptr) return 0.0f;
    return clipDurationOf(*player->model, player->clip);
}

// One number of the world matrix of a node for the pose of the last
// evaluation, in the same row-major layout `mk_assets_model_node_world_at`
// uses (translation in row 3, slots 12, 13 and 14).
float mk_assets_player_node_at(void* handle, int32_t node, int32_t slot) {
    AssetAnimPlayer* player = static_cast<AssetAnimPlayer*>(handle);
    if (player == nullptr || slot < 0 || slot > 15) return 0.0f;
    if (node < 0 || static_cast<size_t>(node) * 16 + 16 > player->world.size()) return 0.0f;
    return player->world[static_cast<size_t>(node) * 16 + static_cast<size_t>(slot)];
}

int32_t mk_assets_model_image_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->images.size()) : 0;
}

void mk_assets_model_image_name(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetImage* image = imageAt(handle, index);
    *static_cast<std::string*>(out) = image != nullptr ? image->name : std::string();
}

void mk_assets_model_image_path(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetImage* image = imageAt(handle, index);
    *static_cast<std::string*>(out) = image != nullptr ? image->path : std::string();
}

// One byte of an image stored inside the model file, or -1 when the image is a
// file or the offset is outside the bytes.
int32_t mk_assets_model_image_byte(void* handle, int32_t index, int32_t offset) {
    const AssetImage* image = imageAt(handle, index);
    if (image == nullptr || offset < 0 || static_cast<size_t>(offset) >= image->bytes.size()) {
        return -1;
    }
    return static_cast<int32_t>(image->bytes[static_cast<size_t>(offset)]);
}

// The bytes of an image stored inside the model file (empty for a file image).
void* mk_assets_model_image_bytes(void* handle, int32_t index, int32_t* size) {
    const AssetImage* image = imageAt(handle, index);
    if (image == nullptr || image->bytes.empty()) {
        if (size != nullptr) *size = 0;
        return nullptr;
    }
    if (size != nullptr) *size = static_cast<int32_t>(image->bytes.size());
    return const_cast<uint8_t*>(image->bytes.data());
}

int32_t mk_assets_model_skin_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? model->skinCount : 0;
}

int32_t mk_assets_model_joint_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? model->jointCount : 0;
}

int32_t mk_assets_model_extension_count(void* handle) {
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    return model != nullptr ? static_cast<int32_t>(model->extensionsUsed.size()) : 0;
}

void mk_assets_model_extension(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    std::string* text = static_cast<std::string*>(out);
    if (model == nullptr || index < 0 ||
        static_cast<size_t>(index) >= model->extensionsUsed.size()) {
        text->clear();
        return;
    }
    *text = model->extensionsUsed[static_cast<size_t>(index)];
}

void mk_assets_model_generator(void* handle, void* out) {
    if (out == nullptr) return;
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    *static_cast<std::string*>(out) = model != nullptr ? model->generator : std::string();
}

void mk_assets_model_path(void* handle, void* out) {
    if (out == nullptr) return;
    const AssetModel* model = static_cast<const AssetModel*>(handle);
    *static_cast<std::string*>(out) = model != nullptr ? model->path : std::string();
}

}  // extern "C"
// --- asynchronous loading ---------------------------------------------------

namespace {

void runJob(AssetJob* job) {
    std::string error;
    if (job->kind == JobKind::Model) {
        AssetModel* model = loadModelFile(job->path, error);
        if (model != nullptr) job->model = model;
        else job->error = error;
    } else {
        int32_t w = 0, h = 0, c = 0;
        uint8_t* pixels = loadImageFile(job->path, w, h, c, error);
        if (pixels != nullptr) {
            job->pixels = pixels;
            job->width = w;
            job->height = h;
            job->channels = c;
        } else {
            job->error = error;
        }
    }
    job->state.store(job->error.empty() ? 1 : 2);
}

AssetJob* startJob(JobKind kind, const char* path) {
    if (path == nullptr || *path == '\0') {
        setError("async load needs a path");
        return nullptr;
    }
    AssetJob* job = new AssetJob();
    job->kind = kind;
    job->path = path;
    job->worker = std::thread(runJob, job);
    return job;
}

}  // namespace

extern "C" {

// Starts parsing a glTF/GLB model on a worker thread; null when no path was
// given. The model is owned by the job until mk_assets_job_take_model.
void* mk_assets_job_start_model(const char* path) {
    return startJob(JobKind::Model, path);
}

// Starts decoding an image on a worker thread.
void* mk_assets_job_start_image(const char* path) {
    return startJob(JobKind::Image, path);
}

// 0 = still loading, 1 = ready, 2 = failed (the error is in mk_assets_job_error).
int32_t mk_assets_job_state(void* jobHandle) {
    const AssetJob* job = static_cast<const AssetJob*>(jobHandle);
    return job != nullptr ? job->state.load() : 2;
}

// Waits for the worker thread to finish.
void mk_assets_job_wait(void* jobHandle) {
    AssetJob* job = static_cast<AssetJob*>(jobHandle);
    if (job != nullptr && job->worker.joinable()) job->worker.join();
}

// Hands the finished model to the caller (null while loading or on failure).
// The job no longer owns it; the caller frees it with mk_assets_model_free.
void* mk_assets_job_take_model(void* jobHandle) {
    AssetJob* job = static_cast<AssetJob*>(jobHandle);
    if (job == nullptr || job->kind != JobKind::Model) return nullptr;
    if (job->state.load() != 1) return nullptr;
    AssetModel* model = job->model;
    job->model = nullptr;
    return model;
}

// Hands the decoded pixels to the caller (null while loading or on failure).
void* mk_assets_job_take_image(void* jobHandle, int32_t* width, int32_t* height,
                               int32_t* channels) {
    AssetJob* job = static_cast<AssetJob*>(jobHandle);
    if (job == nullptr || job->kind != JobKind::Image) return nullptr;
    if (job->state.load() != 1) return nullptr;
    uint8_t* pixels = job->pixels;
    job->pixels = nullptr;
    if (width != nullptr) *width = job->width;
    if (height != nullptr) *height = job->height;
    if (channels != nullptr) *channels = job->channels;
    return pixels;
}

void mk_assets_job_error(void* jobHandle, void* out) {
    if (out == nullptr) return;
    const AssetJob* job = static_cast<const AssetJob*>(jobHandle);
    *static_cast<std::string*>(out) = job != nullptr ? job->error : std::string();
}

// Joins the worker and releases the job (and anything it still owns).
void mk_assets_job_free(void* jobHandle) {
    AssetJob* job = static_cast<AssetJob*>(jobHandle);
    if (job == nullptr) return;
    if (job->worker.joinable()) job->worker.join();
    delete job->model;
    if (job->pixels != nullptr) stbi_image_free(job->pixels);
    delete job;
}

}  // extern "C"

