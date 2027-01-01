// rt_physics.cpp - MKOD runtime: rigid-body physics on Jolt Physics (MKOD 1.0.7).
//
// The world is a Jolt PhysicsSystem. Bodies are boxes, spheres, capsules,
// convex hulls and triangle meshes; a dynamic body rotates, collides and
// settles on the others. What the C ABI exposes:
//
//   * step(dt)          - one Jolt update: integration, broadphase, narrowphase,
//                         contacts with restitution and friction;
//   * transforms        - position, rotation as a quaternion (w, x, y, z) and
//                         as Euler angles in degrees for the engine Transform,
//                         linear and angular velocity, impulses and torque;
//   * joints            - fixed, hinge (with limits), point and distance
//                         constraints between two bodies;
//   * triggers          - Jolt sensors: they never collide and report the bodies
//                         overlapping them;
//   * raycast           - the nearest body along a ray with distance and normal;
//   * move_character    - a character controller built on Jolt's CharacterVirtual:
//                         a capsule that slides along walls, walks up stairs and
//                         reports whether it hit something and whether it stands
//                         on the ground;
//   * remove_body       - a body, its character and every joint that used it go
//                         away together. A handle is never handed out twice: the
//                         slot of a removed body stays dead, so an old index
//                         cannot name a body created later (`body_alive` tells
//                         the two apart).
//
// Jolt (github.com/jrouwe/JoltPhysics, MIT) is vendored in
// runtime/third_party/jolt and compiled into the runtime library, so a program
// installs nothing. Jolt works in single precision floats and quaternions; this
// file converts to doubles and to the Euler angles `std.engine` uses.
#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Geometry/IndexedTriangle.h>
#include <Jolt/Geometry/Plane.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollector.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

using namespace JPH;

std::string g_lastError;

void setError(const char* message) {
    g_lastError = message != nullptr ? message : "";
    mk_rt_set_last_error(g_lastError.c_str());
}

// --- Jolt process-wide state ------------------------------------------------
// Jolt needs a temporary allocator and a job system. Both are created with the
// first world and shared by every world of the process; the factory and the
// type registration happen once per process.
struct JoltProcess {
    int32_t worlds = 0;
    TempAllocatorImpl* temp = nullptr;
    JobSystemThreadPool* jobs = nullptr;
};

JoltProcess g_jolt;
bool g_typesRegistered = false;

void joltAcquire() {
    if (g_jolt.worlds++ > 0) return;
    if (!g_typesRegistered) {
        RegisterDefaultAllocator();
        Factory::sInstance = new Factory();
        RegisterTypes();
        g_typesRegistered = true;
    }
    // 16 MB of scratch memory, the size Jolt's own samples use.
    g_jolt.temp = new TempAllocatorImpl(16 * 1024 * 1024);
    unsigned int hardware = std::thread::hardware_concurrency();
    int threads = hardware > 1 ? static_cast<int>(hardware) - 1 : 1;
    if (threads > 4) threads = 4;
    g_jolt.jobs = new JobSystemThreadPool(cMaxPhysicsJobs, cMaxPhysicsBarriers, threads);
}

void joltRelease() {
    if (g_jolt.worlds <= 0) return;
    if (--g_jolt.worlds > 0) return;
    delete g_jolt.jobs;
    delete g_jolt.temp;
    g_jolt.jobs = nullptr;
    g_jolt.temp = nullptr;
}

// --- layers -----------------------------------------------------------------
// Two object layers: NON_MOVING for static bodies and triggers, MOVING for the
// bodies that fall and rotate.
namespace Layers {
constexpr ObjectLayer NON_MOVING = 0;
constexpr ObjectLayer MOVING = 1;
constexpr ObjectLayer COUNT = 2;
}  // namespace Layers

namespace BPLayers {
constexpr BroadPhaseLayer NON_MOVING(0);
constexpr BroadPhaseLayer MOVING(1);
constexpr uint32_t COUNT = 2;
}  // namespace BPLayers

class BPLayerInterfaceImpl final : public BroadPhaseLayerInterface {
public:
    uint32_t GetNumBroadPhaseLayers() const override { return BPLayers::COUNT; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer inLayer) const override {
        return inLayer == Layers::NON_MOVING ? BPLayers::NON_MOVING : BPLayers::MOVING;
    }
};

class ObjectVsBroadPhaseLayerFilterImpl final : public ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(ObjectLayer inLayer1, BroadPhaseLayer inLayer2) const override {
        if (inLayer1 == Layers::NON_MOVING) return inLayer2 == BPLayers::MOVING;
        return true;
    }
};

class ObjectLayerPairFilterImpl final : public ObjectLayerPairFilter {
public:
    bool ShouldCollide(ObjectLayer inObject1, ObjectLayer inObject2) const override {
        if (inObject1 == Layers::NON_MOVING) return inObject2 == Layers::MOVING;
        return true;
    }
};

// Filters for the queries (rays, overlaps, the character): every layer, and a
// body filter that can skip the body being queried and the sensors.
class AnyBroadPhaseFilter final : public BroadPhaseLayerFilter {
public:
    bool ShouldCollide(BroadPhaseLayer) const override { return true; }
};

class AnyObjectLayerFilter final : public ObjectLayerFilter {
public:
    bool ShouldCollide(ObjectLayer) const override { return true; }
};

