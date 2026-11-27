// ui/coop_touch_hud.cpp -- Native Slate passive HUD renderer for VotV Android co-op.

#include "ui/coop_touch_hud.h"

#include "coop/comms/chat_feed.h"
#include "coop/player/nameplate.h"
#include "coop/player/nick_color.h"
#include "ui/coop_touch_ui.h"
#include "ui/link_format.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "UnrealClient.h"
#include "Widgets/SLeafWidget.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace ui::coop_touch_hud {
namespace {

uint32_t g_lastChatGen = 0;
uint64_t g_lastNewestKey = 0;
int g_unreadCount = 0;

FLinearColor UnpackArgb(uint32_t argb, float alphaMul) {
    if (argb == 0) {
        return FLinearColor(0.86f, 0.90f, 0.96f, alphaMul);
    }
    const float a = static_cast<float>((argb >> 24) & 0xFFu) / 255.f;
    const float r = static_cast<float>((argb >> 16) & 0xFFu) / 255.f;
    const float g = static_cast<float>((argb >> 8) & 0xFFu) / 255.f;
    const float b = static_cast<float>(argb & 0xFFu) / 255.f;
    return FLinearColor(r, g, b, (a > 0.01f ? a : 1.f) * alphaMul);
}

FLinearColor UnpackPlateColor(const coop::nameplate::Plate& pl) {
    float alpha = FMath::Clamp(pl.alpha, 0.f, 1.f);
    if (pl.flash) {
        return FLinearColor(1.0f, 0.28f, 0.28f, alpha);
    }
    if (pl.occluded) {
        return FLinearColor(0.62f, 0.65f, 0.70f, alpha * 0.78f);
    }
    if (coop::nick_color::IsCustom(pl.colorRGB)) {
        const float r = static_cast<float>(coop::nick_color::R(pl.colorRGB)) / 255.f;
        const float g = static_cast<float>(coop::nick_color::G(pl.colorRGB)) / 255.f;
        const float b = static_cast<float>(coop::nick_color::B(pl.colorRGB)) / 255.f;
        return FLinearColor(r, g, b, alpha);
    }
    return FLinearColor(0.93f, 0.96f, 1.0f, alpha);
}

FLinearColor HealthBarColor(int healthPct, float alpha) {
    if (healthPct > 55) return FLinearColor(0.24f, 0.85f, 0.42f, alpha);
    if (healthPct > 25) return FLinearColor(0.95f, 0.72f, 0.20f, alpha);
    return FLinearColor(0.92f, 0.25f, 0.25f, alpha);
}

class FCoopPassiveHudWidget final : public SLeafWidget {
public:
    SLATE_BEGIN_ARGS(FCoopPassiveHudWidget) {}
        SLATE_ARGUMENT(Callbacks, Cb)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs) {
        Cb_ = InArgs._Cb;
        SetVisibility(EVisibility::HitTestInvisible);
    }

    FVector2D ComputeDesiredSize(float /*LayoutScaleMultiplier*/) const override {
        return FVector2D::ZeroVector;
    }

