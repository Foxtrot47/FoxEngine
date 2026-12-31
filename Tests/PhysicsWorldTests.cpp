#include "Engine/Physics/PhysicsWorld.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace DirectX;

namespace {
void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

bool Near(float a, float b, float tolerance) { return std::fabs(a - b) < tolerance; }

// 60x60 slab whose top face is at y = 0.
SE::OBB Floor() { return SE::OBB::FromAABB({ -30.0f, -0.5f, -30.0f }, { 30.0f, 0.0f, 30.0f }); }

void Simulate(SE::PhysicsWorld& world, float seconds, float frameDt = 1.0f / 60.0f)
{
    for (float t = 0.0f; t < seconds; t += frameDt)
        world.Step(frameDt);
}

void TestBallSettlesOnFloor()
{
    SE::PhysicsWorld world;
    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.restitution = 0.0f;
    t.position = { 0.0f, 5.0f, 0.0f };
    world.AddSphere(&t, &rb, 1.0f);
    world.AddStaticBox(Floor());

    Simulate(world, 0.5f);
    Require(t.position.y < 5.0f && rb.velocity.y < 0.0f, "ball falls and mirrors velocity");
    Simulate(world, 3.0f);
    Require(Near(t.position.y, 1.0f, 0.02f), "ball rests with its radius on the floor top");
    Require(Near(rb.velocity.y, 0.0f, 0.05f), "resting ball has no vertical velocity");
}

// Component edits between steps (tooling teleports, gravity toggle,
// velocity) must reach the simulation.
void TestComponentEditsArePushed()
{
    SE::PhysicsWorld world;
    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    t.position = { 0.0f, 10.0f, 0.0f };
    world.AddSphere(&t, &rb, 1.0f);
    world.AddStaticBox(Floor());
    Simulate(world, 0.5f);

    t.position = { 5.0f, 20.0f, -3.0f };
    rb.velocity = { 0.0f, 0.0f, 0.0f };
    rb.useGravity = false;
    Simulate(world, 1.0f);
    Require(Near(t.position.x, 5.0f, 1e-3f) && Near(t.position.y, 20.0f, 1e-3f) &&
            Near(t.position.z, -3.0f, 1e-3f), "teleport sticks and gravity toggle holds it");

    rb.velocity = { 2.0f, 0.0f, 0.0f };
    Simulate(world, 1.0f);
    Require(Near(t.position.x, 7.0f, 0.1f), "velocity edit drives the body");

    t.eulerDeg = { 10.0f, 20.0f, 30.0f };
    rb.velocity = { 0.0f, 0.0f, 0.0f };
    world.Step(0.0f);
    Require(Near(t.eulerDeg.x, 10.0f, 0.01f) && Near(t.eulerDeg.y, 20.0f, 0.01f) &&
            Near(t.eulerDeg.z, 30.0f, 0.01f), "euler angles round-trip through the simulation");
}

// A box tilted about Z (top normal leaning toward -X) must send a ball
// downhill toward -X; a transposed axis conversion would roll it to +X.
void TestTiltedBoxOrientation()
{
    SE::PhysicsWorld world;
    const float angle = XMConvertToRadians(25.0f);
    SE::OBB ramp;
    ramp.center      = { 0.0f, 0.0f, 0.0f };
    ramp.halfExtents = { 20.0f, 0.5f, 20.0f };
    ramp.axes[0] = { cosf(angle), sinf(angle), 0.0f };
    ramp.axes[1] = { -sinf(angle), cosf(angle), 0.0f };
    ramp.axes[2] = { 0.0f, 0.0f, 1.0f };
    world.AddStaticBox(ramp);

    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    t.position = { 0.0f, 3.0f, 0.0f };
    world.AddSphere(&t, &rb, 0.5f);
    Simulate(world, 1.5f);
    Require(t.position.x < -1.0f, "ball rolls down the tilted box toward -X");
    Require(std::fabs(t.position.z) < 0.05f, "no sideways drift on a pure Z tilt");
}

void TestRaycastReportsBodies()
{
    SE::PhysicsWorld world;
    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    t.position = { 10.0f, 1.0f, 0.0f };
    rb.useGravity = false;
    world.AddSphere(&t, &rb, 1.0f);
    world.AddStaticBox(Floor());
    world.Step(0.0f);

    SE::PhysicsWorld::RaycastHit hit;
    SE::Ray down;
    down.origin = { 0.0f, 10.0f, 0.0f };
    down.direction = { 0.0f, -1.0f, 0.0f };
    Require(world.Raycast(down, hit), "ray hits the floor");
    Require(hit.kind == SE::PhysicsWorld::RaycastHit::Kind::Box && !hit.transform, "floor is a static box");
    Require(Near(hit.t, 10.0f, 1e-3f) && Near(hit.point.y, 0.0f, 1e-3f), "floor hit distance");
    Require(Near(hit.normal.y, 1.0f, 1e-3f), "floor hit normal points up");

    SE::Ray sideways;
    sideways.origin = { 0.0f, 1.0f, 0.0f };
    sideways.direction = { 1.0f, 0.0f, 0.0f };
    Require(world.Raycast(sideways, hit), "ray hits the sphere");
    Require(hit.kind == SE::PhysicsWorld::RaycastHit::Kind::Sphere && hit.transform == &t,
            "sphere hit reports its transform");
    Require(Near(hit.t, 9.0f, 1e-3f) && Near(hit.normal.x, -1.0f, 1e-3f), "sphere hit geometry");
}

void TestCharacterLandsAndWalks()
{
    SE::PhysicsWorld world;
    world.AddStaticBox(Floor());
    SE::CharacterController cc;
    cc.position = { 0.0f, 3.0f, 0.0f };
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 120; ++i)
        world.StepCharacter(cc, { 0.0f, 0.0f, 0.0f }, dt);
    Require(Near(cc.position.y, 0.0f, 0.05f), "character feet land on the floor");
    Require(cc.isGrounded && Near(cc.velY, 0.0f, 1e-3f), "landed character is grounded");
    Require(cc.contactNormal.y > 0.9f, "ground contact normal points up");

