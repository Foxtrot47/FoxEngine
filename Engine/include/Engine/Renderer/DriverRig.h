#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "Engine/Renderer/Mesh.h"

namespace SE {

// The driver whose arms follow the steering wheel ("visual"/"driver"/"rig" of a
// vehicle definition): geometry with up to three bone weights per vertex and one
// set of bone matrices per few degrees of steering wheel. Skinned on the CPU
// into a dynamic mesh, only when the wheel has moved.
class DriverRig
{
public:
    bool Load(const std::string& path, std::string& error);

    // The posable mesh, straight ahead. `bindPose` is the driver's glTF mesh: its
    // submeshes (same order) give the materials. Null when they do not match.
    std::shared_ptr<Mesh> CreateMesh(ID3D11Device* device, const Mesh& bindPose);
    // Moves the arms to a steering wheel angle in degrees, + = right.
    void SetAngle(ID3D11DeviceContext* ctx, float degrees);

private:
    struct Vertex // driver.rig record
    {
        float   position[3], normal[3], uv[2], tangent[3], bitangent[3];
        uint8_t bone[4], weight[4];
    };
    static_assert(sizeof(Vertex) == 64, "driver.rig vertex record");
    struct Part
    {
        std::vector<Vertex>   vertices;
        std::vector<uint32_t> indices;
    };

    std::vector<DirectX::XMFLOAT4X3> PoseAt(float degrees) const;
    void Skin(const Part& part, const std::vector<DirectX::XMFLOAT4X3>& bones, AABB& bounds);

    std::vector<Part>                m_parts;
    std::vector<DirectX::XMFLOAT4X3> m_poses; // pose x bone
    uint32_t                         m_boneCount = 0;
    uint32_t                         m_poseCount = 0;
    uint32_t                         m_centerPose = 0;
    float                            m_degreesPerPose = 1.0f;
    float                            m_angle = 0.0f;
    std::shared_ptr<Mesh>            m_mesh;
    std::vector<MeshVertexPos>       m_positions; // skinning scratch
    std::vector<MeshVertexAttrs>     m_attributes;
};

} // namespace SE
