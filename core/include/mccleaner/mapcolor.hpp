#pragma once

#include <cstdint>
#include <string_view>

namespace mccleaner {

std::uint8_t blockNameToMapColorId(std::string_view blockName);
std::uint32_t mapColorShadeRgba(std::uint8_t colorId, std::uint8_t shade);
bool isWaterMapColor(std::uint8_t colorId);

} // namespace mccleaner