    for (int i = 0; i < 60; ++i)
        world.StepCharacter(cc, { 4.0f, 0.0f, 0.0f }, dt);
    Require(Near(cc.position.x, 4.0f, 0.2f), "character walks at the wished speed");
    Require(Near(cc.position.y, 0.0f, 0.05f), "walking keeps the feet on the floor");

    cc.Jump();
    world.StepCharacter(cc, { 0.0f, 0.0f, 0.0f }, dt);
    Require(cc.position.y > 0.05f, "jump leaves the ground");
}

// Level geometry: a quad in engine winding (clockwise from above in LH
// space), placed with offset + non-uniform scale like a level mesh entity.
void TestStaticMeshCollider()
{
    const std::vector<XMFLOAT3> vertices = {
        { -10.0f, 0.0f, -10.0f }, { 10.0f, 0.0f, -10.0f }, { 10.0f, 0.0f, 10.0f }, { -10.0f, 0.0f, 10.0f } };
    const std::vector<uint32_t> indices = { 0, 3, 2, 0, 2, 1 };
    std::string error;
    auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(vertices, indices, &error);
    Require(collider != nullptr, "collider builds from triangles");

    SE::PhysicsWorld world;
    world.AddStaticMesh(collider, { 0.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 3.0f, 1.0f, 3.0f });
    SE::PhysicsWorld::RaycastHit hit;
    SE::Ray down;
    down.origin = { 25.0f, 10.0f, 0.0f }; // only inside the quad because of the 3x scale
    down.direction = { 0.0f, -1.0f, 0.0f };
    Require(world.Raycast(down, hit), "ray hits the scaled mesh from above");
    Require(hit.kind == SE::PhysicsWorld::RaycastHit::Kind::Mesh, "hit reports a mesh");
    Require(Near(hit.point.y, 2.0f, 1e-3f) && hit.normal.y > 0.99f, "mesh top face is at the placed height");

    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.restitution = 0.0f;
    t.position = { 0.0f, 6.0f, 0.0f };
    world.AddSphere(&t, &rb, 0.5f);
    Simulate(world, 3.0f);
    Require(Near(t.position.y, 2.5f, 0.03f), "ball rests on the mesh");
}