struct World;

class SkipBodyFilter final : public BodyFilter {
public:
    SkipBodyFilter(const World* inWorld, const BodyID& inSkip, bool inSkipSensors);
    bool ShouldCollide(const BodyID& inBodyID) const override;

private:
    const World* mWorld;
    BodyID mSkip;
    bool mSkipSensors;
};

// --- the world --------------------------------------------------------------
struct BodyRec {
    BodyID id;
    int32_t isStatic = 0;
    int32_t isTrigger = 0;
    int32_t kind = 0;         // 0 box, 1 sphere, 2 capsule, 3 convex hull, 4 mesh
    double half[3] = {0.5, 0.5, 0.5};
    double radius = 0.5;      // sphere, capsule
    double halfHeight = 0.0;  // the cylinder part of a capsule
    bool alive = true;        // false once `remove_body` freed the slot
};

// A joint and the two bodies it holds together, so removing a body can take its
// joints with it. The handle of a removed joint stays dead for the same reason a
// body handle does: it is never handed out again.
struct JointRec {
    Ref<Constraint> constraint;
    int32_t a = -1;
    int32_t b = -1;
    bool alive = true;
};

struct World {
    double gravity[3] = {0.0, -9.81, 0.0};
    BPLayerInterfaceImpl bpLayers;
    ObjectVsBroadPhaseLayerFilterImpl objectVsBp;
    ObjectLayerPairFilterImpl pairFilter;
    PhysicsSystem* system = nullptr;
    AnyBroadPhaseFilter anyBp;
    AnyObjectLayerFilter anyLayer;
    std::vector<BodyRec> bodies;
    std::unordered_map<uint32_t, int32_t> byJoltIndex;
    std::vector<JointRec> constraints;
    std::unordered_map<int32_t, CharacterVirtual*> characters;
    std::unordered_map<int32_t, std::vector<int32_t>> overlaps;
};

World* asWorld(void* handle) {
    World* world = static_cast<World*>(handle);
    if (world == nullptr || world->system == nullptr) {
        setError("the physics world is not valid");
        return nullptr;
    }
    return world;
}

BodyRec* getBody(World* world, int32_t index) {
    if (index < 0 || index >= static_cast<int32_t>(world->bodies.size())) {
        setError("no body with that index");
        return nullptr;
    }
    BodyRec* rec = &world->bodies[static_cast<size_t>(index)];
    if (!rec->alive) {
        setError("that body was removed");
        return nullptr;
    }
    return rec;
}

int32_t lookupIndex(const World* world, const BodyID& id) {
    auto it = world->byJoltIndex.find(id.GetIndex());
    if (it == world->byJoltIndex.end()) return -1;
    return it->second;
}

SkipBodyFilter::SkipBodyFilter(const World* inWorld, const BodyID& inSkip, bool inSkipSensors)
    : mWorld(inWorld), mSkip(inSkip), mSkipSensors(inSkipSensors) {}

bool SkipBodyFilter::ShouldCollide(const BodyID& inBodyID) const {
    if (inBodyID == mSkip) return false;
    auto it = mWorld->byJoltIndex.find(inBodyID.GetIndex());
    if (it == mWorld->byJoltIndex.end()) return false;
    if (mSkipSensors && mWorld->bodies[static_cast<size_t>(it->second)].isTrigger != 0) return false;
    return true;
}

// --- quaternions and Euler angles -------------------------------------------
// `std.engine` composes a transform as scale, then X, Y and Z rotation, then
// translation - the column-vector rotation is R = Rz * Ry * Rx. These helpers
// convert between that and the quaternion Jolt uses.
Quat eulerToQuat(double rxDeg, double ryDeg, double rzDeg) {
    const double toRad = 3.141592653589793 / 180.0;
    Quat q = Quat::sRotation(Vec3::sAxisZ(), static_cast<float>(rzDeg * toRad)) *
             Quat::sRotation(Vec3::sAxisY(), static_cast<float>(ryDeg * toRad)) *
             Quat::sRotation(Vec3::sAxisX(), static_cast<float>(rxDeg * toRad));
    return q.Normalized();
}

void quatToEuler(const Quat& q, double out[3]) {
    const double w = q.GetW(), x = q.GetX(), y = q.GetY(), z = q.GetZ();
    const double r00 = 1.0 - 2.0 * (y * y + z * z);
    const double r10 = 2.0 * (x * y + w * z);
    const double r11 = 1.0 - 2.0 * (x * x + z * z);
    const double r12 = 2.0 * (y * z - w * x);
    const double r20 = 2.0 * (x * z - w * y);
    const double r21 = 2.0 * (y * z + w * x);
    const double r22 = 1.0 - 2.0 * (x * x + y * y);
    const double toDeg = 180.0 / 3.141592653589793;
    const double clamped = std::max(-1.0, std::min(1.0, -r20));
    const double ay = std::asin(clamped);
    double ax = 0.0;
    double az = 0.0;
    if (std::fabs(r20) > 0.999999) {
        // Gimbal lock: pitch is +-90 degrees, fold the roll into the yaw.
        ax = std::atan2(-r12, r11);
        az = 0.0;
    } else {
        ax = std::atan2(r21, r22);
        az = std::atan2(r10, r00);
    }
    out[0] = ax * toDeg;
    out[1] = ay * toDeg;
    out[2] = az * toDeg;
}

