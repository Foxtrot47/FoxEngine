-- A glowing ball fired by Actors/FirstPersonPlayer.lua. It is a dynamic
-- sphere, so it bounces off the level and shoves every other dynamic body it
-- hits. The shooter sets self.ball.velocity right after spawning it. Its first
-- hard impact on static geometry leaves a scorch mark (a fox.decal).

local Projectile = fox.actor {
    components = {
        { name = "ball", type = "sphere", radius = 0.12, body = "dynamic", mass = 0.5,
          friction = 0.4, restitution = 0.45, color = vec3(0.9, 0.45, 0.1),
          emissive = vec3(6, 2.2, 0.5), cast_shadows = false },
    },
    properties = {
        { name = "lifetime", type = "number", default = 6, min = 0.1, max = 60,
          tooltip = "Seconds before the projectile removes itself." },
        { name = "cool_time", type = "number", default = 1.5, min = 0.01, max = 60,
          tooltip = "Seconds over which the glow fades after the first second." },
        { name = "scorch_speed", type = "number", default = 6, min = 0, max = 200,
          tooltip = "Impact speed in m/s from which the first hit leaves a scorch mark." },
        { name = "scorch_lifetime", type = "number", default = 20, min = 0, max = 600,
          tooltip = "Seconds a scorch mark stays (0 = until the scene reloads)." },
    },
}

local SCORCH_TEXTURE = "Assets/Particles/soft_circle.dds"
local SCORCH_COLOR = vec3(0.03, 0.025, 0.02)

local Block = require("Actors.Block")

local HOT = vec3(6, 2.2, 0.5)

-- Glow multiplier at age t: full for the first second, then fades to a dim ember.
function Projectile.glow_at(age, cool_time)
    local t = math.max(0, age - 1) / cool_time
    return math.max(0.08, 1 - t)
end

function Projectile:on_start()
    self.age = 0
    self.scorched = false
end

-- True for a hit on geometry that never moves: the level itself or a Block.
-- Projected decals stay where they were spawned, so crates and targets get none.
function Projectile.scorches(hit)
    return hit.entity == nil or (hit.actor ~= nil and hit.actor:is_a(Block))
end

-- Scorches the first static surface hit hard enough.
function Projectile:on_hit(hit)
    if self.scorched or hit.speed < self.scorch_speed then
        return
    end
    self.scorched = true
    if not Projectile.scorches(hit) then
        return
    end
    fox.decal.spawn(SCORCH_TEXTURE, hit.position, hit.normal, {
        size = 0.45 + math.min(hit.speed, 30) * 0.02,
        rotation = math.random() * 360,
        color = SCORCH_COLOR,
        roughness = 0.95,
        opacity = 0.9,
        lifetime = self.scorch_lifetime,
        fade_time = 3,
    })
end

function Projectile:on_update(dt)
    self.age = self.age + dt
    if self.age >= self.lifetime or self.transform.world_position.y < -50 then
        self:destroy()
        return
    end
    self.ball.emissive = HOT * Projectile.glow_at(self.age, self.cool_time)
end

return Projectile