// Rays report the hit triangle's surface, the body's surface for triangles
// without one, and can skip vehicle chassis bodies.
void TestSurfacesAndVehicleFilter()
{
    const SE::SurfaceId kerb = SE::InternSurface("physics_test_kerb");
    const SE::SurfaceId grass = SE::InternSurface("physics_test_grass");
    Require(SE::InternSurface("physics_test_kerb") == kerb && kerb != SE::k_defaultSurface,
            "surface names intern to stable ids");
    // Two quads side by side: x < 0 kerb, x > 0 unnamed (the body's grass).
    const std::vector<XMFLOAT3> vertices = {
        { -10.0f, 0.0f, -10.0f }, { 0.0f, 0.0f, -10.0f }, { 0.0f, 0.0f, 10.0f }, { -10.0f, 0.0f, 10.0f },
        { 0.0f, 0.0f, -10.0f }, { 10.0f, 0.0f, -10.0f }, { 10.0f, 0.0f, 10.0f }, { 0.0f, 0.0f, 10.0f } };
    const std::vector<uint32_t> indices = { 0, 3, 2, 0, 2, 1, 4, 7, 6, 4, 6, 5 };
    std::string error;
    auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(
        vertices, indices, &error, { kerb, kerb, SE::k_defaultSurface, SE::k_defaultSurface });
    Require(collider != nullptr, "collider builds with triangle surfaces");

    SE::PhysicsWorld world;
    world.AddStaticMesh(collider, {}, {}, { 1.0f, 1.0f, 1.0f }, 0.8f, grass);
    SE::PhysicsWorld::RaycastHit hit;
    SE::Ray down;
    down.direction = { 0.0f, -1.0f, 0.0f };
    down.origin = { -5.0f, 5.0f, 0.0f };
    Require(world.Raycast(down, hit) && hit.surface == kerb, "ray reports the triangle's surface");
    down.origin = { 5.0f, 5.0f, 0.0f };
    Require(world.Raycast(down, hit) && hit.surface == grass, "unnamed triangles report the body's surface");

    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.useGravity = false;
    t.position = { 5.0f, 2.0f, 0.0f };
    SE::PhysicsWorld::ConvexBodyDesc chassis;
    chassis.hullPoints = { { -1, -0.5f, -1 }, { 1, -0.5f, -1 }, { -1, 0.5f, -1 }, { 1, 0.5f, -1 },
                           { -1, -0.5f, 1 },  { 1, -0.5f, 1 },  { -1, 0.5f, 1 },  { 1, 0.5f, 1 } };
    chassis.vehicleChassis = true;
    const SE::BodyHandle car = world.AddConvexBody(&t, &rb, chassis);
    Require(world.Raycast(down, hit) && hit.body == car, "rays hit a vehicle chassis by default");
    Require(world.Raycast(down, hit, 100.0f, SE::k_invalidBody, true) && hit.surface == grass,
            "wheel rays pass through vehicle chassis");
}

const XMFLOAT4 k_identity = { 0.0f, 0.0f, 0.0f, 1.0f };

