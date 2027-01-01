#include "vulkan-probe.hpp"

namespace vulkan_probe {

bool supports_video_encode(std::string_view render_node, std::string_view codec) {
  return false;
}

bool supports_hevc_main10_encode(std::string_view render_node) {
  return false;
}

} // namespace vulkan_probe