    int32 OnPaint(const FPaintArgs& /*Args*/,
                  const FGeometry& AllottedGeometry,
                  const FSlateRect& /*MyCullingRect*/,
                  FSlateWindowElementList& OutDrawElements,
                  int32 LayerId,
                  const FWidgetStyle& /*InWidgetStyle*/,
                  bool /*bParentEnabled*/) const override {
        if (!FSlateApplication::IsInitialized() || !Cb_.GetFont) {
            return LayerId;
        }
        const bool panelOpen = (Cb_.IsPanelOpen && Cb_.IsPanelOpen());
        if (panelOpen || ui::coop_touch_ui::IsPauseMenuOpen()) {
            return LayerId;
        }
        if (GEngine && GEngine->GameViewport) {
            if (UWorld* World = GEngine->GameViewport->GetWorld()) {
                if (APlayerController* PC = World->GetFirstPlayerController()) {
                    if (PC->bShowMouseCursor) {
                        return LayerId;
                    }
                }
            }
        }
        const bool sessionRunning = (Cb_.IsSessionRunning && Cb_.IsSessionRunning());
        const FSlateFontInfo baseFont = Cb_.GetFont();
        const FSlateBrush* whiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
        const TSharedRef<FSlateFontMeasure> fontMeasure =
            FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
        const FVector2D localSize = AllottedGeometry.GetLocalSize();
        if (!whiteBrush || localSize.X <= 1.f || localSize.Y <= 1.f) {
            return LayerId;
        }

        int32 outLayer = LayerId;
        if (sessionRunning && coop::nameplate::LocalVisible() && coop::nameplate::HasAny()) {
            outLayer = PaintNameplates(AllottedGeometry, localSize, baseFont, whiteBrush, fontMeasure,
                                       OutDrawElements, outLayer);
        }
        if (coop::chat_feed::HasAny() || coop::chat_feed::RevealActive()) {
            outLayer = PaintChatFeed(AllottedGeometry, localSize, baseFont, whiteBrush, fontMeasure,
                                     OutDrawElements, outLayer);
        }
        return outLayer;
    }

private:
    int32 PaintNameplates(const FGeometry& Geom,
                          const FVector2D& LocalSize,
                          const FSlateFontInfo& BaseFont,
                          const FSlateBrush* WhiteBrush,
                          const TSharedRef<FSlateFontMeasure>& FontMeasure,
                          FSlateWindowElementList& OutDrawElements,
                          int32 LayerId) const {
        UGameViewportClient* GVC = (GEngine ? GEngine->GameViewport : nullptr);
        FViewport* VP = (GVC ? GVC->Viewport : nullptr);
        if (!VP) return LayerId;
        const FIntPoint Pixels = VP->GetSizeXY();
        if (Pixels.X <= 0 || Pixels.Y <= 0) return LayerId;

        const float scaleX = LocalSize.X / static_cast<float>(Pixels.X);
        const float scaleY = LocalSize.Y / static_cast<float>(Pixels.Y);

        coop::nameplate::Snapshot snap;
        coop::nameplate::GetSnapshot(snap);
        for (int i = 0; i < snap.count; ++i) {
            const coop::nameplate::Plate& pl = snap.plates[i];
            if (!pl.onScreen || pl.alpha <= 0.01f) continue;

            const float px = pl.x * scaleX;
            const float py = pl.y * scaleY;
            if (px < -180.f || py < -140.f || px > LocalSize.X + 180.f || py > LocalSize.Y + 80.f) {
                continue;
            }

            const float plateScale = FMath::Clamp(pl.scale, 0.58f, 1.0f);
            FSlateFontInfo plateFont = BaseFont;
            plateFont.Size = FMath::Clamp(FMath::RoundToInt(14.f * plateScale), 10, 18);

            FString label = FString(UTF8_TO_TCHAR(pl.nick));
            if (label.IsEmpty()) label = TEXT("Player");
            if (pl.linkKind != coop::net::LinkKind::Local) {
                char pingBuf[24] = {};
                ui::link_format::FormatPing(pl.ping, pl.linkKind, pingBuf, sizeof(pingBuf));
                if (pingBuf[0] != '\0') {
                    label += FString::Printf(TEXT(" [%s]"), UTF8_TO_TCHAR(pingBuf));
                }
            }

            const FVector2D textSize = FontMeasure->Measure(label, plateFont);
            const float padX = 7.f * plateScale;
            const float padY = 3.f * plateScale;
            const float barW = FMath::Max(44.f * plateScale, textSize.X + padX * 2.f);
            const float pillH = textSize.Y + padY * 2.f;
            const float barH = 3.f;
            const float pillX = px - barW * 0.5f;
            const float pillY = py - pillH - barH - 6.f;

            FSlateDrawElement::MakeBox(
                OutDrawElements, LayerId,
                Geom.ToPaintGeometry(FVector2D(pillX, pillY), FVector2D(barW, pillH)),
                WhiteBrush, ESlateDrawEffect::None,
                FLinearColor(0.03f, 0.04f, 0.06f, 0.68f * pl.alpha));

            FSlateDrawElement::MakeText(
                OutDrawElements, LayerId + 1,
                Geom.ToPaintGeometry(FVector2D(px - textSize.X * 0.5f, pillY + padY), textSize),
                label, plateFont, ESlateDrawEffect::None, UnpackPlateColor(pl));

            // Slim streamed-vitals health bar below the name tag.
            const float hpY = pillY + pillH + 1.f;
            const int hpPct = FMath::Clamp(pl.healthPct, 0, 100);
            FSlateDrawElement::MakeBox(
                OutDrawElements, LayerId,
                Geom.ToPaintGeometry(FVector2D(pillX, hpY), FVector2D(barW, barH)),
                WhiteBrush, ESlateDrawEffect::None,
                FLinearColor(0.02f, 0.02f, 0.03f, 0.72f * pl.alpha));
            if (hpPct > 0) {
                const float fillW = barW * (static_cast<float>(hpPct) / 100.f);
                FSlateDrawElement::MakeBox(
                    OutDrawElements, LayerId + 1,
                    Geom.ToPaintGeometry(FVector2D(pillX, hpY), FVector2D(fillW, barH)),
                    WhiteBrush, ESlateDrawEffect::None,
                    HealthBarColor(hpPct, 0.90f * pl.alpha));
            }

            // Overhead chat bubble above the plate when active.
            if (pl.bubbleAlpha > 0.01f && pl.bubble[0] != '\0') {
                FSlateFontInfo bubbleFont = BaseFont;
                bubbleFont.Size = FMath::Clamp(FMath::RoundToInt(13.f * plateScale), 10, 16);
                FString bubble = FString(UTF8_TO_TCHAR(pl.bubble));
                if (bubble.Len() > 84) {
                    bubble = bubble.Left(81) + TEXT("...");
                }
                const FVector2D bSize = FontMeasure->Measure(bubble, bubbleFont);
                const float bw = bSize.X + 14.f;
                const float bh = bSize.Y + 8.f;
                const float bx = px - bw * 0.5f;
                const float by = pillY - bh - 5.f;
                const float ba = FMath::Clamp(pl.bubbleAlpha * pl.alpha, 0.f, 1.f);
                FSlateDrawElement::MakeBox(
                    OutDrawElements, LayerId,
                    Geom.ToPaintGeometry(FVector2D(bx, by), FVector2D(bw, bh)),
                    WhiteBrush, ESlateDrawEffect::None,
                    FLinearColor(0.05f, 0.07f, 0.11f, 0.80f * ba));
                FSlateDrawElement::MakeText(
                    OutDrawElements, LayerId + 1,
                    Geom.ToPaintGeometry(FVector2D(bx + 7.f, by + 4.f), bSize),
                    bubble, bubbleFont, ESlateDrawEffect::None,
                    FLinearColor(0.95f, 0.97f, 1.0f, ba));
            }
        }
        return LayerId + 2;
    }

