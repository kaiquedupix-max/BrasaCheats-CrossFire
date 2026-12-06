// ==============================================================================
// CROSSFIRE (x64) - ENGINE STRUCTURES
//
// Layout source: the public CrossFire DMA project's x64 class dump
// (pPlayer / obj / pCharacterFx / LTClientShell / LT_DRAWPRIM),
// cross-checked against the DUMPARAM output for this install.
//
// The 32-bit era table (CPlayerClnt pos 0x3CC / hp 0x3E0) does NOT exist in the
// x64 build: players hang off the LTClientShell global as an array of 24
// pPlayer pointers at +0x10, and the world-to-screen matrices live inside the
// ILTDrawPrim global. Nothing here is trusted blindly - reader.cpp validates
// every one of these addresses at runtime and reports failures in Debug.
//
// NOTE: no member may be called "near" or "far"; the Windows headers define
// those as macros and the build breaks.
// ==============================================================================
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>

namespace offsets {
    constexpr const char* TARGET_PROCESS_NAME = "crossfire.exe";
    // Substring matched against the driver's module list. The shell module is
    // "CShell_x64.dll" on most builds; on some it is linked into the image.
    constexpr const char* CSHELL_MODULE_HINT  = "cshell";

    // ------------------------------------------------------------------------
    // 1. LTClientShell - one global instance inside the shell module.
    // ------------------------------------------------------------------------
    namespace shell {
        constexpr uintptr_t EntitySlots     = 0x010; // pPlayer* [24]
        constexpr uintptr_t CCamera         = 0x040; // pCamera*
        constexpr uintptr_t CLTClient       = 0x0B0;
        constexpr uintptr_t CameraInstance  = 0x190;
        constexpr uintptr_t CGameUI         = 0x2B0;
        constexpr uintptr_t Health          = 0x2DC; // int32, local health
        constexpr uintptr_t CPlayerClntBase = 0x460; // pPlayerClntBase*
        constexpr uintptr_t LocalID         = 0x4DC; // int32, ClientID of the local player
        constexpr uintptr_t InGame          = 0x4F4; // int32, 0 = lobby
        constexpr size_t    Size            = 0x500;
    }

    // ------------------------------------------------------------------------
    // 2. pPlayer
    // ------------------------------------------------------------------------
    namespace player {
        constexpr uintptr_t Object     = 0x008; // obj* (HOBJECT: world transforms)
        constexpr uintptr_t ClientID   = 0x010; // int8, 0..23
        constexpr uintptr_t Team       = 0x011; // int8, 1 = GR, 2 = BL
        constexpr uintptr_t Name       = 0x012; // char[14]
        constexpr uintptr_t CharacFX   = 0x020; // pCharacterFx*
        constexpr uintptr_t ScoreBoard = 0x028;
        constexpr uintptr_t Spectator  = 0x048;
        constexpr uintptr_t Health     = 0x04C; // int32
        constexpr uintptr_t Kills      = 0x050; // int8
        constexpr uintptr_t Deaths     = 0x051; // int8
        constexpr size_t    Size       = 0x058;
        constexpr size_t    NameMax    = 14;
    }

    // ------------------------------------------------------------------------
    // 3. obj - the engine object attached to a player
    // ------------------------------------------------------------------------
    namespace object {
        constexpr uintptr_t Foot             = 0x008;  // Vector3, feet
        constexpr uintptr_t Head             = 0x014;  // Vector3, head
        constexpr uintptr_t AbsolutePosition = 0x1BC;  // Vector3, world origin
        constexpr uintptr_t BoneArray        = 0x2978; // pBoneArray* (100 x 4x4)
        constexpr uintptr_t BoneHead         = 6;      // head bone index
        constexpr size_t    BoneStride       = 0x40;   // sizeof(float) * 16
        constexpr size_t    Span             = 0x1C8;  // covers pos + bones ptr
    }

    // ------------------------------------------------------------------------
    // 4. pCharacterFx - death state
    // ------------------------------------------------------------------------
    namespace charfx {
        constexpr uintptr_t ObjectFX     = 0x000;
        // SDK verified (CShell+0x10340AD): uint32, 0=alive, !=0=dead
        constexpr uintptr_t IsDead       = 0x00C8;
        // Bone reading: charfx+0x0008 is a pointer to the bone array object.
        // Bones start at boneObj+0x00B0 as float4 (x,y,z,1.0f), stride 0x2C.
        // Source: cf_sdk.hpp kBoneArray08=0x0008, kBoneStartOffset=0x00B0.
        constexpr uintptr_t BoneArrayPtr = 0x0008; // ptr at charfx+8 → bone obj
        constexpr uintptr_t BoneStart    = 0x00B0; // offset within bone obj
        constexpr size_t    BoneStride   = 0x002C;
        constexpr size_t    BoneCount    = 25;
    }

