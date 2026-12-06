#pragma once

#include "offsets.h"

namespace cf_skeleton {

constexpr int kNodeCount = 19;
constexpr int kMaxModelNodes = 256;
constexpr int kHead = 0;
constexpr int kNeck = 1;
constexpr int kLeftFoot = 12;
constexpr int kRightFoot = 15;

// Semantic order from the build-5473 named-node rig. These are indices in the
// extracted Pose, not indices in the engine's model-node array.
static constexpr const char* kNames[kNodeCount] = {
    " head", " neck", " spine1", " pelvis",
    " l upperarm", " l forearm", " l hand",
    " r upperarm", " r forearm", " r hand",
    " l thigh", " l calf", " l foot",
    " r thigh", " r calf", " r foot",
    " spine", " l clavicle", " r clavicle"
};

static constexpr int kConnections[][2] = {
    { 0, 1 }, { 1, 2 }, { 2, 16 }, { 16, 3 },
    { 2, 17 }, { 17, 4 }, { 4, 5 }, { 5, 6 },
    { 2, 18 }, { 18, 7 }, { 7, 8 }, { 8, 9 },
    { 3, 10 }, { 10, 11 }, { 11, 12 },
    { 3, 13 }, { 13, 14 }, { 14, 15 }
};

} // namespace cf_skeleton