float Length(const XMFLOAT3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

// A box swept along +X each frame must shove a resting ball, then stop
// exactly at its last target instead of coasting.
void TestKinematicBoxPushesSphere()
{
    SE::PhysicsWorld world;
    world.AddStaticBox(Floor());
    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.restitution = 0.0f;
    t.position = { 0.0f, 0.5f, 0.0f };
    world.AddSphere(&t, &rb, 0.5f);
    Simulate(world, 1.0f);
    const float startX = t.position.x;

    SE::PhysicsWorld::KinematicShape shape;
    shape.halfExtents = { 0.5f, 0.5f, 0.5f };
    const SE::BodyHandle box = world.AddKinematicBody(shape, { -2.0f, 0.5f, 0.0f }, k_identity);
    Require(box != SE::k_invalidBody, "kinematic box is added");
    const int frames = 90;
    for (int i = 1; i <= frames; ++i)
    {
        const float x = -2.0f + 3.0f * static_cast<float>(i) / frames;
        world.MoveKinematic(box, { x, 0.5f, 0.0f }, k_identity);
        world.Step(1.0f / 60.0f);
    }
    Simulate(world, 0.1f);
    Require(t.position.x > startX + 0.5f, "moving kinematic box pushes the ball along +X");

    const SE::PhysicsWorld::BodyState state = world.GetBodyState(box);
    Require(Near(state.position.x, 1.0f, 1e-3f) && Near(state.position.y, 0.5f, 1e-3f) &&
            Near(state.position.z, 0.0f, 1e-3f), "kinematic box ends at its last target");
    Require(Length(state.linearVelocity) < 1e-4f && Length(state.angularVelocity) < 1e-4f,
            "kinematic box stops once it reaches the target");
}

void TestKinematicRaycastAndRemove()
{
    SE::PhysicsWorld world;
    SE::TransformComponent owner;
    SE::PhysicsWorld::KinematicShape shape;
    shape.type   = SE::PhysicsWorld::KinematicShape::Type::Sphere;
    shape.radius = 1.0f;
    const SE::BodyHandle body =
        world.AddKinematicBody(shape, { 10.0f, 1.0f, 0.0f }, k_identity, 0.5f, 0.2f, &owner);
    Require(body != SE::k_invalidBody, "kinematic sphere is added");
    world.Step(0.0f);

    SE::PhysicsWorld::RaycastHit hit;
    SE::Ray sideways;
    sideways.origin = { 0.0f, 1.0f, 0.0f };
    sideways.direction = { 1.0f, 0.0f, 0.0f };
    Require(world.Raycast(sideways, hit), "ray hits the kinematic sphere");
    Require(hit.transform == &owner && !hit.dynamic && hit.body == body,
            "kinematic hit reports its owner and is not dynamic");
    Require(hit.kind == SE::PhysicsWorld::RaycastHit::Kind::Sphere && Near(hit.t, 9.0f, 1e-3f),
            "kinematic sphere hit geometry");

    world.RemoveBody(body);
    Require(!world.Raycast(sideways, hit), "removed kinematic body is no longer hit");
}

void TestKinematicTeleport()
{
    SE::PhysicsWorld world;
    SE::PhysicsWorld::KinematicShape shape;
    const SE::BodyHandle body = world.AddKinematicBody(shape, { 0.0f, 5.0f, 0.0f }, k_identity);
    const float s = std::sqrt(0.5f);
    const XMFLOAT4 yaw90 = { 0.0f, s, 0.0f, s };
    world.MoveKinematic(body, { 3.0f, 4.0f, -2.0f }, yaw90, true);
    SE::PhysicsWorld::BodyState state = world.GetBodyState(body);
    Require(Near(state.position.x, 3.0f, 1e-4f) && Near(state.position.y, 4.0f, 1e-4f) &&
            Near(state.position.z, -2.0f, 1e-4f), "teleport moves the body before any step");
    Require(Near(std::fabs(state.rotation.y), s, 1e-4f) && Near(std::fabs(state.rotation.w), s, 1e-4f),
            "teleport sets the rotation");
    Require(Length(state.linearVelocity) == 0.0f, "teleported body has no velocity");

    world.MoveKinematic(body, { 6.0f, 4.0f, -2.0f }, yaw90);
    state = world.GetBodyState(body);
    Require(Near(state.position.x, 3.0f, 1e-4f), "non-teleport move waits for the next step");
    world.Step(1.0f / 30.0f);
    state = world.GetBodyState(body);
    Require(Near(state.position.x, 6.0f, 1e-3f), "queued move is reached after the step");

    const SE::BodyHandle floor = world.AddStaticBox(Floor());
    world.MoveKinematic(floor, { 0.0f, 50.0f, 0.0f }, k_identity, true);
    Require(Near(world.GetBodyState(floor).position.y, -0.25f, 1e-4f),
            "MoveKinematic ignores non-kinematic bodies");
}

// A rising kinematic platform must lift the ball resting on it.
void TestKinematicPlatformCarriesSphere()
{
    SE::PhysicsWorld world;
    SE::PhysicsWorld::KinematicShape shape;
    shape.halfExtents = { 2.0f, 0.25f, 2.0f };
    const SE::BodyHandle platform = world.AddKinematicBody(shape, { 0.0f, 0.0f, 0.0f }, k_identity);
    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.restitution = 0.0f;
    t.position = { 0.0f, 0.8f, 0.0f };
    world.AddSphere(&t, &rb, 0.5f);
    Simulate(world, 1.0f);
    Require(Near(t.position.y, 0.75f, 0.03f), "ball rests on the kinematic platform");

    const int frames = 60;
    for (int i = 1; i <= frames; ++i)
    {
        world.MoveKinematic(platform, { 0.0f, 2.0f * static_cast<float>(i) / frames, 0.0f },
                            k_identity);
        world.Step(1.0f / 60.0f);
    }
    Simulate(world, 1.0f); // the platform stops abruptly; let the ball's hop settle
    Require(Near(t.position.y, 2.75f, 0.05f), "rising platform carries the ball up");
}

struct ContactRecorder : SE::PhysicsStepListener
{
    std::vector<SE::PhysicsContact> contacts;
    void OnPhysicsStep(SE::PhysicsWorld&, float) override {}
    void OnPhysicsContact(SE::PhysicsWorld&, const SE::PhysicsContact& contact) override
    {
        contacts.push_back(contact);
    }
};

// A ball landing on a many-triangle level mesh reports one contact with its
// impact speed, and rolling across further triangles does not report more.
void TestContactBeginsOncePerPair()
{
    std::vector<XMFLOAT3> vertices;
    std::vector<uint32_t> indices;
    const int cells = 20;
    for (int z = 0; z <= cells; ++z)
        for (int x = 0; x <= cells; ++x)
            vertices.push_back({ x - cells * 0.5f, 0.0f, z - cells * 0.5f });
    for (int z = 0; z < cells; ++z)
        for (int x = 0; x < cells; ++x)
        {
            const uint32_t i = static_cast<uint32_t>(z * (cells + 1) + x);
            const uint32_t row = cells + 1;
            indices.insert(indices.end(), { i, i + row, i + row + 1, i, i + row + 1, i + 1 });
        }
    auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(vertices, indices);
    Require(collider != nullptr, "grid collider builds");

    SE::PhysicsWorld world;
    const SE::BodyHandle ground =
        world.AddStaticMesh(collider, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f });
    ContactRecorder recorder;
    world.AddStepListener(&recorder);

    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.restitution = 0.0f;
    t.position = { -5.0f, 3.0f, 0.3f };
    const SE::BodyHandle ball = world.AddSphere(&t, &rb, 0.5f);
    Simulate(world, 1.0f);
    Require(recorder.contacts.size() == 1, "landing reports exactly one contact");

    const SE::PhysicsContact& c = recorder.contacts[0];
    const bool ballIsA = c.bodyA == ball;
    Require(ballIsA ? c.bodyB == ground : (c.bodyA == ground && c.bodyB == ball), "contact names both bodies");
    Require((ballIsA ? c.ownerA : c.ownerB) == &t, "ball side reports its transform");
    Require((ballIsA ? c.ownerB : c.ownerA) == nullptr, "level geometry has no owner");
    Require(Near(c.normal.y, ballIsA ? -1.0f : 1.0f, 0.01f), "normal points from A toward B");
    Require(Near(c.point.y, 0.0f, 0.05f), "contact point lies on the ground");
    // Fell 2.5 m: sqrt(2 * 9.81 * 2.5) = 7.0 m/s, closing along the normal.
    const float closing = c.relativeVelocity.x * c.normal.x + c.relativeVelocity.y * c.normal.y +
                          c.relativeVelocity.z * c.normal.z;
    Require(Near(closing, 7.0f, 0.3f), "relative velocity is the impact velocity");

    rb.velocity = { 4.0f, 0.0f, 0.0f };
    Simulate(world, 3.0f);
    Require(t.position.x > 2.0f, "ball rolled across many triangles");
    Require(recorder.contacts.size() == 1, "rolling on the same body reports no new contact");

    t.position = { -5.0f, 3.0f, 0.3f }; // lift off and land again
    rb.velocity = { 0.0f, 0.0f, 0.0f };
    Simulate(world, 1.0f);
    Require(recorder.contacts.size() == 2, "separating and landing again reports a new contact");
    world.RemoveStepListener(&recorder);
}

