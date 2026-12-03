#include "Extension/UI/Overlay/picture_camera.h"

#include <cmath>
#include <cstdio>

// The camera a world shader's picture is found with (picture_camera.h): the renderer's own view while it is this picture's,
// and the guess otherwise.
namespace {
using namespace dingosdk::world_shader::detail;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
bool close_to(float a, float b) { return std::abs(a - b) < 1e-3f; }

RenderedView view_at(std::uint64_t age_ms, float fov = 60.0f) {
    RenderedView v;
    // Right (1,0,0), up (0,1,0), back (0,0,1), the eye at (10, 2, -5).
    v.camera = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 2, -5, 1};
    v.vertical_fov = fov;
    v.age_ms = age_ms;
    return v;
}
} // namespace

int main() {
    {
        // At 60 frames a second, a view from this frame or the one before is taken, rows in the shader's order.
        const auto got = rendered_picture_camera(view_at(10), 16.7, 1080.0f);
        expect(got.has_value(), "a view 10 ms old at 60 a second is used");
        if (got) {
            const CameraRows want{1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 2, -5};
            bool same = true;
            for (std::size_t i = 0; i < want.size(); ++i) same = same && close_to(got->camera[i], want[i]);
            expect(same, "the rows are right, up, back and the eye, without the matrix's fourth column");
            // 60 degrees tall over 1080 pixels: 540 / tan(30 degrees).
            expect(close_to(got->focal, 540.0f / std::tan(3.14159265f / 6.0f)), "the focal length comes from the view's own field of view");
        }
    }
    {
        // A stale one is not this picture's: the guess is used.
        expect(!rendered_picture_camera(view_at(60), 16.7, 1080.0f), "a view 60 ms old at 60 a second is not used");
        expect(!rendered_picture_camera(view_at(300), 100.0, 1080.0f), "nor one over 250 ms old, however slow the frames");
    }
    {
        // At 20 frames a second (50 ms a frame) the last frame's view is up to about 50 ms old: still taken every frame, not
        // only on the frames it happens to be under 40 ms.
        expect(rendered_picture_camera(view_at(55), 50.0, 1080.0f).has_value(), "at 20 a second a view a frame old is used");
        expect(rendered_view_limit_ms(50.0) == 125, "two and a half frames at 50 ms");
        expect(rendered_view_limit_ms(4.0) == 40, "at least 40 ms, at a high frame rate");
        expect(rendered_view_limit_ms(1000.0) == 250, "at most 250 ms");
        expect(rendered_view_limit_ms(std::nan("")) == 40, "an unknown frame time gives the least");
    }
    {
        // A view that is not sound is not used.
        expect(!rendered_picture_camera(view_at(10, 0.5f), 16.7, 1080.0f), "a field of view under a degree");
        expect(!rendered_picture_camera(view_at(10, 180.0f), 16.7, 1080.0f), "a field of view of 180 degrees");
        auto broken = view_at(10);
        broken.camera[12] = std::nanf("");
        expect(!rendered_picture_camera(broken, 16.7, 1080.0f), "an eye that is not a number");
        expect(!rendered_picture_camera(view_at(10), 16.7, 0.0f), "a picture with no height");
    }
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("picture camera tests passed\n");
    return 0;
}
