#include "Extension/Multiplayer/Net/skater_bone_parents.h"
#include "Extension/Skater/sent_board.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace dingosdk;
using namespace dingosdk::anim_studio;
using namespace dingosdk::anim_studio::pose_math;
using board_pose::Mount;
using multiplayer::Pose;
using multiplayer::Transform;

namespace {
void check(bool ok, const std::string& message) {
    if (ok) return;
    std::cerr << message << '\n';
    std::exit(1);
}
Quat about(const Vec3& axis, float angle) {
    const float s = std::sin(angle * 0.5f);
    return normalised({axis[0] * s, axis[1] * s, axis[2] * s, std::cos(angle * 0.5f)});
}
struct At {
    Vec3 position{};
    Quat rotation{0, 0, 0, 1};
};
At on(const At& parent, const Transform& bone) {
    return {add(parent.position, rotate(parent.rotation, bone.position)), normalised(multiply(parent.rotation, bone.rotation))};
}
float apart(const At& a, const At& b) { return length(sub(a.position, b.position)); }
float turned(const At& a, const At& b) {
    const auto q = multiply(conjugate(a.rotation), b.rotation);
    return 2.0f * std::asin(std::min(1.0f, length({q[0], q[1], q[2]})));
}
// What is seen of the board: each bone in the world, after its parent.
At drawn(const Pose& pose, std::size_t bone) {
    const auto parent = multiplayer::board_bone_parents[bone];
    if (bone == 2) return {pose.board[2].position, pose.board[2].rotation}; // the rig's place, in the world
    return on(drawn(pose, static_cast<std::size_t>(parent)), pose.board[bone]);
}

// A board lying on a slope, its trucks a little leant, far out on a map.
const Quat lies = normalised(multiply(about({0, 1, 0}, 0.7f), about({1, 0, 0}, 0.17f)));
const Mount own{{0, 0.086f, 0}, about({0, 0, 1}, 0.05f)};
Pose lying() {
    Pose pose;
    pose.root.position = {812.4f, 23.1f, -1403.7f};
    pose.skater.resize(395);
    pose.board.resize(17);
    pose.board[2] = {{812.4f, 23.1f, -1403.7f}, lies, {1, 1, 1}};
    pose.board[0] = {{812.41f, 23.08f, -1403.7f}, normalised(multiply(lies, about({0, 0, 1}, 0.02f))), {1, 1, 1}};
    pose.board[3] = {own.position, own.rotation, {1, 1, 1}};
    pose.board[5] = {{0, -0.018f, -0.234f}, about({1, 0, 0}, 0.6f), {1, 1, 1}};
    pose.board[7] = {{0.088f, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    pose.board[9] = {{0, -0.018f, 0.235f}, about({1, 0, 0}, -0.6f), {1, 1, 1}};
    return pose;
}
// The mount towed `far` metres from its own place, along a bend and turning to the pull, in the place's frame.
Mount towed(float far) {
    const Vec3 way{std::sin(0.9f + far * 0.06f), 0.05f, std::cos(0.9f + far * 0.06f)};
    return {add(own.position, scaled(unit(way, {0, 0, 1}), far)), normalised(multiply(about({0, 1, 0}, 2.4f * (1 - std::exp(-far))), own.rotation))};
}
Pose with_mount(const Mount& mount) {
    auto pose = lying();
    pose.board[3].position = mount.position;
    pose.board[3].rotation = mount.rotation;
    return pose;
}
}

int main() {
    const auto still = lying();
    // Towed 30 m off: every bone is where it is drawn here, whatever a server or a game holds it to, and the entity
    // is under the deck as it was where the board lay.
    auto entity = At{still.board[0].position, still.board[0].rotation};
    auto deck = drawn(still, 4);
    for (int step = 0; step <= 1500; ++step) {
        const auto mount = towed(step * 0.02f);
        const auto here = with_mount(mount);
        auto sent = still; // (the game's own pose: what a plugin draws may not be left in the one read to be sent)
        board_pose::send_mount(sent, mount, own);
        for (const float limit : {2.0f, 1.0f, 0.5f}) {
            auto held = sent;
            multiplayer::limit_bone_reach(held, limit);
            for (const std::size_t bone : {3u, 4u, 5u, 7u, 9u})
                check(apart(drawn(held, bone), drawn(here, bone)) < 0.002f && turned(drawn(held, bone), drawn(here, bone)) < 0.002f,
                      "A towed board is not sent where it is drawn");
        }
        const At at{sent.board[0].position, sent.board[0].rotation};
        const float moved = apart(drawn(here, 4), deck);
        check(apart(at, entity) < 0.01f + moved * 4, "The board's entity jumped as the board was towed");
        entity = at;
        deck = drawn(here, 4);
        if (step * 0.02f < board_pose::goes_along_whole) continue;
        const auto under = rotate(conjugate(deck.rotation), sub(at.position, deck.position));
        const auto rest = rotate(conjugate(drawn(still, 4).rotation), sub(still.board[0].position, drawn(still, 4).position));
        check(length(sub(under, rest)) < 0.002f, "The board's entity is not under the towed deck");
        const At facing{{}, multiply(conjugate(deck.rotation), at.rotation)};
        const At rest_facing{{}, multiply(conjugate(drawn(still, 4).rotation), still.board[0].rotation)};
        check(turned(facing, rest_facing) < 0.002f, "The board's entity is not turned with the towed deck");
    }
    {
        // As it was before: with only the mount moved, a limit left the board behind.
        auto left = with_mount(towed(8));
        const auto here = drawn(left, 4);
        multiplayer::limit_bone_reach(left, multiplayer::client_bone_reach);
        check(apart(drawn(left, 4), here) > 5, "The reach limit no longer holds a mount that is sent far from its place");
    }
    {
        // A deck lowered and tipped under the feet: only the mount.
        const Mount low{{0.01f, 0.02f, -0.03f}, about({1, 0, 0}, 0.3f)};
        auto sent = still, expected = with_mount(low);
        board_pose::send_mount(sent, low, own);
        check(sent.board == expected.board, "A mount near its own place moved the board's place");
        // No board out, or none of its rig read yet.
        Pose none;
        board_pose::send_mount(none, towed(8), own);
        check(none.board.empty(), "A pose without a board got one");
    }
    {
        // Played back for another player from 20 poses a second: along the way it was towed, from the start on.
        multiplayer::PoseBuffer buffer;
        const auto far = [](double seconds) { return static_cast<float>(3 * std::max(0.0, seconds - 1)); }; // 3 m/s after 1 s
        std::uint32_t sequence{};
        float worst{};
        for (int frame = 0; frame < 60 * 6; ++frame) {
            const auto now = 1'000'000 + static_cast<std::uint64_t>(frame) * 16'667;
            if (frame % 3 == 0) {
                multiplayer::Packet packet;
                packet.kind = multiplayer::PacketKind::pose;
                packet.epoch = 1;
                packet.sequence = ++sequence;
                packet.time_us = now;
                packet.pose_interval_us = 50'000;
                packet.pose = still;
                board_pose::send_mount(packet.pose, towed(far(now / 1e6 - 1)), own);
                check(buffer.push(packet, now), "A towed board's pose was refused");
            }
            if (frame < 12) continue;
            const auto shown = buffer.sample(now);
            check(shown.has_value(), "A towed board's pose was not played back");
            const auto here = drawn(with_mount(towed(far(now / 1e6 - 1.1))), 4); // 0.1 s behind (the playback's delay)
            worst = std::max(worst, apart(drawn(*shown, 4), here));
        }
        check(worst < 0.02f, "A towed board is played back " + std::to_string(worst) + " m off the way it was towed");
    }
    std::cout << "Sent board: towed 30 m past every reach limit, the entity under it, near its place, and played back passed.\n";
    return 0;
}