// --- bodies -----------------------------------------------------------------
int32_t addBody(World* world, const Shape* shape, double x, double y, double z, double mass,
                double restitution, double friction, bool trigger, int32_t kind, double hx,
                double hy, double hz, double radius, double halfHeight) {
    const bool isStatic = mass <= 0.0 || trigger;
    BodyCreationSettings settings(
        shape, RVec3(x, y, z), Quat::sIdentity(),
        isStatic ? EMotionType::Static : EMotionType::Dynamic,
        isStatic ? Layers::NON_MOVING : Layers::MOVING);
    settings.mRestitution = static_cast<float>(std::max(0.0, std::min(1.0, restitution)));
    settings.mFriction = static_cast<float>(std::max(0.0, std::min(1.0, friction)));
    settings.mIsSensor = trigger;
    if (!isStatic) {
        // Jolt computes the mass from the volume and a density of 1000 kg/m^3;
        // the world takes the mass in kilograms from the caller instead and
        // derives the inertia tensor from the shape.
        settings.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = static_cast<float>(std::max(1e-4, mass));
    }
    BodyInterface& interface = world->system->GetBodyInterface();
    BodyID id = interface.CreateAndAddBody(settings, isStatic ? EActivation::DontActivate
                                                              : EActivation::Activate);
    if (id.IsInvalid()) {
        setError("Jolt refused to create the body");
        return -1;
    }
    BodyRec rec;
    rec.id = id;
    rec.isStatic = isStatic ? 1 : 0;
    rec.isTrigger = trigger ? 1 : 0;
    rec.kind = kind;
    rec.half[0] = hx;
    rec.half[1] = hy;
    rec.half[2] = hz;
    rec.radius = radius;
    rec.halfHeight = halfHeight;
    world->bodies.push_back(rec);
    const int32_t index = static_cast<int32_t>(world->bodies.size()) - 1;
    world->byJoltIndex[id.GetIndex()] = index;
    return index;
}

int32_t addBox(World* world, double x, double y, double z, double hx, double hy, double hz,
               double mass, double restitution, double friction, bool trigger) {
    const double cx = std::max(0.001, hx);
    const double cy = std::max(0.001, hy);
    const double cz = std::max(0.001, hz);
    RefConst<Shape> shape = new BoxShape(Vec3(static_cast<float>(cx), static_cast<float>(cy),
                                              static_cast<float>(cz)));
    return addBody(world, shape, x, y, z, mass, restitution, friction, trigger, 0, cx, cy, cz, 0.0,
                   0.0);
}

int32_t addSphere(World* world, double x, double y, double z, double radius, double mass,
                  double restitution, double friction, bool trigger) {
    const double r = std::max(0.001, radius);
    RefConst<Shape> shape = new SphereShape(static_cast<float>(r));
    return addBody(world, shape, x, y, z, mass, restitution, friction, trigger, 1, r, r, r, r, 0.0);
}

int32_t addCapsule(World* world, double x, double y, double z, double halfHeight, double radius,
                   double mass, double restitution, double friction, bool trigger) {
    const double r = std::max(0.001, radius);
    const double h = std::max(0.0, halfHeight);
    RefConst<Shape> shape = new CapsuleShape(static_cast<float>(h), static_cast<float>(r));
    return addBody(world, shape, x, y, z, mass, restitution, friction, trigger, 2, r, h + r, r, r,
                   h);
}

int32_t addHull(World* world, const double* points, int32_t count, double x, double y, double z,
                double mass, double restitution, double friction, bool trigger) {
    if (points == nullptr || count < 4) {
        setError("a convex hull needs at least 4 points");
        return -1;
    }
    Array<Vec3> vertices;
    vertices.reserve(static_cast<size_t>(count));
    double minX = points[0], maxX = points[0];
    double minY = points[1], maxY = points[1];
    double minZ = points[2], maxZ = points[2];
    for (int32_t i = 0; i < count; ++i) {
        const double px = points[i * 3 + 0];
        const double py = points[i * 3 + 1];
        const double pz = points[i * 3 + 2];
        minX = std::min(minX, px);
        maxX = std::max(maxX, px);
        minY = std::min(minY, py);
        maxY = std::max(maxY, py);
        minZ = std::min(minZ, pz);
        maxZ = std::max(maxZ, pz);
        vertices.push_back(
            Vec3(static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)));
    }
    ConvexHullShapeSettings settings(vertices);
    ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        setError(result.GetError().c_str());
        return -1;
    }
    const double hx = std::max(0.001, (maxX - minX) * 0.5);
    const double hy = std::max(0.001, (maxY - minY) * 0.5);
    const double hz = std::max(0.001, (maxZ - minZ) * 0.5);
    return addBody(world, result.Get(), x, y, z, mass, restitution, friction, trigger, 3, hx, hy,
                   hz, 0.0, 0.0);
}

