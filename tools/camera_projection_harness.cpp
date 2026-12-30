#include "rt64_math.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

int main() {
    // The train and bike both use 16.16 view-projection matrices. One step
    // either side of an axis can put the X depth coefficient below one bit.
    constexpr float depth = 200.0f;
    const hlslpp::float4x4 projection(
        1.5f, 0, 0, 0,
        0, 2, 0, 0,
        0, 0, -(depth + 1) / (depth - 1), -1,
        0, 0, -2 * depth / (depth - 1), 0);
    for (float yaw : {0.0f, 0.0001f, -0.0001f, 1.5708f, 3.14159f, 0.7f}) {
        const float c = std::cos(yaw);
        const float s = std::sin(yaw);
        const hlslpp::float4x4 view(
            c, 0, -s, 0,
            0, 1, 0, 0,
            s, 0, c, 0,
            0, 0, -50, 1);
        auto guest = hlslpp::mul(view, projection);
        for (unsigned row = 0; row < 4; ++row) {
            for (unsigned col = 0; col < 4; ++col) {
                guest[row][col] = std::trunc(guest[row][col] * 65536.0f) / 65536.0f;
            }
        }

        hlslpp::float4x4 recoveredView, recoveredProjection;
        RT64::matrixDecomposeViewProj(guest, recoveredView, recoveredProjection);
        const float farPlane = RT64::farPlaneFromProj(recoveredProjection);
        if (!(std::abs(farPlane - depth) < 1.0f)) {
            std::fprintf(stderr, "yaw %.6f moved far plane from %.1f to %.3f\n", yaw, depth, farPlane);
            return 1;
        }
    }

    // Echo Base floor in first person (#68): the near edge is behind the eye.
    // Looking level down -Z from 3 units up, the floor covers every row from
    // the horizon to the bottom of a 320x240 view.
    const hlslpp::float3 scale(160, 120, 511), translate(160, 120, 511);
    const auto project = [&](float x, float y, float z) {
        return hlslpp::mul(hlslpp::float4(x, y, z, 1), projection);
    };
    const auto check = [](bool ok, const char* what) {
        if (!ok) std::fprintf(stderr, "triangle bounds: %s\n", what);
        return ok;
    };
    hlslpp::float2 lo, hi;
    const hlslpp::float4 floor[3] = {project(-8, -3, 20), project(8, -3, 20), project(0, -3, -60)};
    if (!check(RT64::clippedTriangleBounds(floor, scale, translate, false, lo, hi), "floor visible") ||
        !check(float(hi.y) >= 240 && float(lo.y) > 120 && float(lo.y) < 140, "floor reaches the bottom row") ||
        !check(float(lo.x) <= 0 && float(hi.x) >= 320, "floor spans the view")) return 1;
    const hlslpp::float4 flipped[3] = {floor[0], floor[2], floor[1]};
    if (!check(RT64::clippedTriangleBounds(floor, scale, translate, true, lo, hi) !=
               RT64::clippedTriangleBounds(flipped, scale, translate, true, lo, hi), "only one winding faces the eye")) return 1;
    const hlslpp::float4 behind[3] = {project(-8, -3, 20), project(8, -3, 20), project(0, -3, 60)};
    if (!check(!RT64::clippedTriangleBounds(behind, scale, translate, false, lo, hi), "nothing visible behind the eye")) return 1;
    // In front of the eye the result matches a plain projection, and so does its culling.
    const hlslpp::float4 front[3] = {project(-2, -1, -10), project(3, 0, -12), project(0, 2, -9)};
    hlslpp::float3 s[3];
    float x0 = 1e9f, y1 = -1e9f;
    for (int i = 0; i < 3; ++i) {
        s[i] = (front[i].xyz / hlslpp::float3(front[i].w, -front[i].w, front[i].w)) * scale + translate;
        x0 = std::min(x0, float(s[i].x));
        y1 = std::max(y1, float(s[i].y));
    }
    const bool faces = float(hlslpp::cross(s[2] - s[0], s[1] - s[0]).z) >= 0;
    if (!check(RT64::clippedTriangleBounds(front, scale, translate, true, lo, hi) == faces, "culling agrees in front") ||
        !check(RT64::clippedTriangleBounds(front, scale, translate, false, lo, hi) &&
            std::abs(float(lo.x) - x0) < 0.01f && std::abs(float(hi.y) - y1) < 0.01f, "bounds agree in front")) return 1;
    return 0;
}
