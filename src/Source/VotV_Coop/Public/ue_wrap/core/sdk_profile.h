#pragma once

#include <cstddef>
#include <cstdint>

namespace ue_wrap::profile {

inline constexpr const char* kTargetGameVersion = "Alpha 0.9.0-n";
inline constexpr const char* kTargetBuild = "0.9.0n";
inline constexpr const char* kTargetEngineVersion = "UE4.27";

namespace off {
inline constexpr uint32_t FUNC_Native = 0x400;
}  // namespace off

namespace cpf {
inline constexpr uint64_t Parm = 0x80;
inline constexpr uint64_t OutParm = 0x100;
inline constexpr uint64_t ReturnParm = 0x400;
inline constexpr uint64_t InstancedReference = 0x80000;
inline constexpr uint64_t NoDestructor = 0x1000000000;
}  // namespace cpf

}  // namespace ue_wrap::profile

#include "ue_wrap/core/sdk_profile_names.h"
