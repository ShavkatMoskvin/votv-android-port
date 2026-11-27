// ue_wrap/core/ftext_utils.cpp -- valid empty / minted FText via UKismetTextLibrary.

#include "ue_wrap/core/ftext_utils.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cstring>

namespace ue_wrap::ftext_utils {

namespace R = ue_wrap::reflection;
namespace P = ue_wrap::profile;

namespace {

void* g_ktlCdo = nullptr;
void* g_convStrToTextFn = nullptr;
const wchar_t* g_inputParam = nullptr;

bool g_cached = false;
uint8_t g_emptyBytes[kFTextSize] = {0};

bool Resolve() {
    if (g_ktlCdo && g_convStrToTextFn && g_inputParam) return true;
    if (!g_ktlCdo) g_ktlCdo = R::FindClassDefaultObject(P::name::KismetTextLibraryClass);
    if (g_ktlCdo && !g_convStrToTextFn) {
        if (void* kc = R::ClassOf(g_ktlCdo)) {
            g_convStrToTextFn = R::FindFunction(kc, P::name::ConvStringToTextFn);
        }
    }
    if (g_convStrToTextFn && !g_inputParam) {
        if (R::FindParamOffset(g_convStrToTextFn, L"InString") >= 0) {
            g_inputParam = L"InString";
        } else {
            UE_LOGW("ftext_utils: Conv_StringToText has no 'InString' parameter");
        }
    }
    return g_ktlCdo && g_convStrToTextFn && g_inputParam;
}

bool MintEmpty() {
    if (g_cached) return true;
    if (!Resolve()) return false;
    static R::UeChar s_empty[1] = {0};
    R::FString fs{};
    fs.Data = s_empty;
    fs.Num  = 1;
    fs.Max  = 1;
    ue_wrap::ParamFrame f(g_convStrToTextFn);
    if (!f.valid() || !f.SetRaw(g_inputParam, &fs, sizeof(fs))) return false;
    if (!ue_wrap::Call(g_ktlCdo, f)) return false;
    if (!f.GetRaw(L"ReturnValue", g_emptyBytes, kFTextSize)) return false;
    g_cached = true;
    UE_LOGI("ftext_utils: pinned one empty FText");
    return true;
}

}  // namespace

bool EmptyFText(void* out) {
    if (!out) return false;
    if (!MintEmpty()) return false;
    std::memcpy(out, g_emptyBytes, kFTextSize);
    return true;
}

bool MintFText(const wchar_t* s, void* out) {
    if (!s || !out) return false;
    if (!Resolve()) return false;
    ue_wrap::bridge::ScopedFString sfs(s);
    static R::UeChar s_empty[1] = {0};
    R::FString fs = *s ? sfs.View() : R::FString{s_empty, 1, 1};
    ue_wrap::ParamFrame f(g_convStrToTextFn);
    if (!f.valid() || !f.SetRaw(g_inputParam, &fs, sizeof(fs))) return false;
    if (!ue_wrap::Call(g_ktlCdo, f)) return false;
    return f.GetRaw(L"ReturnValue", out, kFTextSize);
}

bool Resolved() { return Resolve(); }

std::wstring FTextToString(const void* ftext) {
    if (!ftext || !Resolve()) return {};
    static void* sConvTextToStrFn = nullptr;
    static const wchar_t* sInParam = nullptr;
    if (!sConvTextToStrFn) {
        if (void* kc = R::ClassOf(g_ktlCdo))
            sConvTextToStrFn = R::FindFunction(kc, L"Conv_TextToString");
        if (sConvTextToStrFn && R::FindParamOffset(sConvTextToStrFn, L"InText") >= 0)
            sInParam = L"InText";
    }
    if (!sConvTextToStrFn || !sInParam) return {};
    ue_wrap::ParamFrame f(sConvTextToStrFn);
    if (!f.valid() || !f.SetRaw(sInParam, ftext, kFTextSize)) return {};
    if (!ue_wrap::Call(g_ktlCdo, f)) return {};
    R::FString ret{};
    if (!f.GetRaw(L"ReturnValue", &ret, sizeof(ret))) return {};
    std::wstring out = ue_wrap::bridge::FromEngineFString(ret);
    if (ret.Data) R::EngineFree(ret.Data);
    return out;
}

}  // namespace ue_wrap::ftext_utils
