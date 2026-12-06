#pragma once
#include <cstdint>
#include <cstddef>

// ============================================================================
// CrossFire BR (x64) - Unpacked Live Memory SDK
// Extracted via AcFilter64.sys from crossfire.exe (PID 8544) & CShell_x64.dll
// Dumps:
//   - crossfire_dumped.exe  (Base 0x140000000, SizeOfImage 0x041D5000)
//   - CShell_x64_dumped.dll (Base 0x7FF895530000, SizeOfImage 0x0A753000)
// ============================================================================

namespace cf_sdk {

namespace crossfire {
    constexpr uint32_t  kExpectedSizeOfImage   = 0x041D5000;
    constexpr uintptr_t kILTClientInstanceRva  = 0x0118FB10; // Target of CShell::kLTClientRva

    // .text xrefs for engine interface methods
    constexpr uintptr_t kGetObjectPosXref      = 0x000519C8; // "CLTClient::GetObjectPos"
    constexpr uintptr_t kGetObjectBoxMinXref   = 0x00051B8F; // "CLTClient::GetObjectBoxMin"
    constexpr uintptr_t kGetObjectBoxMaxXref   = 0x00051BFF; // "CLTClient::GetObjectBoxMax"
    constexpr uintptr_t kGetSConValueFloatXref = 0x0005316A; // "CLTClient::GetSConValueFloat"
    constexpr uintptr_t kGetNumNodesXref       = 0x0015BFEB; // "ILTModel::GetNumNodes"
    constexpr uintptr_t kGetNodeXref           = 0x0015C718; // "ILTModel::GetNode"
    constexpr size_t    kILTClientGetObjectPosSlot = 46;     // vtable +0x170

    // Render / Camera Matrices (.data/.bss RVAs, verified in disassembly 0x002EAB30 & 0x0031DCC0)
    // Note: 0x011C5180 / 0x0120DB6C / 0x0120DC2C freeze across maps that do not run shader 0x2A73D0.
    // CameraBlock at 0x011C9F20:
    //   +0x3C (0x011C9F5C) = Camera-to-World matrix (cols 0..2 = R,U,F; col 3 m[3,7,11] = CameraPos)
    //   +0x7C (0x011C9F9C) = World-to-Camera ViewMatrix (rows 0..2 = R,U,F; col 3 m[3,7,11] = -R^T * CameraPos)
    //   +0xFC (0x011CA01C) = World Projection (m[0]=1.1225, m[5]=1.4966)
    //   +0x1BC(0x011CA0DC) = ScreenViewProjMatrix (1280x720 viewport baked in, used by 0x0035F760)
    constexpr uintptr_t kActiveCameraPtrRva    = 0x0118E038; // -> +0xB4=FovX, +0xB8=FovY, +0xBC=CamPos, +0xC8=CamQuat
    constexpr uintptr_t kViewMatrixRva         = 0x011C9F5C; // Camera-to-World (col 3 = CameraPos in world space)
    constexpr uintptr_t kCameraWorldMatrixRva  = 0x011C9F9C; // World-to-Camera ViewMatrix (col 3 = tx, ty, tz)
    constexpr uintptr_t kProjectionMatrixRva   = 0x011C9FDC; // +0x40 (0x011CA01C) = World Projection
    constexpr uintptr_t kViewportMatrixRva     = 0x011CA09C; // 4x4 float (m[0]*2, -m[5]*2 = screen size)
    constexpr uintptr_t kScreenViewProjRva     = 0x011CA0DC; // 4x4 float used by native W2S @ 0x0035F760
    constexpr uintptr_t kViewProjMatrixRva     = 0x0120DB6C; // Shader constant copy (map-dependent)

    // LTObject / HOBJECT VTables (.rdata RVAs)
    constexpr uintptr_t kLTObjectVtableRva      = 0x0060F0A0; // Player HOBJECT (from CPlayerInfo3rd slot 4)
    constexpr uintptr_t kLocalLTObjectVtableRva = 0x0060F210; // LocalHOBJECT (from CLTClientShell+0x158 -> +0x140)

