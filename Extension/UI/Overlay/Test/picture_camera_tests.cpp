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
    {
        // An older depth copy: the shader reads the depth copied with view A (this frame's was not copied), while the x-ray
        // has seen a newer view B since. Both draws find the picture with A, the view that depth was drawn with, and its
        // focal length; B is never asked for at the draw.
        auto a = view_at(5, 60.0f);
        a.near_plane = 0.06f, a.far_plane = 8800.0f;
        const auto kept = view_for_depth(a, 16.7, 1080.0f);
        auto b = view_at(0, 40.0f); // panned since, and zoomed in
        b.camera[12] = 11.0f;
        b.near_plane = 0.06f, b.far_plane = 8800.0f;
        (void)b;
        PictureCamera guessed;
        guessed.camera = {1, 0, 0, 0, 1, 0, 0, 0, 1, 99, 99, 99};
        guessed.focal = 1.0f;
        const auto used = camera_for_picture(kept, guessed);
        expect(kept.camera_known, "the view seen as the depth was copied is kept with it");
        expect(close_to(used.camera[9], 10.0f), "the picture is found from A's eye, not B's");
        expect(close_to(used.focal, 540.0f / std::tan(3.14159265f / 6.0f)), "and with A's focal length, not B's zoom");
        expect(close_to(kept.planes[0], 0.06f) && close_to(kept.planes[1], 8800.0f) && kept.planes[3] == 1.0f,
               "reskate_view gives A's planes, marked known");
    }
    {
        // A stale view with the skater off screen: no picture of them, and the x-ray's last view is 200 ms old at 60 frames a
        // second (fresh enough for the x-ray, which keeps one 250 ms, but not this depth's). The picture is found with the
        // guess, and reskate_view is marked not known rather than giving that old view's planes.
        auto old = view_at(200, 60.0f);
        old.near_plane = 0.06f, old.far_plane = 8800.0f;
        const auto kept = view_for_depth(old, 16.7, 1080.0f);
        PictureCamera guessed;
        guessed.camera = {1, 0, 0, 0, 1, 0, 0, 0, 1, 99, 99, 99};
        guessed.focal = 900.0f;
        const auto used = camera_for_picture(kept, guessed);
        expect(!kept.camera_known, "a view too old for this depth is not kept as its view");
        expect(close_to(used.camera[9], 99.0f) && close_to(used.focal, 900.0f), "the picture falls back to the guess, with its own focal length");
        expect(kept.planes == std::array<float, 4>{}, "reskate_view is all 0: not known");
        expect(!view_for_depth(std::nullopt, 16.7, 1080.0f).camera_known, "no view seen at all: not known either");
    }
    {
        // A view recent enough whose planes are not known: its camera is used, reskate_view still says not known.
        const auto kept = view_for_depth(view_at(5), 16.7, 1080.0f);
        expect(kept.camera_known && kept.planes == std::array<float, 4>{}, "planes not known: the camera only");
    }
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("picture camera tests passed\n");
    return 0;
}