    int32 PaintChatFeed(const FGeometry& Geom,
                        const FVector2D& LocalSize,
                        const FSlateFontInfo& BaseFont,
                        const FSlateBrush* WhiteBrush,
                        const TSharedRef<FSlateFontMeasure>& FontMeasure,
                        FSlateWindowElementList& OutDrawElements,
                        int32 LayerId) const {
        static uint32_t s_gen = 0;
        static coop::chat_feed::Snapshot s_snap{};
        coop::chat_feed::GetSnapshotIfNewer(s_snap, s_gen);
        if (s_snap.count <= 0) return LayerId;

        const bool reveal = coop::chat_feed::RevealActive();
        const int liveStart = std::max(0, s_snap.count - s_snap.liveCount);
        const int maxVisible = 6;

        int visibleIdx[coop::chat_feed::kMaxSnapshotLines];
        float visibleAlpha[coop::chat_feed::kMaxSnapshotLines];
        int visibleCount = 0;

        for (int i = 0; i < s_snap.count; ++i) {
            const bool isLive = (i >= liveStart);
            const float a = isLive ? s_snap.lines[i].alpha : (reveal ? 0.82f : 0.f);
            if (a <= 0.01f && !reveal) continue;
            visibleIdx[visibleCount] = i;
            visibleAlpha[visibleCount] = reveal ? FMath::Max(a, 0.82f) : a;
            ++visibleCount;
        }
        if (visibleCount <= 0) return LayerId;

        const int drawFrom = std::max(0, visibleCount - maxVisible);
        FSlateFontInfo chatFont = BaseFont;
        chatFont.Size = 12;

        float curY = 58.f;
        const float anchorX = 14.f;
        const float maxRowWidth = FMath::Min(460.f, LocalSize.X * 0.56f);

        for (int k = drawFrom; k < visibleCount; ++k) {
            if (curY > LocalSize.Y * 0.45f) break;
            const coop::chat_feed::Line& ln = s_snap.lines[visibleIdx[k]];
            const float rowAlpha = FMath::Clamp(visibleAlpha[k], 0.f, 1.f);

            const std::string full(ln.text);
            const size_t nBeg = std::min<size_t>(ln.nickBegin, full.size());
            const size_t nLen = std::min<size_t>(ln.nickLen, full.size() - nBeg);

            const std::string pre = full.substr(0, nBeg);
            const std::string nick = full.substr(nBeg, nLen);
            const std::string post = full.substr(nBeg + nLen);

            const FString fFull = FString(UTF8_TO_TCHAR(full.c_str()));
            const FVector2D fullMeasure = FontMeasure->Measure(fFull, chatFont);
            const float boxW = FMath::Min(maxRowWidth, fullMeasure.X + 12.f);
            const float boxH = fullMeasure.Y + 6.f;

            FSlateDrawElement::MakeBox(
                OutDrawElements, LayerId,
                Geom.ToPaintGeometry(FVector2D(anchorX, curY), FVector2D(boxW, boxH)),
                WhiteBrush, ESlateDrawEffect::None,
                FLinearColor(0.03f, 0.04f, 0.06f, 0.58f * rowAlpha));

            float textX = anchorX + 6.f;
            const float textY = curY + 3.f;
            const FLinearColor bodyCol = ln.action
                ? FLinearColor(0.74f, 0.86f, 0.96f, rowAlpha)
                : FLinearColor(0.92f, 0.94f, 0.98f, rowAlpha);

            if (!pre.empty()) {
                const FString fPre = FString(UTF8_TO_TCHAR(pre.c_str()));
                const FVector2D mPre = FontMeasure->Measure(fPre, chatFont);
                FSlateDrawElement::MakeText(
                    OutDrawElements, LayerId + 1,
                    Geom.ToPaintGeometry(FVector2D(textX, textY), mPre),
                    fPre, chatFont, ESlateDrawEffect::None, bodyCol);
                textX += mPre.X;
            }
            if (!nick.empty()) {
                const FString fNick = FString(UTF8_TO_TCHAR(nick.c_str()));
                const FVector2D mNick = FontMeasure->Measure(fNick, chatFont);
                FSlateDrawElement::MakeText(
                    OutDrawElements, LayerId + 1,
                    Geom.ToPaintGeometry(FVector2D(textX, textY), mNick),
                    fNick, chatFont, ESlateDrawEffect::None, UnpackArgb(ln.nickArgb, rowAlpha));
                textX += mNick.X;
            }
            if (!post.empty()) {
                const FString fPost = FString(UTF8_TO_TCHAR(post.c_str()));
                const FVector2D mPost = FontMeasure->Measure(fPost, chatFont);
                FSlateDrawElement::MakeText(
                    OutDrawElements, LayerId + 1,
                    Geom.ToPaintGeometry(FVector2D(textX, textY), mPost),
                    fPost, chatFont, ESlateDrawEffect::None, bodyCol);
            }

            curY += boxH + 3.f;
        }
        return LayerId + 2;
    }