int32_t addMesh(World* world, const double* vertices, int32_t vertexCount, const int32_t* indices,
                int32_t indexCount, double x, double y, double z, double friction) {
    if (vertices == nullptr || indices == nullptr || vertexCount < 3 || indexCount < 3) {
        setError("a mesh needs at least one triangle");
        return -1;
    }
    if (indexCount % 3 != 0) {
        setError("the index count of a mesh must be a multiple of 3");
        return -1;
    }
    Array<Float3> points;
    points.reserve(static_cast<size_t>(vertexCount));
    double minX = vertices[0], maxX = vertices[0];
    double minY = vertices[1], maxY = vertices[1];
    double minZ = vertices[2], maxZ = vertices[2];
    for (int32_t i = 0; i < vertexCount; ++i) {
        const double px = vertices[i * 3 + 0];
        const double py = vertices[i * 3 + 1];
        const double pz = vertices[i * 3 + 2];
        minX = std::min(minX, px);
        maxX = std::max(maxX, px);
        minY = std::min(minY, py);
        maxY = std::max(maxY, py);
        minZ = std::min(minZ, pz);
        maxZ = std::max(maxZ, pz);
        points.push_back(
            Float3(static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)));
    }
    Array<IndexedTriangle> triangles;
    triangles.reserve(static_cast<size_t>(indexCount / 3));
    for (int32_t i = 0; i < indexCount; i += 3) {
        const int32_t a = indices[i + 0];
        const int32_t b = indices[i + 1];
        const int32_t c = indices[i + 2];
        if (a < 0 || b < 0 || c < 0 || a >= vertexCount || b >= vertexCount || c >= vertexCount) {
            setError("a mesh index points past the vertex array");
            return -1;
        }
        triangles.push_back(IndexedTriangle(static_cast<uint32>(a), static_cast<uint32>(b),
                                            static_cast<uint32>(c)));
    }
    MeshShapeSettings settings(points, triangles);
    ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        setError(result.GetError().c_str());
        return -1;
    }
    const double hx = std::max(0.001, (maxX - minX) * 0.5);
    const double hy = std::max(0.001, (maxY - minY) * 0.5);
    const double hz = std::max(0.001, (maxZ - minZ) * 0.5);
    // A triangle mesh is a static shape in Jolt, so the mass is always 0.
    return addBody(world, result.Get(), x, y, z, 0.0, 0.0, friction, false, 4, hx, hy, hz, 0.0,
                   0.0);
}

// --- queries ----------------------------------------------------------------
class OverlapCollector final : public CollideShapeCollector {
public:
    std::vector<BodyID> hits;
    void AddHit(const CollideShapeResult& inResult) override { hits.push_back(inResult.mBodyID2); }
};

// True when something solid is right under the body: a short ray down from the
// centre, skipping the body itself and the triggers.
bool isGrounded(World* world, const BodyRec& rec) {
    BodyInterface& interface = world->system->GetBodyInterface();
    const RVec3 position = interface.GetPosition(rec.id);
    double reach = 0.0;
    {
        BodyLockRead lock(world->system->GetBodyLockInterface(), rec.id);
        if (!lock.Succeeded()) return false;
        const AABox bounds = lock.GetBody().GetWorldSpaceBounds();
        const double extent =
            static_cast<double>(position.GetY()) - static_cast<double>(bounds.mMin.GetY());
        reach = extent + 0.12;
    }
    if (reach <= 0.0) return false;
    RRayCast ray(position, Vec3(0.0f, -static_cast<float>(reach), 0.0f));
    RayCastResult hit;
    SkipBodyFilter filter(world, rec.id, true);
    return world->system->GetNarrowPhaseQuery().CastRay(ray, hit, world->anyBp, world->anyLayer,
                                                         filter);
}

// --- the character controller -----------------------------------------------
struct CharacterDims {
    double radius = 0.25;
    double halfHeight = 0.0;
};

CharacterDims characterDimsFor(const BodyRec& rec) {
    CharacterDims dims;
    if (rec.kind == 2) {  // a capsule body: the character has its exact shape
        dims.radius = rec.radius;
        dims.halfHeight = rec.halfHeight;
        return dims;
    }
    if (rec.kind == 1) {  // a sphere
        dims.radius = rec.radius;
        return dims;
    }
    // A box (or the bounding box of a hull): a capsule that fits inside it.
    dims.radius = std::max(0.05, std::min(rec.half[0], rec.half[2]));
    dims.halfHeight = std::max(0.0, rec.half[1] - dims.radius);
    return dims;
}

CharacterVirtual* characterFor(World* world, int32_t index) {
    auto it = world->characters.find(index);
    if (it != world->characters.end()) return it->second;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return nullptr;
    const CharacterDims dims = characterDimsFor(*rec);
    RefConst<Shape> capsule;
    if (dims.halfHeight > 0.001) {
        capsule = new CapsuleShape(static_cast<float>(dims.halfHeight),
                                   static_cast<float>(dims.radius));
    } else {
        capsule = new SphereShape(static_cast<float>(dims.radius));
    }
    Ref<CharacterVirtualSettings> settings = new CharacterVirtualSettings();
    settings->mShape = capsule;
    settings->mMaxSlopeAngle = DegreesToRadians(50.0f);
    settings->mSupportingVolume = Plane(Vec3::sAxisY(), -static_cast<float>(dims.radius));
    settings->mCharacterPadding = 0.02f;
    settings->mMass = 70.0f;
    const RVec3 start = world->system->GetBodyInterface().GetPosition(rec->id);
    CharacterVirtual* character =
        new CharacterVirtual(settings, start, Quat::sIdentity(), 0, world->system);
    world->characters[index] = character;
    return character;
}

