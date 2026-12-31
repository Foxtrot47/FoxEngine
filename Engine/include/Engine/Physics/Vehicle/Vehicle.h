#pragma once
#include <array>
#include <memory>
#include <string>
#include <vector>
#include <DirectXMath.h>
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Surface.h"
#include "Engine/Physics/Vehicle/AeroModel.h"
#include "Engine/Physics/Vehicle/GamepadSteering.h"
#include "Engine/Physics/Vehicle/TireModel.h"
#include "Engine/Physics/Vehicle/VehicleDesc.h"

namespace SE {

// Driver controls, already filtered (pedal maps and reverse logic belong to
// the caller), except a thumbstick's steer with gamepadSteering set.
struct VehicleInput
{
    float throttle  = 0.0f; // 0..1
    float brake     = 0.0f; // 0..1
    float steer     = 0.0f; // -1..1 of full lock, + = right
    float handbrake = 0.0f; // 0..1
    bool  gamepadSteering = false; // steer is a raw thumbstick or keys for GamepadSteering
};

struct WheelTelemetry
{
    bool  contact     = false;
    float compression = 0.0f; // m from full droop
    float load        = 0.0f; // N
    float slipRatio   = 0.0f;
    float slipAngle   = 0.0f; // relaxed alpha, rad
    float longitudinalForce = 0.0f; // N
    float lateralForce      = 0.0f; // N
    float angularVelocity   = 0.0f; // rad/s
    float steerAngle        = 0.0f; // rad
    float camber            = 0.0f; // inclination to the road, rad; > 0 = top leaning toward +lateral
    DirectX::XMFLOAT3 contactPoint  = {}; // world-space contact patch
    DirectX::XMFLOAT3 contactNormal = { 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 slipVelocity  = {}; // world-space tread velocity relative to road (m/s)
    float slideSpeed     = 0.0f; // |slipVelocity|, m/s
    float suspensionVelocity = 0.0f; // m/s, > 0 compressing
    float smokeIntensity = 0.0f; // 0..1 from the tread's sliding heat (lockup, wheelspin, slide)
    float availableForce = 0.0f; // N, peak lateral force the tire can carry at its load
    float tireDeflection    = 0.0f; // m, radial (load / vertical stiffness)
    float grip              = 1.0f; // surface grip under the tread (load-weighted)
    float digDepth          = 0.0f; // m dug into a loose granular surface (gravel/dirt)
    SurfaceId surface       = k_defaultSurface; // under the tread centre
};

struct VehicleTelemetry
{
    float speed      = 0.0f; // m/s along the chassis forward axis
    float engineRpm  = 0.0f;
    int   gear       = 1;    // -1 = reverse, 0 = neutral, 1..n forward
    float clutch     = 0.0f; // engagement 0..1
    float throttle   = 0.0f; // effective (after limiter/idle control)
    float throttlePedal = 0.0f; // the driver's pedal, or the electronic downshift blip
    float brake      = 0.0f; // the driver's pedal
    float transmissionRpm    = 0.0f; // gearbox output shaft: driven wheels' mean speed x final drive
    float transmissionTorque = 0.0f; // N·m through the clutch: > 0 driving, < 0 engine braking
    bool  shifting   = false;
    bool  tractionControlActive = false;
    float tractionControlCut = 0.0f; // 0..1 share of the throttle traction control takes away
    bool  absActive  = false;
    DirectX::XMFLOAT3 acceleration = {}; // chassis-space, m/s^2 (x right, y up, z forward)
    float downforceFront  = 0.0f; // N, aero -Y force at the front axle (lever rule)
    float downforceRear   = 0.0f; // N
    float drag            = 0.0f; // N, aero force against chassis forward
    float wake            = 0.0f; // strongest slipstream, 0..1
    float rideHeightFront = 0.0f; // m, aero reference plane above ground at the axle
    float rideHeightRear  = 0.0f; // m
    std::array<WheelTelemetry, VehicleDesc::WheelCount> wheels;
};

class Vehicle;

// Drives a vehicle from inside the physics step (an AI driver): called at the
// start of each of the vehicle's fixed steps to write its controls, the same
// VehicleInput a player's input sets, so it gets no physics a player does not.
// It may select gears (SelectGear) as a driver's lever would.
class VehicleController
{
public:
    virtual ~VehicleController() = default;
    virtual void Drive(Vehicle& vehicle, const PhysicsWorld& world, float dt, VehicleInput& input) = 0;
};

// Wheeled vehicle simulated on top of a Jolt chassis body. Jolt integrates
// the chassis and handles its collisions; this class owns everything at the
// wheels: suspension (spring, dampers, bump stops, anti-roll bars) on an
// unsprung wheel mass, a radial tire spring/damper in contact with the
// ground, slip (longitudinal solved implicitly with wheel spin, lateral
// through a relaxation length), slip-curve tires (TireModel), aero
// (AeroModel), brakes with ABS, and the drivetrain (engine, launch clutch,
// gearbox, limited-slip differential, traction control) integrated in
// sub-steps of each fixed physics step.
//
// Ground contact: each fixed step casts a grid of rays per wheel (lines
// across the tread x rows along its circumference) at the wheel's position at
// the end of the step; the previous step's grid is its start. Sub-steps
// interpolate the ground between the two, so a kerb edge or a bump reaches
// the tire spring as the wheel rolls over it rather than once per step. Each
// line follows the highest point under the tire's circle (rigid envelope),
// and the surfaces' procedural bumps are evaluated per sub-step at the
// contact points. Surface grip scales the tire forces; rolling resistance
// drags against the contact patch's motion and sink lowers the ground.
class Vehicle final : public PhysicsStepListener
{
public:
    static constexpr int k_subSteps = 20;
    static constexpr int k_contactLines = 3; // across the tread
    static constexpr int k_contactRows  = 3; // along the tire's circumference
    static constexpr int k_contactSamples = k_contactLines * k_contactRows;

