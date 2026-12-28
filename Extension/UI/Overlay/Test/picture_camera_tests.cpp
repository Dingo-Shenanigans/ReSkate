#include "Extension/Skater/view_frames.h"
#include "Extension/UI/Overlay/picture_camera.h"

#include <cmath>
#include <cstdio>
#include <optional>

// The camera a world shader's picture is found with (picture_camera.h): the renderer's view of the depth's own frame
// (Extension/Skater/view_frames.h), and the guess otherwise.
namespace {
using namespace dingosdk::world_shader::detail;
using Frames = dingosdk::xray::detail::ViewFrames<RenderedView, 16>;
int failures = 0;

void expect(bool condition, const char* what) {
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
bool close_to(float a, float b) { return std::abs(a - b) < 1e-3f; }

// Right (1,0,0), up (0,1,0), back (0,0,1), the eye at (x, 2, -5); the game's planes.
RenderedView view_at(float x, float fov = 60.0f) {
    RenderedView v;
    v.camera = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 2, -5, 1};
    v.vertical_fov = fov;
    v.near_plane = 0.06f, v.far_plane = 8800.0f;
    return v;
}
PictureCamera guess() {
    PictureCamera g;
    g.camera = {1, 0, 0, 0, 1, 0, 0, 0, 1, 99, 99, 99};
    g.focal = 900.0f;
    return g;
}
const float focal_60 = 540.0f / std::tan(3.14159265f / 6.0f); // 60 degrees tall over 1080 pixels
} // namespace

int main() {
    {
        // A sound view: rows in the shader's order, and the focal length from its own field of view.
        const auto got = rendered_picture_camera(view_at(10.0f), 1080.0f);
        expect(got.has_value(), "a sound view is used");
        if (got) {
            const CameraRows want{1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 2, -5};
            bool same = true;
            for (std::size_t i = 0; i < want.size(); ++i) same = same && close_to(got->camera[i], want[i]);
            expect(same, "the rows are right, up, back and the eye, without the matrix's fourth column");
            expect(close_to(got->focal, focal_60), "the focal length comes from the view's own field of view");
        }
    }
    {
        // The HUD uses pixels for nametags and a unit height for Throwdown markers.
        for (const float fov : {dingosdk::view_degrees(0.01f), 1.f, 174.99f, 175.f, 176.f, dingosdk::view_degrees(3.1f)}) {
            const float tags = dingosdk::view_focal_length(fov, 1080.f);
            const float markers = dingosdk::view_focal_length(fov, 1.f);
            expect(dingosdk::valid_view_fov(fov) && tags > 0 && markers > 0 && close_to(tags / 1080.f, markers),
                   "nametags and marker projection accept the renderer's full FOV range");
            const auto depth = view_for_depth(view_at(10, fov), 1080.f);
            expect(depth.camera_known && close_to(depth.picture.focal, tags) && depth.planes[3] == 1,
                   "the renderer's depth camera is still known at the limits");
        }
    }
    {
        // A view that is not sound is not used.
        expect(!rendered_picture_camera(view_at(10.0f, 0.5f), 1080.0f), "a field of view below the renderer limit");
        expect(!rendered_picture_camera(view_at(10.0f, 180.0f), 1080.0f), "a field of view of 180 degrees");
        auto broken = view_at(10.0f);
        broken.camera[12] = std::nanf("");
        expect(!rendered_picture_camera(broken, 1080.0f), "an eye that is not a number");
        expect(!rendered_picture_camera(view_at(10.0f), 0.0f), "a picture with no height");
    }
    {
        // Matched by frame: views kept for frames 1 to 12, each with the eye one step on. The depth of frame 10 gets frame
        // 10's view, not the latest (12).
        Frames frames;
        for (std::uint64_t f = 1; f <= 12; ++f) frames.keep(f, view_at(static_cast<float>(f)));
        const auto kept = view_for_depth(frames.of(10), 1080.0f);
        const auto used = camera_for_picture(kept, guess());
        expect(kept.camera_known && close_to(used.camera[9], 10.0f), "a depth gets its own frame's view, not the latest");
    }
    {
        // At 60 frames a second, a camera from two frames ago for a fresh depth: the depth is frame 12's, but frames 11 and
        // 12 had no view kept (the x-ray numbered them and found them not sound), so the newest kept is frame 10's, about
        // 33 ms old: young enough for the old time limit (41 ms) to take it. Now there is no match: the guess, and
        // reskate_view not known.
        Frames frames;
        for (std::uint64_t f = 1; f <= 10; ++f) frames.keep(f, view_at(static_cast<float>(f)));
        const auto kept = view_for_depth(frames.of(12), 1080.0f);
        const auto used = camera_for_picture(kept, guess());
        expect(!kept.camera_known, "a view two frames older than the depth is not taken as its view");
        expect(close_to(used.camera[9], 99.0f) && close_to(used.focal, 900.0f), "the picture falls back to the guess, with its own focal length");
        expect(kept.planes == std::array<float, 4>{}, "reskate_view is all 0: not known");
    }
    {
        // An older depth copy: the shader reads the depth of frame 20 (this frame's was not copied), kept with frame 20's view
        // A, while the renderer has set up frame 22 since (panned, and zoomed in). Both draws find the picture with A and its
        // focal length; the newer view is never asked for at the draw.
        Frames frames;
        frames.keep(20, view_at(10.0f, 60.0f));
        frames.keep(22, view_at(11.0f, 40.0f));
        const auto kept = view_for_depth(frames.of(20), 1080.0f);
        const auto used = camera_for_picture(kept, guess());
        expect(close_to(used.camera[9], 10.0f), "the picture is found from A's eye, not the newer frame's");
        expect(close_to(used.focal, focal_60), "and with A's focal length, not the newer zoom");
        expect(close_to(kept.planes[0], 0.06f) && close_to(kept.planes[1], 8800.0f) && kept.planes[3] == 1.0f,
               "reskate_view gives A's planes, marked known");
    }
    {
        // A stale view with the skater off screen: no picture of them, and the depth's frame (30) has no view kept, only
        // frame 25's from before. The guess, and reskate_view not known rather than frame 25's planes.
        Frames frames;
        frames.keep(25, view_at(10.0f));
        const auto kept = view_for_depth(frames.of(30), 1080.0f);
        expect(!kept.camera_known && kept.planes == std::array<float, 4>{}, "an older frame's view is not this depth's");
        expect(!view_for_depth(frames.of(0), 1080.0f).camera_known, "a depth with no frame (no view seen yet): not known");
    }
    {
        // The store keeps the last 16 frames: frame 3 is gone once frame 19 took its place, and is not mistaken for it.
        Frames frames;
        frames.keep(3, view_at(3.0f));
        frames.keep(19, view_at(19.0f));
        expect(!frames.of(3).has_value(), "a frame 16 behind is no longer kept");
        expect(frames.of(19).has_value() && close_to(frames.of(19)->camera[12], 19.0f), "and the newer one is its own");
    }
    {
        // A view whose planes are not known: its camera is used, reskate_view still says not known.
        auto no_planes = view_at(10.0f);
        no_planes.near_plane = no_planes.far_plane = 0;
        const auto kept = view_for_depth(no_planes, 1080.0f);
        expect(kept.camera_known && kept.planes == std::array<float, 4>{}, "planes not known: the camera only");
    }
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("picture camera tests passed\n");
    return 0;
}
