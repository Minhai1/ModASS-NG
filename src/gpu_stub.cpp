#include "gpu_compositor.hpp"

#ifndef _WIN32

namespace modass::detail {

bool d3d11_compositor_available() { return false; }

bool composite_d3d11(int, int, Color, const std::vector<CompositeCommand>&,
                     Image&, std::string& error) {
    error = "D3D11 backend is only available on Windows";
    return false;
}

}  // namespace modass::detail

#endif