    Vehicle() = default;
    ~Vehicle() override;
    Vehicle(const Vehicle&) = delete;
    Vehicle& operator=(const Vehicle&) = delete;

    // Creates the chassis body at the transform's position/orientation (the
    // vehicle origin sits on the ground plane) with the suspension at its
    // static design position. transform/body are mirrored by the world and
    // must outlive the vehicle.
    bool Init(PhysicsWorld& world, const VehicleDesc& desc, TransformComponent* transform,
              RigidBodyComponent* body, std::string* error = nullptr);
    void Shutdown();

    // Ground surface properties by SurfaceId (the level's table); null = defaults.
    void SetSurfaces(std::shared_ptr<const SurfaceTable> surfaces) { m_surfaces = std::move(surfaces); }

    void SetInput(const VehicleInput& input)
    {
        m_input = input;
        if (!input.gamepadSteering) // else turned by the step that filters it
            m_steeringWheel = input.steer;
    }
    // While set, the controller writes the input at the start of every
    // physics step (SetInput is overridden). Not owned; null hands control back.
    void SetController(VehicleController* controller) { m_controller = controller; }
    VehicleController* GetController() const { return m_controller; }
    const VehicleInput& GetInput() const { return m_input; }
    void SetSteeringWheel(float steer) { m_steeringWheel = steer; }
    float GetSteeringWheel() const { return m_steeringWheel; }

    // Shifting interrupts drive for the gearbox shift time.
    void ShiftUp();
    void ShiftDown();
    void SelectGear(int gear); // -1 = reverse, 0 = neutral, 1..n
    void SetAutomatic(bool automatic) { m_automatic = automatic; }
    bool IsAutomatic() const { return m_automatic; }

    // Driver aids. Traction control runs on a 0..k_maxTcLevel GT3 scale
    // (0 = off, 1 = minimal race slip control, k_defaultTcLevel = balanced,
    // k_maxTcLevel = maximum wet/beginner intervention at the cost of exit speed).
    static constexpr int k_maxTcLevel     = 10;
    static constexpr int k_defaultTcLevel = 5;
    void SetTractionControl(bool enabled);
    void SetTractionControlLevel(int level);
    void SetAbs(bool enabled) { m_abs = enabled; }
    bool IsTractionControlEnabled() const { return m_tcLevel > 0; }
    int  GetTractionControlLevel() const { return m_tcLevel; }
    bool IsAbsEnabled() const { return m_abs; }

    // Teleports upright to the given ground position/heading and clears all
    // dynamic state (recovery after a crash or flip).
    void Reset(DirectX::XMFLOAT3 groundPosition, float yawDeg);

    const VehicleTelemetry& GetTelemetry() const { return m_telemetry; }
    const VehicleDesc&      GetDesc() const { return m_desc; }
    const TireModel&        GetTire(int wheel) const { return m_tires[static_cast<size_t>(wheel)]; }
    BodyHandle              GetBody() const { return m_body; }

    // Wheel pose in vehicle space (suspension travel, steering, spin), for
    // rendering on top of the chassis transform.
    DirectX::XMMATRIX GetWheelLocalMatrix(int wheel) const;
    // Upright pose: the wheel pose without spin (brake calipers).
    DirectX::XMMATRIX GetSpindleLocalMatrix(int wheel) const;
    // Steering wheel pose in vehicle space (pivot + rotation around column axis).
    DirectX::XMMATRIX GetSteeringWheelLocalMatrix() const;

