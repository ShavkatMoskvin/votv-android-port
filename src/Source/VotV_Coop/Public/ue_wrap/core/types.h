// ue_wrap/core/types.h -- minimal UE value types we marshal into parameter frames.
//
// Engine-wrapper layer (principle 7). Plain PODs matching UE4.27's binary
// layout, so they can be memcpy'd straight into a UFunction parameter frame.
// Only what we actually pass to engine calls lives here.

#pragma once

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/gc_pin.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ue_wrap {

// FVector -- 3 floats, 12 bytes (UE4.27 uses float, not double).
struct FVector {
    float X = 0.f, Y = 0.f, Z = 0.f;
};
static_assert(sizeof(FVector) == 12, "FVector layout");

// FTransform -- 48 bytes, 16-byte aligned.
// On Win64 (ENABLE_VECTORIZED_TRANSFORM=1), Translation has a 4-byte trailing pad at +0x1C and
// Scale3D begins at +0x20. On Android (ENABLE_VECTORIZED_TRANSFORM=0 -> TransformNonVectorized.h),
// FVector Translation spans +0x10..+0x1B and FVector Scale3D begins immediately at +0x1C with
// 8 bytes of trailing struct padding (+0x28..+0x2F).
#if defined(__ANDROID__)
inline constexpr size_t kFTransformScaleOffset = 0x1C;
struct alignas(16) FTransform {
    float RotX = 0.f, RotY = 0.f, RotZ = 0.f, RotW = 1.f;  // 0x00 FQuat (identity)
    float TX = 0.f, TY = 0.f, TZ = 0.f;                    // 0x10 Translation
    float SX = 1.f, SY = 1.f, SZ = 1.f;                    // 0x1C Scale3D
    uint8_t _padTail[8]{};                                 // 0x28 trailing pad to 48 bytes
};
static_assert(offsetof(FTransform, SX) == 0x1C, "Android FTransform Scale3D offset mismatch");
#else
inline constexpr size_t kFTransformScaleOffset = 0x20;
struct alignas(16) FTransform {
    float RotX = 0.f, RotY = 0.f, RotZ = 0.f, RotW = 1.f;  // 0x00 FQuat (identity)
    float TX = 0.f, TY = 0.f, TZ = 0.f, _padT = 0.f;       // 0x10 Translation
    float SX = 1.f, SY = 1.f, SZ = 1.f, _padS = 0.f;       // 0x20 Scale3D
};
static_assert(offsetof(FTransform, SX) == 0x20, "Win64 FTransform Scale3D offset mismatch");
#endif
static_assert(sizeof(FTransform) == 48 && alignof(FTransform) == 16, "FTransform layout");

// FRotator -- 3 floats (Pitch, Yaw, Roll), degrees. 12 bytes.
struct FRotator {
    float Pitch = 0.f, Yaw = 0.f, Roll = 0.f;
};
static_assert(sizeof(FRotator) == 12, "FRotator layout");

// FColor -- BGRA byte order (UE convention), 4 bytes.
struct FColor {
    uint8_t B = 0, G = 0, R = 0, A = 255;
};
static_assert(sizeof(FColor) == 4, "FColor layout");

// FVector2D -- 2 floats (screen coords / sizes), 8 bytes.
struct FVector2D {
    float X = 0.f, Y = 0.f;
};
static_assert(sizeof(FVector2D) == 8, "FVector2D layout");

// FLinearColor -- 4 floats RGBA (0..1), 16 bytes. The UCanvas draw API color type.
struct FLinearColor {
    float R = 0.f, G = 0.f, B = 0.f, A = 1.f;
};
static_assert(sizeof(FLinearColor) == 16, "FLinearColor layout");

// SavedMaterial -- one cached material-override slot for the hurt flash: which component, which
// slot index, the original material to restore. Not marshaled into a param frame; it lives here
// (not engine.h) so the gameplay layer (RemotePlayer) can cache a std::vector of them WITHOUT
// pulling the full engine.h wrapper API into the widely-included remote_player.h.
// component/original are CachedObjRef, not raw pointers: the vector is held ACROSS the ~0.5 s
// flash window and the component can be collected inside it. The original cannot be let go: a
// skin's material instance made at run time (a MaterialInstanceDynamic) is held only by the
// override the flash replaces, so a collection inside the window took it and the restore put the
// mesh's own material back -- the skin lost. `pin` holds such an original until the entry is
// destroyed (the restore, or the puppet's teardown); an asset's material is not pinned.
struct SavedMaterial {
    CachedObjRef component;
    int32_t index = 0;
    CachedObjRef original;
    GcPin pin;
};

inline FTransform MakeTransform(const FVector& location) {
    FTransform t;
    t.TX = location.X;
    t.TY = location.Y;
    t.TZ = location.Z;
    return t;
}

// Normalize a degree angle into the canonical FRotator axis range (-180, 180]. The equivalent of
// UE4's FRotator::NormalizeAxis(float Angle).
// AController::GetControlRotation returns the RAW ControlRotation field, which the input system
// accumulates unnormalized in [0, 360): looking 10 deg DOWN reads back as Pitch=350, not -10. A
// puppet whose source looked below the horizontal used to freeze, because 350 failed
// coop::net::ValidatePose's (-90, 90) bound and the whole pose packet was dropped. Values enter
// PoseSnapshot already in the canonical range, so the bound sees what it expects.
inline float NormalizeAxis(float deg) {
    deg = std::fmod(deg, 360.f);
    if (deg > 180.f)  deg -= 360.f;
    if (deg < -180.f) deg += 360.f;
    return deg;
}

}  // namespace ue_wrap