    namespace lt_object {
        // Verified live on Z0ooE (0x7ECA7AC) & OrbikBR (0x7EB241C) with vt = crossfire+0x60F0A0:
        constexpr size_t kBoxMin               = 0x0008;     // float[3]
        constexpr size_t kBoxMax               = 0x0014;     // float[3]
        constexpr size_t kModelNodeFlag        = 0x013C;     // uint8_t == 1
        constexpr size_t kServerObjPos         = 0x0210;     // float[3] (CLTClient::GetObjectPos @ 0x519F0)
        constexpr size_t kPos                  = 0x0240;     // float[3] (world center = midpoint(BoxMin, BoxMax))
        constexpr size_t kDims                 = 0x0280;     // float[3] (half-extents, e.g. 56, 140, 56)
        constexpr size_t kNodesTable           = 0x17A0;     // ptr -> +0x18 (ILTModel::GetNumNodes @ 0x15C022)
    } // namespace lt_object
} // namespace crossfire

namespace cshell {
    constexpr uint32_t  kExpectedSizeOfImage   = 0x0A753000;

    // Core Engine Singletons (.data RVAs)
    constexpr uintptr_t kLTClientRva           = 0x05451598; // g_pLTClient -> crossfire.exe + 0x0118FB10
    constexpr uintptr_t kLTClientShellPtrRva   = 0x05450040; // g_pLTClientShell -> CShell_x64.dll + 0x05B1EF20
    constexpr uintptr_t kLTClientShellRva      = 0x05B1EF20; // CLTClientShell static instance (vtable 0x04442EC0)

    // Managers (.data RVAs)
    constexpr uintptr_t kWeaponMgrRva          = 0x056C1590; // Weapon** array (indexed by weaponId)
    constexpr uintptr_t kWallMgrRva            = 0x0544F308; // WallMgr* array
    constexpr uintptr_t kBasicPlayerInfoRva    = 0x0544D3D8; // BasicPlayerInfo* array
    constexpr uintptr_t kBasicPlayerInfoCount  = 0x0544D3CC; // int32 count (live=2)
    constexpr uintptr_t kModelNodeRva          = 0x0544F2B0; // ModelNode* array

    // RTTI / VTables (.rdata RVAs)
    constexpr uintptr_t kLTClientShellVtable   = 0x04442EC0; // OnEnterWorld slot @ 0x04442F60
    constexpr uintptr_t kCPlayerClntBaseVtable = 0x0432DAD0; // ctors @ 0x01F73AB3, 0x01F754B6

    namespace weapon {
        constexpr size_t kStructField588       = 0x0588;
        constexpr size_t kWeaponInfoString     = 0x162C;
    } // namespace weapon

    namespace wall_mgr {
        constexpr size_t kStride               = 0x0594;
        constexpr size_t kWallShotEnabled      = 0x0568;
        constexpr size_t kWallShotEnabled2     = 0x056C;
    } // namespace wall_mgr

    namespace basic_player_info {
        constexpr size_t kStride               = 0x00A8;
    } // namespace basic_player_info

    namespace model_node {
        constexpr size_t kStride               = 0x00A4;
        constexpr size_t kMaxNodes             = 0x0FA0;     // 4000
        constexpr size_t kNodeType             = 0x0000;     // int32
        constexpr size_t kNodeName             = 0x0004;     // char[0x20]
    } // namespace model_node

    namespace lt_client_shell {
        // Verified live in bot match & disassembly (CShell+0x106805B):
        // +0x010..+0x108 holds CPlayerInfo3rd* slots (polymorphic vtables CPlayerInfo3rd_2..32
        // with per-slot shuffled offsets; resolve each slot's disp32 from its vtable getter).
        constexpr size_t kPlayerSlotsStart     = 0x0010;     // CPlayerInfo3rd* array[32]
        constexpr size_t kPlayerSlotsMax       = 32;
        constexpr size_t kMapName              = 0x0108;     // char[] (e.g. "arena_Classic")
        constexpr size_t kLocalMgr             = 0x0158;     // ptr -> +0x140 = LocalHOBJECT (CShell+0x13F6FF0)
        constexpr size_t kMeOffset             = 0x06E8;     // uint32_t observed/camera player slot index (0..31)
        constexpr size_t kLocalSlotByte        = 0x06FE;     // uint8_t local player slot index (CShell+0x2AD44CD)
    } // namespace lt_client_shell

