#pragma once
#include <string>

namespace SE {

struct ShaderDefine
{
    std::string name;
    std::string value;
};

enum class ShaderStage { Vertex, Pixel, Compute };

} // namespace SE