    Callbacks Cb_;
};

}  // namespace

TSharedRef<SWidget> CreatePassiveHudWidget(const Callbacks& cb) {
    return SNew(FCoopPassiveHudWidget).Cb(cb);
}

void TickUnread(bool sessionRunning, bool chatTabVisible) {
    if (!sessionRunning) {
        g_unreadCount = 0;
        g_lastNewestKey = 0;
        return;
    }
    coop::chat_feed::Snapshot snap;
    const bool newer = coop::chat_feed::GetSnapshotIfNewer(snap, g_lastChatGen);
    uint64_t maxKey = g_lastNewestKey;
    int added = 0;
    const int liveStart = std::max(0, snap.count - snap.liveCount);
    if (newer) {
        for (int i = liveStart; i < snap.count; ++i) {
            const uint64_t k = snap.lines[i].key;
            if (k > g_lastNewestKey && g_lastNewestKey != 0) {
                ++added;
            }
            if (k > maxKey) maxKey = k;
        }
        if (g_lastNewestKey == 0 && maxKey != 0 && !chatTabVisible && snap.liveCount > 0) {
            added = snap.liveCount;
        }
        g_lastNewestKey = maxKey;
    }
    if (chatTabVisible) {
        g_unreadCount = 0;
        return;
    }
    g_unreadCount += added;
}

int UnreadCount() {
    return g_unreadCount;
}

void ResetUnread() {
    g_unreadCount = 0;
}

}  // namespace ui::coop_touch_hud