    void OnPhysicsStep(PhysicsWorld& world, float dt) override;

private:
    struct WheelState
    {
        float omega      = 0.0f;
        float spinAngle  = 0.0f;
        float slipRatio  = 0.0f;
        float tanSlip    = 0.0f; // relaxed tan(alpha)
        float compression = 0.0f; // suspension, m from full droop
        float compressionRate = 0.0f; // m/s, > 0 compressing
        float preload    = 0.0f;
        float restRadius = 0.0f; // unloaded tire radius at rest
        float freeRadius = 0.0f; // the same, grown with the wheel's speed
        float staticLoad = 0.0f; // N, corner weight at rest
        float steer      = 0.0f;
        float camber     = 0.0f; // TireInput::camber
        float load       = 0.0f; // N, tire normal force (this sub-step; the step mean after it)
        float grip       = 1.0f; // surface grip under the loaded lines
        float resistance = 0.0f; // surface rolling resistance per N of load (load-weighted)
        float digDepth   = 0.0f; // m dug into loose gravel/dirt by low-speed wheelspin
        bool  contact    = false; // the ground is within reach this step
        float fx = 0.0f, fy = 0.0f;
        float topVelocityUp = 0.0f; // chassis velocity along its up axis at the suspension top, last step
        float chassisAccelUp = 0.0f; // its acceleration over the last step
    };

    // One ray of a wheel's contact grid. ground is the suspension compression
    // at which the tire's circle would just touch the hit (lower = farther).
    struct ContactSample
    {
        bool  hit = false;
        float ground = 0.0f;
        DirectX::XMFLOAT3 point = {};
        SurfaceId surface = k_defaultSurface;
    };
    using ContactGrid = std::array<ContactSample, k_contactSamples>; // line-major

    // One wheel's contact for the current step.
    struct WheelContact
    {
        DirectX::XMVECTOR hub = {};
        DirectX::XMVECTOR point = {};
        DirectX::XMVECTOR forward = {};
        DirectX::XMVECTOR lateral = {};
        float vx = 0.0f, vy = 0.0f;
        PhysicsWorld::RaycastHit hit; // centre ray at the step's end (or nearest hit)
        ContactGrid start, end;       // grid at the step's start and end
        std::array<float, k_contactLines> lineRate = {}; // m/s change of each line's envelope
        DirectX::XMFLOAT3 predictedTop = {}; // suspension top at the end of the step
        bool history = false;                // `end` of the last step is this step's start
    };

    // Driver and drivetrain values prepared once per fixed step.
    struct StepState
    {
        float throttle = 0.0f;
        float brake = 0.0f;
        float handbrake = 0.0f;
        float clutch = 0.0f;
        float ratio = 0.0f; // signed crank-to-axle, 0 while shifting
        float revMatchOmega = 0.0f; // target crank rad/s during a downshift blip (0 otherwise)
        float drivenInertia = 1.0f;
        int   drivenLeft = 0;
        int   drivenRight = 1;
        bool  shifting = false;
    };

    float EngineTorque(float omega, float throttle) const;
    float GearRatio(int gear) const; // signed, crank-to-axle, includes final drive
    // drivelineRpm from the driven wheels' spin, roadRpm from the road speed (the
    // faster of the driven and the free-rolling wheels): downshifts never over-rev
    // on a locked or airborne driven axle.
    void  UpdateGearbox(float dt, float drivelineRpm, float roadRpm);
    bool  AdvanceShiftTimer(float dt);
    void  TryAutomaticShift(float drivelineRpm, float roadRpm);
    bool  CanDownshift(float roadRpm) const;
    void  UpdateGamepadSteering(const PhysicsWorld::BodyState& state, float dt,
                                DirectX::FXMVECTOR right, DirectX::FXMVECTOR fwd);
    void  ComputeSteering();
    void  ResetState();

    void PrepareDrivetrain(float dt, float yawRate, StepState& out);
    // Casts one contact grid below `top` (the suspension top); returns whether
    // anything was hit, `nearest` holding the centre ray's hit or else the first.
    bool CastGrid(PhysicsWorld& world, int wheel, DirectX::XMVECTOR top, DirectX::XMVECTOR up,
                  DirectX::XMVECTOR wheelForward, DirectX::XMVECTOR wheelLateral, ContactGrid& out,
                  PhysicsWorld::RaycastHit& nearest) const;
    void SampleContacts(PhysicsWorld& world, float dt, DirectX::XMVECTOR position, DirectX::XMVECTOR rotation,
                        DirectX::XMVECTOR right, DirectX::XMVECTOR up, DirectX::XMVECTOR fwd);
    void SolveWheelDynamics(float dt, const StepState& step);
    void IntegrateSuspension(float h, float fraction);
    void ApplyWheelForces(PhysicsWorld& world, DirectX::XMVECTOR up, float dt);
    const SurfaceProperties& Surface(SurfaceId id) const;
    void ApplyAerodynamics(PhysicsWorld& world, DirectX::XMVECTOR position, DirectX::XMVECTOR rotation);
    void UpdateTelemetry(const PhysicsWorld::BodyState& state, float dt,
                         DirectX::XMVECTOR right, DirectX::XMVECTOR up, DirectX::XMVECTOR fwd,
                         const StepState& step);
    float PatchSpeed(int wheel) const; // m/s, last sampled contact