// --- joints -----------------------------------------------------------------
int32_t addConstraint(World* world, const Ref<Constraint>& constraint, int32_t a, int32_t b) {
    world->system->AddConstraint(constraint);
    JointRec rec;
    rec.constraint = constraint;
    rec.a = a;
    rec.b = b;
    world->constraints.push_back(rec);
    return static_cast<int32_t>(world->constraints.size()) - 1;
}

// Drops one joint: Jolt forgets the constraint, the handle becomes dead and is
// never reused.
bool removeJoint(World* world, int32_t index) {
    if (index < 0 || index >= static_cast<int32_t>(world->constraints.size())) {
        setError("no joint with that index");
        return false;
    }
    JointRec& rec = world->constraints[static_cast<size_t>(index)];
    if (!rec.alive) {
        setError("that joint was removed");
        return false;
    }
    if (rec.constraint != nullptr && world->system != nullptr) {
        world->system->RemoveConstraint(rec.constraint);
    }
    rec.constraint = nullptr;
    rec.alive = false;
    return true;
}

// Removes a body together with its character controller and every joint that
// still used it.
bool removeBody(World* world, int32_t index) {
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return false;
    for (int32_t joint = 0; joint < static_cast<int32_t>(world->constraints.size()); ++joint) {
        const JointRec& entry = world->constraints[static_cast<size_t>(joint)];
        if (!entry.alive) continue;
        if (entry.a == index || entry.b == index) removeJoint(world, joint);
    }
    auto character = world->characters.find(index);
    if (character != world->characters.end()) {
        delete character->second;
        world->characters.erase(character);
    }
    world->overlaps.erase(index);
    BodyInterface& interface = world->system->GetBodyInterface();
    interface.RemoveBody(rec->id);
    interface.DestroyBody(rec->id);
    world->byJoltIndex.erase(rec->id.GetIndex());
    rec->id = BodyID();
    rec->alive = false;
    return true;
}

bool lockTwo(World* world, int32_t a, int32_t b, BodyRec*& recA, BodyRec*& recB) {
    if (a == b) {
        setError("a joint needs two different bodies");
        return false;
    }
    recA = getBody(world, a);
    if (recA == nullptr) return false;
    recB = getBody(world, b);
    return recB != nullptr;
}

int32_t addFixedJoint(World* world, int32_t a, int32_t b) {
    BodyRec* recA = nullptr;
    BodyRec* recB = nullptr;
    if (!lockTwo(world, a, b, recA, recB)) return -1;
    FixedConstraintSettings settings;
    settings.mAutoDetectPoint = true;
    BodyLockWrite lockA(world->system->GetBodyLockInterface(), recA->id);
    BodyLockWrite lockB(world->system->GetBodyLockInterface(), recB->id);
    if (!lockA.Succeeded() || !lockB.Succeeded()) {
        setError("a body of the joint is gone");
        return -1;
    }
    Ref<Constraint> constraint = new FixedConstraint(lockA.GetBody(), lockB.GetBody(), settings);
    return addConstraint(world, constraint, a, b);
}

int32_t addHingeJoint(World* world, int32_t a, int32_t b, double px, double py, double pz,
                      double ax, double ay, double az, double minDeg, double maxDeg) {
    BodyRec* recA = nullptr;
    BodyRec* recB = nullptr;
    if (!lockTwo(world, a, b, recA, recB)) return -1;
    Vec3 axis(static_cast<float>(ax), static_cast<float>(ay), static_cast<float>(az));
    if (axis.Length() < 1e-4f) {
        setError("the hinge axis must not be zero");
        return -1;
    }
    axis = axis.Normalized();
    Vec3 normal = std::fabs(axis.GetX()) < 0.9f ? axis.Cross(Vec3::sAxisX())
                                                 : axis.Cross(Vec3::sAxisZ());
    normal = normal.Normalized();
    HingeConstraintSettings settings;
    settings.mSpace = EConstraintSpace::WorldSpace;
    settings.mPoint1 = settings.mPoint2 = RVec3(px, py, pz);
    settings.mHingeAxis1 = settings.mHingeAxis2 = axis;
    settings.mNormalAxis1 = settings.mNormalAxis2 = normal;
    if (minDeg < maxDeg) {
        settings.mLimitsMin = DegreesToRadians(static_cast<float>(minDeg));
        settings.mLimitsMax = DegreesToRadians(static_cast<float>(maxDeg));
    }
    BodyLockWrite lockA(world->system->GetBodyLockInterface(), recA->id);
    BodyLockWrite lockB(world->system->GetBodyLockInterface(), recB->id);
    if (!lockA.Succeeded() || !lockB.Succeeded()) {
        setError("a body of the joint is gone");
        return -1;
    }
    Ref<Constraint> constraint = new HingeConstraint(lockA.GetBody(), lockB.GetBody(), settings);
    return addConstraint(world, constraint, a, b);
}

int32_t addPointJoint(World* world, int32_t a, int32_t b, double px, double py, double pz) {
    BodyRec* recA = nullptr;
    BodyRec* recB = nullptr;
    if (!lockTwo(world, a, b, recA, recB)) return -1;
    PointConstraintSettings settings;
    settings.mSpace = EConstraintSpace::WorldSpace;
    settings.mPoint1 = settings.mPoint2 = RVec3(px, py, pz);
    BodyLockWrite lockA(world->system->GetBodyLockInterface(), recA->id);
    BodyLockWrite lockB(world->system->GetBodyLockInterface(), recB->id);
    if (!lockA.Succeeded() || !lockB.Succeeded()) {
        setError("a body of the joint is gone");
        return -1;
    }
    Ref<Constraint> constraint = new PointConstraint(lockA.GetBody(), lockB.GetBody(), settings);
    return addConstraint(world, constraint, a, b);
}

