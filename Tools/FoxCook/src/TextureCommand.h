#pragma once
#include <string>
#include <vector>

// `FoxCook texture`: image files to block-compressed DDS with mips. Paths are relative to the
// working directory; no project is needed. Returns the process exit code.
int CommandTexture(const std::vector<std::string>& args);