    float RevLimitedThrottle(float engineRpm);
    float TractionControlFactor(float dt, int drivenLeft, int drivenRight, float yawRate, float requestedThrottle);
    void  UpdateAbsWheel(int wheel, float h, float brake);
    float IdleThrottle(float throttle, float engineRpm) const;
    float LaunchClutch(float engineRpm, float ratio, float throttle, float drivelineOmega) const;

    void  ComputeLowSpeedDamping();
    void  ComputeWheelTorques(float h, const StepState& step);
    float IntegrateSubstep(float dt, const StepState& step, float engineOmega);
    float ClutchTorqueForSubstep(float h, const StepState& step, float engineOmega,
                                 float engineTorque) const;
    void  DistributeDifferential(float h, const StepState& step, float clutchTorque);
    void  IntegrateWheelSpeeds(float h);

    PhysicsWorld*      m_world = nullptr;
    BodyHandle         m_body  = k_invalidBody;
    TransformComponent* m_transform = nullptr;
    RigidBodyComponent* m_rigidBody = nullptr;
    VehicleDesc        m_desc;
    std::shared_ptr<const SurfaceTable> m_surfaces;
    std::vector<TireModel> m_tires;
    std::array<WheelState, VehicleDesc::WheelCount> m_wheels;

    // Per-step scratch.
    std::array<WheelContact, VehicleDesc::WheelCount> m_contacts;
    std::array<float, VehicleDesc::WheelCount> m_rateAtStart = {}; // compression rate before the sub-steps
    std::array<float, VehicleDesc::WheelCount> m_loadSum = {};     // sums over the step's sub-steps
    std::array<float, VehicleDesc::WheelCount> m_gripLoadSum = {};
    std::array<float, VehicleDesc::WheelCount> m_resistanceLoadSum = {};
    float m_gravityUp = 0.0f; // gravity along the chassis up axis this step (< 0 upright)
    std::array<float, VehicleDesc::WheelCount> m_latDamping = {};
    std::array<float, VehicleDesc::WheelCount> m_externalTorque = {};
    std::array<float, VehicleDesc::WheelCount> m_brakeTorque = {};
    std::array<float, VehicleDesc::WheelCount> m_forceSlope = {};
    std::array<float, VehicleDesc::WheelCount> m_fxSum = {};
    std::array<float, VehicleDesc::WheelCount> m_fySum = {};
    AeroInput  m_aeroInput;
    AeroForces m_aeroForces;

    VehicleInput     m_input;
    VehicleController* m_controller = nullptr;
    GamepadSteering  m_gamepadSteering;
    float            m_steer = 0.0f; // -1..1 of full lock, applied this step
    float            m_steeringWheel = 0.0f; // -1..1, + = right (clockwise)
    VehicleTelemetry m_telemetry;
    bool  m_automatic   = true;
    int   m_gear        = 1;
    int   m_pendingGear = 1;
    float m_shiftTimer  = 0.0f;
    float m_blipTimer   = 0.0f; // electronic downshift throttle auto-blip
    float m_autoShiftHold = 0.0f;
    float m_engineOmega = 0.0f;
    float m_clutchTorque = 0.0f; // N·m at the crank, mean over the last step's sub-steps
    bool  m_limiterCut  = false;
    int   m_tcLevel     = k_defaultTcLevel; // 0 = off, 1..k_maxTcLevel
    int   m_lastTcLevel = k_defaultTcLevel; // restored by SetTractionControl(true)
    bool  m_abs         = true;
    float m_tcFactor    = 1.0f;
    std::array<float, VehicleDesc::WheelCount> m_absFactor = { 1.0f, 1.0f, 1.0f, 1.0f };
    // Sliding friction power heating each tread, W, low-passed (smoke builds up and lingers).
    std::array<float, VehicleDesc::WheelCount> m_slideHeat = {};
    DirectX::XMFLOAT3 m_prevVelocity = {};
};

} // namespace SE