int32_t addDistanceJoint(World* world, int32_t a, int32_t b, double px, double py, double pz,
                         double minDistance, double maxDistance) {
    BodyRec* recA = nullptr;
    BodyRec* recB = nullptr;
    if (!lockTwo(world, a, b, recA, recB)) return -1;
    DistanceConstraintSettings settings;
    settings.mSpace = EConstraintSpace::WorldSpace;
    settings.mPoint1 = settings.mPoint2 = RVec3(px, py, pz);
    settings.mMinDistance = static_cast<float>(std::max(0.0, minDistance));
    settings.mMaxDistance = static_cast<float>(std::max(minDistance, maxDistance));
    BodyLockWrite lockA(world->system->GetBodyLockInterface(), recA->id);
    BodyLockWrite lockB(world->system->GetBodyLockInterface(), recB->id);
    if (!lockA.Succeeded() || !lockB.Succeeded()) {
        setError("a body of the joint is gone");
        return -1;
    }
    Ref<Constraint> constraint =
        new DistanceConstraint(lockA.GetBody(), lockB.GetBody(), settings);
    return addConstraint(world, constraint, a, b);
}

}  // namespace

// --- the C ABI --------------------------------------------------------------
extern "C" {

void mk_phys_last_error(void* out) {
    if (out != nullptr) *static_cast<std::string*>(out) = g_lastError;
}

void* mk_phys_world_create(double gx, double gy, double gz) {
    g_lastError.clear();
    World* world = new World();
    world->gravity[0] = gx;
    world->gravity[1] = gy;
    world->gravity[2] = gz;
    joltAcquire();
    world->system = new PhysicsSystem();
    world->system->Init(4096, 0, 8192, 4096, world->bpLayers, world->objectVsBp, world->pairFilter);
    world->system->SetGravity(Vec3(static_cast<float>(gx), static_cast<float>(gy),
                                   static_cast<float>(gz)));
    return world;
}

void mk_phys_world_destroy(void* handle) {
    World* world = static_cast<World*>(handle);
    if (world == nullptr) return;
    for (auto& entry : world->characters) delete entry.second;
    world->characters.clear();
    if (world->system != nullptr) {
        for (const JointRec& joint : world->constraints) {
            if (joint.alive && joint.constraint != nullptr) {
                world->system->RemoveConstraint(joint.constraint);
            }
        }
        world->constraints.clear();
        BodyInterface& interface = world->system->GetBodyInterface();
        for (const BodyRec& rec : world->bodies) {
            if (!rec.alive) continue;
            interface.RemoveBody(rec.id);
            interface.DestroyBody(rec.id);
        }
        world->bodies.clear();
        delete world->system;
        world->system = nullptr;
    }
    delete world;
    joltRelease();
}

void mk_phys_world_step(void* handle, double dt) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    if (!(dt > 0.0)) {
        setError("the step must be a positive number of seconds");
        return;
    }
    world->overlaps.clear();
    world->system->Update(static_cast<float>(dt), 1, g_jolt.temp, g_jolt.jobs);
}

int32_t mk_phys_body_count(void* handle) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    int32_t count = 0;
    for (const BodyRec& rec : world->bodies) {
        if (rec.alive) ++count;
    }
    return count;
}

int32_t mk_phys_remove_body(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    return removeBody(world, index) ? 1 : 0;
}

int32_t mk_phys_body_alive(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    if (index < 0 || index >= static_cast<int32_t>(world->bodies.size())) return 0;
    return world->bodies[static_cast<size_t>(index)].alive ? 1 : 0;
}

int32_t mk_phys_add_box(void* handle, double x, double y, double z, double hx, double hy, double hz,
                        double mass, double restitution, double friction, int32_t trigger) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addBox(world, x, y, z, hx, hy, hz, mass, restitution, friction, trigger != 0);
}

int32_t mk_phys_add_sphere(void* handle, double x, double y, double z, double radius, double mass,
                           double restitution, double friction, int32_t trigger) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addSphere(world, x, y, z, radius, mass, restitution, friction, trigger != 0);
}

int32_t mk_phys_add_capsule(void* handle, double x, double y, double z, double half_height,
                            double radius, double mass, double restitution, double friction,
                            int32_t trigger) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addCapsule(world, x, y, z, half_height, radius, mass, restitution, friction,
                      trigger != 0);
}

int32_t mk_phys_add_hull(void* handle, const double* points, int32_t count, double x, double y,
                         double z, double mass, double restitution, double friction,
                         int32_t trigger) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addHull(world, points, count, x, y, z, mass, restitution, friction, trigger != 0);
}

int32_t mk_phys_add_mesh(void* handle, const double* vertices, int32_t vertex_count,
                         const int32_t* indices, int32_t index_count, double x, double y, double z,
                         double friction) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addMesh(world, vertices, vertex_count, indices, index_count, x, y, z, friction);
}

