#include "picture_shape.h"
#include <algorithm>
#include <cmath>

// The pure sizes of Extension/Rendering/picture_shape.h, apart from the windows they size, so the plugin tests build them.
namespace dingosdk::picture_shape {
Size fitted(float aspect, Size monitor) noexcept {
    if (!(aspect > 0.1f) || monitor.width <= 0 || monitor.height <= 0) return {};
    const float screen = static_cast<float>(monitor.width) / static_cast<float>(monitor.height);
    Size s;
    if (aspect <= screen) {
        s.height = monitor.height & ~1;
        s.width = std::min(static_cast<int>(std::lround(static_cast<float>(monitor.height) * aspect * 0.5f)) * 2, monitor.width & ~1);
    } else {
        s.width = monitor.width & ~1;
        s.height = std::min(static_cast<int>(std::lround(static_cast<float>(monitor.width) / aspect * 0.5f)) * 2, monitor.height & ~1);
    }
    return s;
}

Size in_pixels(Size window, Size seen, Size pixels) noexcept {
    if (window.width <= 0 || window.height <= 0 || seen.width <= 0 || seen.height <= 0 || pixels.width < 2 || pixels.height < 2 || seen == pixels)
        return window;
    const auto scaled = [](int side, int seen_side, int pixel_side) {
        const double exact = static_cast<double>(side) * static_cast<double>(pixel_side) / static_cast<double>(seen_side);
        return std::clamp(static_cast<int>(std::lround(exact * 0.5)) * 2, 2, pixel_side & ~1);
    };
    return {scaled(window.width, seen.width, pixels.width), scaled(window.height, seen.height, pixels.height)};
}
} // namespace dingosdk::picture_shape
