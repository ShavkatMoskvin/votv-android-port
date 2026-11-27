// ue_wrap/engine/engine_widget.cpp -- Phase 2C UMG reflection/offset wrappers.

#include "ue_wrap/engine/engine.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_android_offsets.h"
#include "ue_wrap/core/ue_bridge.h"

namespace ue_wrap::engine {
namespace {
namespace P = profile;
namespace R = reflection;
}  // namespace

void* SpawnUObject(void* objectClass, void* outer) {
    if (!objectClass || !outer) return nullptr;
    static void* s_cdo = nullptr;
    static void* s_fn = nullptr;
    if (!s_cdo) s_cdo = R::FindClassDefaultObject(P::name::GameplayStaticsClass);
    if (s_cdo && !s_fn) s_fn = R::FindFunction(R::ClassOf(s_cdo), P::name::SpawnObjectFn);
    if (!s_cdo || !s_fn) return nullptr;
    ParamFrame f(s_fn);
    f.Set<void*>(L"objectClass", objectClass);
    f.Set<void*>(L"Outer", outer);
    if (!Call(s_cdo, f)) return nullptr;
    return f.Get<void*>(L"ReturnValue");
}

bool SetWidgetText(void* textBlock, const wchar_t* text) {
    return ue_wrap::android_off::SetTextBlockTextRaw(textBlock, text);
}

bool SetTextBlockColor(void* textBlock, const FLinearColor& color) {
    const float rgba[4] = {color.R, color.G, color.B, color.A};
    return ue_wrap::android_off::SetTextBlockColorRaw(textBlock, rgba);
}

bool SetTextBlockColorDispatch(void* textBlock, const FLinearColor& color) {
    return SetTextBlockColor(textBlock, color);
}

bool AddWidgetToViewport(void* userWidget, int zOrder) {
    if (!userWidget || !R::IsLive(userWidget)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* c = R::FindClass(P::name::UserWidgetClass))
            s_fn = R::FindFunction(c, P::name::AddToViewportFn);
    }
    if (!s_fn) return false;
    ParamFrame f(s_fn);
    f.Set<int32_t>(L"ZOrder", zOrder);
    return Call(userWidget, f);
}

bool RemoveWidgetFromViewport(void* userWidget) {
    if (!userWidget || !R::IsLive(userWidget)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* c = R::FindClass(P::name::UserWidgetClass))
            s_fn = R::FindFunction(c, P::name::RemoveFromViewportFn);
    }
    if (!s_fn) return false;
    ParamFrame f(s_fn);
    return Call(userWidget, f);
}

bool SpawnScreenTextWidget(void* /*outer*/, int /*zOrder*/, FVector2D /*alignment*/, FVector2D /*position*/,
                           int /*justify*/, int /*fontSize*/, const FLinearColor& /*color*/,
                           void** outRoot, void** outText) {
    if (outRoot) *outRoot = nullptr;
    if (outText) *outText = nullptr;
    return false;
}

bool InjectCanvasButton(void* /*refButton*/, const wchar_t* /*label*/, void** outButton) {
    if (outButton) *outButton = nullptr;
    return false;
}

bool InjectTextRowAbove(void* /*refText*/, const wchar_t* /*initial*/, void** outText, FLinearColor* /*outColor*/) {
    if (outText) *outText = nullptr;
    return false;
}

bool WidgetIsHovered(void* widget) {
    if (!widget || !R::IsLive(widget)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* wc = R::FindClass(P::name::WidgetClass))
            s_fn = R::FindFunction(wc, P::name::WidgetIsHoveredFn);
    }
    if (!s_fn) return false;
    ParamFrame f(s_fn);
    return Call(widget, f) && f.Get<bool>(L"ReturnValue");
}

bool SetWidgetVisibility(void* widget, uint8_t slateVis) {
    if (!widget || !R::IsLive(widget)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* wc = R::FindClass(P::name::WidgetClass))
            s_fn = R::FindFunction(wc, P::name::WidgetSetVisibilityFn);
    }
    if (!s_fn) return false;
    ParamFrame f(s_fn);
    f.Set<uint8_t>(L"InVisibility", slateVis);
    return Call(widget, f);
}

bool SetWidgetRenderOpacity(void* widget, float opacity) {
    if (!widget || !R::IsLive(widget)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* wc = R::FindClass(P::name::WidgetClass))
            s_fn = R::FindFunction(wc, P::name::WidgetSetRenderOpacityFn);
    }
    if (!s_fn) return false;
    ParamFrame f(s_fn);
    f.Set<float>(L"InOpacity", opacity);
    return Call(widget, f);
}

}  // namespace ue_wrap::engine