// Disconnected quads sharing edge positions (UV/normal splits on kerbs) must
// weld so a fast convex hull sliding across the seams takes no ghost impulse.
void TestConvexSlideOverUnweldedSeams()
{
    std::vector<XMFLOAT3> vertices;
    std::vector<uint32_t> indices;
    constexpr int k_strips = 60;
    constexpr float k_step = 0.66f;
    for (int i = 0; i < k_strips; ++i)
    {
        const float z0 = i * k_step;
        const float z1 = (i + 1) * k_step;
        const uint32_t base = static_cast<uint32_t>(vertices.size());
        vertices.push_back({ -2.0f, 0.0f, z0 });
        vertices.push_back({  2.0f, 0.0f, z0 });
        vertices.push_back({  2.0f, 0.0f, z1 });
        vertices.push_back({ -2.0f, 0.0f, z1 });
        indices.insert(indices.end(), { base, base + 3, base + 2, base, base + 2, base + 1 });
    }
    auto collider = SE::PhysicsWorld::BuildStaticMeshCollider(vertices, indices);
    Require(collider != nullptr, "unwelded strip collider builds");

    SE::PhysicsWorld world;
    world.AddStaticMesh(collider, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, 0.0f);

    SE::TransformComponent t;
    SE::RigidBodyComponent rb;
    rb.mass = 1000.0f;
    rb.friction = 0.0f;
    rb.restitution = 0.0f;
    t.position = { 0.0f, 0.0f, 2.0f };
    rb.velocity = { 0.0f, 0.0f, 0.0f };
    SE::PhysicsWorld::ConvexBodyDesc hull;
    hull.hullPoints = {
        { -0.5f, 0.0f, -1.0f }, { 0.5f, 0.0f, -1.0f }, { 0.5f, 0.0f, 1.0f }, { -0.5f, 0.0f, 1.0f },
        { -0.5f, 0.4f, -1.0f }, { 0.5f, 0.4f, -1.0f }, { 0.5f, 0.4f, 1.0f }, { -0.5f, 0.4f, 1.0f },
    };
    hull.centerOfMass = { 0.0f, 0.2f, 0.0f };
    hull.inertia = { 400.0f, 400.0f, 200.0f };
    hull.linearDamping = 0.0f;
    hull.angularDamping = 0.0f;
    Require(world.AddConvexBody(&t, &rb, hull) != SE::k_invalidBody, "convex sled added");

    Simulate(world, 0.25f);
    rb.velocity = { 0.0f, 0.0f, 45.0f };
    float maxAbsVy = 0.0f;
    for (int step = 0; step < 72; ++step)
    {
        world.Step(1.0f / 120.0f);
        maxAbsVy = (std::max)(maxAbsVy, std::fabs(rb.velocity.y));
    }
    Require(t.position.z > 25.0f, "sled crossed ~40 unwelded seams");
    Require(rb.velocity.z > 44.0f, "no ghost-edge braking impulse across seams");
    Require(maxAbsVy < 0.2f, "no ghost-edge vertical jolt across seams");
}
}

int main()
{
    TestBallSettlesOnFloor();
    TestComponentEditsArePushed();
    TestTiltedBoxOrientation();
    TestRaycastReportsBodies();
    TestCharacterLandsAndWalks();
    TestStaticMeshCollider();
    TestSurfacesAndVehicleFilter();
    TestKinematicBoxPushesSphere();
    TestKinematicRaycastAndRemove();
    TestKinematicTeleport();
    TestKinematicPlatformCarriesSphere();
    TestContactBeginsOncePerPair();
    TestConvexSlideOverUnweldedSeams();
    std::puts("PhysicsWorldTests: all thirteen groups passed");
    return 0;
}