double mk_phys_position(void* handle, int32_t index, int32_t axis) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0.0;
    const RVec3 position = world->system->GetBodyInterface().GetPosition(rec->id);
    if (axis == 0) return static_cast<double>(position.GetX());
    if (axis == 1) return static_cast<double>(position.GetY());
    return static_cast<double>(position.GetZ());
}

void mk_phys_set_position(void* handle, int32_t index, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return;
    BodyInterface& interface = world->system->GetBodyInterface();
    interface.SetPosition(rec->id, RVec3(x, y, z),
                          rec->isStatic ? EActivation::DontActivate : EActivation::Activate);
    auto it = world->characters.find(index);
    if (it != world->characters.end()) it->second->SetPosition(RVec3(x, y, z));
}

double mk_phys_velocity(void* handle, int32_t index, int32_t axis) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0.0;
    const Vec3 velocity = world->system->GetBodyInterface().GetLinearVelocity(rec->id);
    if (axis == 0) return velocity.GetX();
    if (axis == 1) return velocity.GetY();
    return velocity.GetZ();
}

void mk_phys_set_velocity(void* handle, int32_t index, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return;
    world->system->GetBodyInterface().SetLinearVelocity(
        rec->id, Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)));
}

double mk_phys_angular_velocity(void* handle, int32_t index, int32_t axis) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0.0;
    const Vec3 velocity = world->system->GetBodyInterface().GetAngularVelocity(rec->id);
    if (axis == 0) return velocity.GetX();
    if (axis == 1) return velocity.GetY();
    return velocity.GetZ();
}

void mk_phys_set_angular_velocity(void* handle, int32_t index, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return;
    world->system->GetBodyInterface().SetAngularVelocity(
        rec->id, Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)));
}

void mk_phys_apply_impulse(void* handle, int32_t index, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr || rec->isStatic != 0) return;
    world->system->GetBodyInterface().AddImpulse(
        rec->id, Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)));
}

void mk_phys_apply_torque_impulse(void* handle, int32_t index, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr || rec->isStatic != 0) return;
    world->system->GetBodyInterface().AddAngularImpulse(
        rec->id, Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)));
}

double mk_phys_rotation(void* handle, int32_t index, int32_t axis) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0.0;
    const Quat rotation = world->system->GetBodyInterface().GetRotation(rec->id);
    double euler[3] = {0.0, 0.0, 0.0};
    quatToEuler(rotation, euler);
    if (axis < 0 || axis > 2) return 0.0;
    return euler[axis];
}

void mk_phys_set_rotation(void* handle, int32_t index, double rx, double ry, double rz) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return;
    world->system->GetBodyInterface().SetRotation(
        rec->id, eulerToQuat(rx, ry, rz),
        rec->isStatic ? EActivation::DontActivate : EActivation::Activate);
}

double mk_phys_quaternion(void* handle, int32_t index, int32_t component) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0.0;
    const Quat q = world->system->GetBodyInterface().GetRotation(rec->id);
    if (component == 0) return q.GetW();
    if (component == 1) return q.GetX();
    if (component == 2) return q.GetY();
    return q.GetZ();
}

void mk_phys_set_quaternion(void* handle, int32_t index, double w, double x, double y, double z) {
    World* world = asWorld(handle);
    if (world == nullptr) return;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return;
    Quat q(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z),
           static_cast<float>(w));
    if (q.Length() < 1e-6f) {
        setError("a quaternion must not be zero");
        return;
    }
    world->system->GetBodyInterface().SetRotation(
        rec->id, q.Normalized(), rec->isStatic ? EActivation::DontActivate : EActivation::Activate);
}

int32_t mk_phys_grounded(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0;
    return isGrounded(world, *rec) ? 1 : 0;
}

int32_t mk_phys_is_static(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0;
    return rec->isStatic;
}

int32_t mk_phys_is_trigger(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0;
    return rec->isTrigger;
}

double mk_phys_gravity(void* handle, int32_t axis) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0.0;
    if (axis < 0 || axis > 2) return 0.0;
    return world->gravity[axis];
}

int32_t mk_phys_raycast(void* handle, double ox, double oy, double oz, double dx, double dy,
                        double dz, double max_distance, double* hit_t, double* hit_nx,
                        double* hit_ny, double* hit_nz) {
    if (hit_t != nullptr) *hit_t = 0.0;
    if (hit_nx != nullptr) *hit_nx = 0.0;
    if (hit_ny != nullptr) *hit_ny = 0.0;
    if (hit_nz != nullptr) *hit_nz = 0.0;
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    const Vec3 direction(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz));
    const float length = direction.Length();
    if (length < 1e-8f || !(max_distance > 0.0)) return -1;
    const Vec3 unit = direction / length;
    const RRayCast ray(RVec3(ox, oy, oz), unit * static_cast<float>(max_distance));
    RayCastResult hit;
    SkipBodyFilter filter(world, BodyID(), true);
    if (!world->system->GetNarrowPhaseQuery().CastRay(ray, hit, world->anyBp, world->anyLayer,
                                                      filter)) {
        return -1;
    }
    Vec3 normal = Vec3::sZero();
    {
        BodyLockRead lock(world->system->GetBodyLockInterface(), hit.mBodyID);
        if (!lock.Succeeded()) return -1;
        const RVec3 point = ray.GetPointOnRay(hit.mFraction);
        normal = lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point);
    }
    if (hit_t != nullptr) *hit_t = static_cast<double>(hit.mFraction) * max_distance;
    if (hit_nx != nullptr) *hit_nx = static_cast<double>(normal.GetX());
    if (hit_ny != nullptr) *hit_ny = static_cast<double>(normal.GetY());
    if (hit_nz != nullptr) *hit_nz = static_cast<double>(normal.GetZ());
    return lookupIndex(world, hit.mBodyID);
}

