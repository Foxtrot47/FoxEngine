#include "Engine/AI/Traffic.h"
#include "Engine/AI/TrackNav.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace SE {
namespace {

constexpr float k_accelerationSmoothing = 0.1f; // s time constant of the acceleration estimate

float Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

} // namespace

Traffic::Traffic(std::shared_ptr<const TrackNav> track) : m_track(std::move(track)) {}

void Traffic::SetVehicles(const std::vector<const Vehicle*>& vehicles)
{
    std::vector<Tracked> tracked;
    tracked.reserve(vehicles.size());
    for (const Vehicle* vehicle : vehicles)
    {
        const auto known = std::find_if(m_tracked.begin(), m_tracked.end(),
                                        [vehicle](const Tracked& t) { return t.vehicle == vehicle; });
        if (known != m_tracked.end())
        {
            tracked.push_back(*known);
            continue;
        }
        Tracked t;
        t.vehicle = vehicle;
        const std::vector<XMFLOAT3>& hull = vehicle->GetDesc().chassis.hullPoints;
        if (!hull.empty())
        {
            t.minX = t.minZ = 1.0e9f;
            t.maxX = t.maxZ = -1.0e9f;
            for (const XMFLOAT3& p : hull)
            {
                t.minX = (std::min)(t.minX, p.x);
                t.maxX = (std::max)(t.maxX, p.x);
                t.minZ = (std::min)(t.minZ, p.z);
                t.maxZ = (std::max)(t.maxZ, p.z);
            }
        }
        tracked.push_back(t);
    }
    m_tracked = std::move(tracked);
    m_cars.clear();
    m_step = ~0ull;
}

void Traffic::Update(const PhysicsWorld& world, float dt)
{
    if (m_step == world.StepCount())
        return;
    m_step = world.StepCount();
    m_cars.clear();
    const TrackPath& main = m_track->Main();
    for (Tracked& t : m_tracked)
    {
        const PhysicsWorld::BodyState body = world.GetBodyState(t.vehicle->GetBody());
        const TrackProjection p = main.Project(body.position, t.hint);
        t.hint = p.segment;
        const TrackStation station = main.Sample(p.s);
        const XMVECTOR rotation = XMLoadFloat4(&body.rotation);
        const XMVECTOR forward = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation);
        const XMVECTOR trackForward = XMLoadFloat3(&station.forward);
        const XMVECTOR trackRight = XMLoadFloat3(&station.right);
        const XMVECTOR velocity = XMLoadFloat3(&body.linearVelocity);

        TrafficCar car;
        car.vehicle = t.vehicle;
        car.s = p.s;
        car.lateral = p.lateral;
        car.speed = Dot(velocity, trackForward);
        car.lateralSpeed = Dot(velocity, trackRight);
        car.heading = atan2f(Dot(forward, trackRight), Dot(forward, trackForward));
        if (t.seen && dt > 0.0f)
        {
            const float raw = (car.speed - t.speed) / dt;
            t.acceleration += (raw - t.acceleration) * (std::min)(dt / k_accelerationSmoothing, 1.0f);
        }
        t.speed = car.speed;
        t.seen = true;
        car.acceleration = t.acceleration;

        // Hull box turned by the heading: a corner (x right, z forward) lies
        // z cos h - x sin h along the track and z sin h + x cos h to its right.
        const float c = cosf(car.heading), sn = sinf(car.heading);
        float minS = 1.0e9f, maxS = -1.0e9f, minN = 1.0e9f, maxN = -1.0e9f;
        for (float x : { t.minX, t.maxX })
            for (float z : { t.minZ, t.maxZ })
            {
                const float ds = z * c - x * sn, dn = z * sn + x * c;
                minS = (std::min)(minS, ds);
                maxS = (std::max)(maxS, ds);
                minN = (std::min)(minN, dn);
                maxN = (std::max)(maxN, dn);
            }
        car.front = maxS;
        car.rear = -minS;
        car.left = -minN;
        car.right = maxN;
        m_cars.push_back(car);
    }
}

const TrafficCar* Traffic::Find(const Vehicle* vehicle) const
{
    for (const TrafficCar& car : m_cars)
        if (car.vehicle == vehicle)
            return &car;
    return nullptr;
}

} // namespace SE