    // ------------------------------------------------------------------------
    // 5. LT_DRAWPRIM - the renderer's own matrices (this is the W2S truth)
    // ------------------------------------------------------------------------
    namespace drawprim {
        constexpr uintptr_t View       = 0x2C70; // 4x4 float, row-vector convention
        constexpr uintptr_t Projection = 0x2CB0; // 4x4 float
        constexpr uintptr_t Viewport   = 0x2CF0; // D3DVIEWPORT9: x, y, w, h, minz, maxz
        constexpr size_t    Size       = 0x2D10;
    }

    // ------------------------------------------------------------------------
    // CrossFire BR profile from the separate live SDK dump in crossfire/src.
    // This profile is enabled only when BOTH PE image sizes match. Its player
    // fields are virtual-getter-backed and must not be read using pPlayer above.
    // ------------------------------------------------------------------------
    namespace sdk_br {
        constexpr uint32_t CrossfireImageSize = 0x041D5000;
        constexpr uint32_t ShellImageSize      = 0x0A753000;

        constexpr uintptr_t ShellPointerRva    = 0x05450040; // -> shell instance
        constexpr uintptr_t ShellObjectRva     = 0x05B1EF20; // static fallback
        constexpr uintptr_t ShellVtableRva     = 0x04442EC0;

        constexpr uintptr_t CameraToWorldRva   = 0x011C9F5C;
        constexpr uintptr_t ProjectionRva      = 0x011CA01C;
        constexpr uintptr_t ActiveCameraRva    = 0x0118E038;

        constexpr uintptr_t PlayerSlots        = 0x0010;
        constexpr int       PlayerSlotCount    = 31; // +0x108 begins MapName
        constexpr uintptr_t MapName            = 0x0108;
        constexpr uintptr_t LocalSlotFallback  = 0x06E8;
        constexpr uintptr_t LocalSlotByte      = 0x06FE;
        constexpr size_t    ShellReadSize      = 0x0700;

        constexpr uintptr_t ObjectVtableRva    = 0x0060F0A0;
        constexpr uintptr_t LocalObjectVtableRva = 0x0060F210;
        constexpr uintptr_t ObjectBoxMin       = 0x0008;
        constexpr uintptr_t ObjectBoxMax       = 0x0014;
        constexpr uintptr_t ObjectPosition     = 0x0240;
        constexpr uintptr_t ObjectDims         = 0x0280;
        constexpr size_t    ObjectReadSize     = 0x02A0;
        // Build-5473 object/model skeleton layout from the current named-node
        // reader. Pose matrices and active-state bytes are behind object-owned
        // pointers; the model's node list supplies the semantic bone mapping.
        constexpr uintptr_t ObjectModel             = 0x17A0;
        constexpr uintptr_t ObjectPoseCache         = 0x29E0;
        constexpr uintptr_t ObjectPoseFlags         = 0x29F0;
        constexpr uintptr_t ObjectPoseNodeCount     = 0x2A10;
        constexpr uintptr_t ModelNodes              = 0x0018;
        constexpr uintptr_t ModelNodeCount          = 0x0020;
        constexpr uintptr_t ModelNodeIndex          = 0x000C;
        constexpr uintptr_t ModelNodeParent         = 0x0028;
        constexpr uintptr_t ModelNodeOwner           = 0x00F0;
        constexpr uintptr_t ModelNodeName            = 0x00F8;
        constexpr uintptr_t ModelNodeMatrixStride    = 0x40;
        constexpr uintptr_t ModelNodeStateStride     = 3;

        constexpr int SlotIsDead               = 2;
        constexpr int SlotObject               = 4;
        constexpr int SlotName                 = 5;
        constexpr int SlotCharacterFX           = 22;
        constexpr int SlotHealth               = 23;
        // Candidate live current-HP getter found in a per-vtable probe.
        constexpr int SlotCurrentHealth        = 57;
        constexpr int SlotClientID             = 69;
        constexpr int SlotNameLea              = 86;
        constexpr int SlotTeam                 = 100;
        constexpr uintptr_t CharFxVtableRva    = 0x043E7C00;

        constexpr int MaxClientID              = 15;
    }

    // Text the shell registers its interfaces with. The globals sit right next
    // to the code that mentions these, which is how they are found without a
    // pattern database.
    constexpr const char* STR_CLIENT_SHELL = "IClientShell.Default";
    constexpr const char* STR_DRAW_PRIM    = "ILTDrawPrim.Default";

    constexpr int MAX_PLAYERS = 24;
}

struct Vector2 {
    float x, y;
};

struct Vector3 {
    float x, y, z;

    Vector3 operator+(const Vector3& o) const { return { x + o.x, y + o.y, z + o.z }; }
    Vector3 operator-(const Vector3& o) const { return { x - o.x, y - o.y, z - o.z }; }
    Vector3 operator*(float f) const { return { x * f, y * f, z * f }; }
};

struct Matrix4x4 {
    float m[4][4];
};

struct PlayerData {
    bool valid;
    int health;
    int team;
    bool isDead;
    Vector3 origin;
    Vector3 head;
    float distance;
};