    namespace player_info_vtable_slots {
        // Verified across all 39 CPlayerInfo3rd vtables (note: use disp8 when offset < 0x80!):
        constexpr int kIsDead                  = 2;          // cmp dword [rcx+disp], 0; setne al
        constexpr int kObject                  = 4;          // qword -> HOBJECT (LTObject*, vt crossfire+0x60F0A0)
        constexpr int kName                    = 5;          // char[14] (add rcx, disp)
        constexpr int kIsDead19                = 19;         // cmp dword [rcx+disp], 0; setne al (CShell+0x1034092)
        constexpr int kUnknownByte20           = 20;         // uint8
        constexpr int kCharacterFX             = 22;         // qword -> CCharacterFX* (vtable RVA 0x043E7C00)
        constexpr int kHealth                  = 23;         // int32 (0..100)
        constexpr int kClientID                = 69;         // uint8 (0..15)
        constexpr int kIsDead72                = 72;         // cmp dword [rcx+disp], 0; setne al (CShell+0x2AD49A6)
        constexpr int kNameLea                 = 86;         // lea rax, [rcx+disp] -> char[14]
        constexpr int kStructSize              = 88;         // returns 0x3608
        constexpr int kPosDirect               = 90;         // lea rax, [rcx+disp] -> float[3]
        constexpr int kTeam                    = 100;        // uint8 (0 = BL, 1 = GR; uses disp8 0F B6 41 08 on VTs 7 & 17)
    } // namespace player_info_vtable_slots

    namespace character_fx {
        constexpr uintptr_t kVtableRva         = 0x043E7C00;
        constexpr size_t kBoneArray08          = 0x0008;     // Bone/transform array
        constexpr size_t kBoneStartOffset      = 0x00B0;     // float4 (x, y, z, 1.0f)
        constexpr size_t kBoneStride           = 0x002C;     // 44 bytes between bone positions
        constexpr size_t kYawRad               = 0x00BC;     // float (-3.14..-3.12)
        constexpr size_t kIsDeadC8             = 0x00C8;     // uint32_t (0 = Alive, != 0 = Dead @ CShell+0x10340AD, 0x117B102)
        constexpr size_t kServerObj            = 0x04B0;     // HOBJECT (slot 25 @ CShell+0x10264D0)
        constexpr size_t kTeam                 = 0x17D99;    // uint8_t (0 = BL, 1 = GR @ CShell+0x2AD4469, slot 74)
        constexpr size_t kIsDeadFlag           = 0x17D9B;    // uint8_t (slot 75 @ CShell+0x10248A0)
    } // namespace character_fx
} // namespace cshell

// Row-major WorldToScreen using crossfire::kViewProjMatrixRva (0x0120DB6C)
inline bool WorldToScreen(const float viewProj[16], const float pos[3],
                          float screenW, float screenH,
                          float& outX, float& outY) {
    const float cx = pos[0] * viewProj[0] + pos[1] * viewProj[4] + pos[2] * viewProj[8]  + viewProj[12];
    const float cy = pos[0] * viewProj[1] + pos[1] * viewProj[5] + pos[2] * viewProj[9]  + viewProj[13];
    const float cw = pos[0] * viewProj[3] + pos[1] * viewProj[7] + pos[2] * viewProj[11] + viewProj[15];
    if (cw < 0.01f) return false;
    outX = (screenW * 0.5f) * (1.0f + (cx / cw));
    outY = (screenH * 0.5f) * (1.0f - (cy / cw));
    return true;
}

} // namespace cf_sdk
