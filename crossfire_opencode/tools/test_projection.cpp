#include <cmath>
#include <stdio.h>
#include <string.h>
#include "../src/game.h"

static void transpose(const float in[16], float out[16])
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[c * 4 + r] = in[r * 4 + c];
}

static bool close_to(float a, float b)
{
    return fabsf(a - b) < 0.05f;
}

static bool check_layout(bool transposed)
{
    CameraState cam{};
    cam.valid = true;
    cam.transposed = transposed;
    cam.vp_w = 1920;
    cam.vp_h = 1080;

    float view[16]{};
    view[0] = view[5] = view[10] = view[15] = 1.0f;

    // Left-handed, row-vector D3D perspective projection.
    float proj[16]{};
    proj[0] = 1.0f;
    proj[5] = 1.0f;
    proj[10] = 100.0f / 99.9f;
    proj[11] = 1.0f;
    proj[14] = -(0.1f * 100.0f) / 99.9f;

    if (transposed) {
        transpose(view, cam.view);
        transpose(proj, cam.proj);
    } else {
        memcpy(cam.view, view, sizeof(view));
        memcpy(cam.proj, proj, sizeof(proj));
    }

    float x = 0, y = 0, depth = 0;
    if (!cf_world_to_screen({ 0, 0, 10 }, cam, 1920, 1080, 0, 0, x, y, depth))
        return false;
    if (!close_to(x, 960.0f) || !close_to(y, 540.0f) || !close_to(depth, 10.0f))
        return false;

    if (!cf_world_to_screen({ 5, 0, 10 }, cam, 1920, 1080, 0, 0, x, y, depth))
        return false;
    if (!close_to(x, 1440.0f) || !close_to(y, 540.0f))
        return false;

    if (cf_world_to_screen({ 0, 0, -10 }, cam, 1920, 1080, 0, 0, x, y, depth))
        return false;
    return true;
}

static bool check_sdk_basis_build()
{
    CameraState cam{};
    cam.valid = true;
    cam.vp_w = 1280;
    cam.vp_h = 720;

    const Vector3 right{ 1, 0, 0 };
    const Vector3 up{ 0, 1, 0 };
    const Vector3 forward{ 0, 0, 1 };
    const Vector3 pos{ 100, 200, 300 };

    cam.view[0] = right.x; cam.view[4] = right.y; cam.view[8] = right.z;
    cam.view[1] = up.x; cam.view[5] = up.y; cam.view[9] = up.z;
    cam.view[2] = forward.x; cam.view[6] = forward.y; cam.view[10] = forward.z;
    cam.view[12] = -cf_dot(pos, right);
    cam.view[13] = -cf_dot(pos, up);
    cam.view[14] = -cf_dot(pos, forward);
    cam.view[15] = 1.0f;
    cam.proj[0] = 1.0f;
    cam.proj[5] = 1.0f;
    cam.proj[11] = 1.0f;

    float x = 0, y = 0, d = 0;
    if (!cf_world_to_screen(pos + forward * 10.0f, cam, 1920, 1080,
                            0, 0, x, y, d) ||
        !close_to(x, 960.0f) || !close_to(y, 540.0f) || !close_to(d, 10.0f))
        return false;
    if (!cf_world_to_screen(pos + forward * 10.0f + right * 5.0f,
                            cam, 1920, 1080, 0, 0, x, y, d))
        return false;
    return close_to(x, 1440.0f) && close_to(y, 540.0f);
}

int main()
{
    if (!check_layout(false)) {
        puts("FAIL: row-major projection");
        return 1;
    }
    if (!check_layout(true)) {
        puts("FAIL: column-major projection");
        return 1;
    }
    if (!check_sdk_basis_build()) {
        puts("FAIL: SDK camera basis conversion");
        return 1;
    }
    puts("PASS: row/column-major projection, SDK basis conversion, viewport scale and behind-camera reject");
    return 0;
}