int32_t mk_phys_move_character(void* handle, int32_t index, double dx, double dy, double dz) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0;
    CharacterVirtual* character = characterFor(world, index);
    if (character == nullptr) return 0;
    BodyInterface& interface = world->system->GetBodyInterface();
    character->SetPosition(interface.GetPosition(rec->id));
    character->SetRotation(Quat::sIdentity());
    const float dt = 1.0f / 60.0f;
    character->SetLinearVelocity(Vec3(static_cast<float>(dx) / dt, static_cast<float>(dy) / dt,
                                      static_cast<float>(dz) / dt));
    const CharacterDims dims = characterDimsFor(*rec);
    CharacterVirtual::ExtendedUpdateSettings settings;
    settings.mStickToFloorStepDown =
        Vec3(0.0f, -static_cast<float>(std::max(0.05, dims.radius * 0.5)), 0.0f);
    settings.mWalkStairsStepUp =
        Vec3(0.0f, static_cast<float>(std::max(0.05, dims.radius * 0.8)), 0.0f);
    const Vec3 gravity(static_cast<float>(world->gravity[0]), static_cast<float>(world->gravity[1]),
                       static_cast<float>(world->gravity[2]));
    SkipBodyFilter filter(world, rec->id, false);
    ShapeFilter shapeFilter;
    character->ExtendedUpdate(dt, gravity, settings, world->anyBp, world->anyLayer, filter,
                              shapeFilter, *g_jolt.temp);
    const RVec3 end = character->GetPosition();
    interface.SetPosition(rec->id, end, EActivation::DontActivate);
    interface.SetLinearVelocity(rec->id, Vec3::sZero());
    int32_t flags = 0;
    if (!character->GetActiveContacts().empty()) flags |= 1;
    if (character->GetGroundState() == CharacterBase::EGroundState::OnGround) flags |= 2;
    return flags;
}

int32_t mk_phys_overlap_count(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    BodyRec* rec = getBody(world, index);
    if (rec == nullptr) return 0;
    BodyInterface& interface = world->system->GetBodyInterface();
    const RMat44 transform = interface.GetCenterOfMassTransform(rec->id);
    RefConst<Shape> shape;
    {
        BodyLockRead lock(world->system->GetBodyLockInterface(), rec->id);
        if (!lock.Succeeded()) return 0;
        shape = lock.GetBody().GetShape();
    }
    OverlapCollector collector;
    SkipBodyFilter filter(world, rec->id, false);
    world->system->GetNarrowPhaseQuery().CollideShape(
        shape, Vec3::sReplicate(1.0f), transform, CollideShapeSettings(),
        transform.GetTranslation(), collector, world->anyBp, world->anyLayer, filter);
    std::vector<int32_t> hits;
    hits.reserve(collector.hits.size());
    for (const BodyID& id : collector.hits) {
        const int32_t other = lookupIndex(world, id);
        if (other >= 0) hits.push_back(other);
    }
    world->overlaps[index] = hits;
    return static_cast<int32_t>(hits.size());
}

int32_t mk_phys_overlap_body(void* handle, int32_t index, int32_t slot) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    auto it = world->overlaps.find(index);
    if (it == world->overlaps.end()) return -1;
    if (slot < 0 || slot >= static_cast<int32_t>(it->second.size())) return -1;
    return it->second[static_cast<size_t>(slot)];
}

int32_t mk_phys_add_fixed_joint(void* handle, int32_t a, int32_t b) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addFixedJoint(world, a, b);
}

int32_t mk_phys_add_hinge_joint(void* handle, int32_t a, int32_t b, double px, double py, double pz,
                                double ax, double ay, double az, double min_degrees,
                                double max_degrees) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addHingeJoint(world, a, b, px, py, pz, ax, ay, az, min_degrees, max_degrees);
}

int32_t mk_phys_add_point_joint(void* handle, int32_t a, int32_t b, double px, double py, double pz) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addPointJoint(world, a, b, px, py, pz);
}

int32_t mk_phys_add_distance_joint(void* handle, int32_t a, int32_t b, double px, double py,
                                   double pz, double min_distance, double max_distance) {
    World* world = asWorld(handle);
    if (world == nullptr) return -1;
    return addDistanceJoint(world, a, b, px, py, pz, min_distance, max_distance);
}

int32_t mk_phys_joint_count(void* handle) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    int32_t count = 0;
    for (const JointRec& joint : world->constraints) {
        if (joint.alive) ++count;
    }
    return count;
}

int32_t mk_phys_remove_joint(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    return removeJoint(world, index) ? 1 : 0;
}

int32_t mk_phys_joint_alive(void* handle, int32_t index) {
    World* world = asWorld(handle);
    if (world == nullptr) return 0;
    if (index < 0 || index >= static_cast<int32_t>(world->constraints.size())) return 0;
    return world->constraints[static_cast<size_t>(index)].alive ? 1 : 0;
}

}  // extern "C"
