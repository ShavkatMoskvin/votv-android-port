#pragma once

#include "CoreMinimal.h"
#include "MobileLocalization.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SLeafWidget.h"

// Native VotV-styled virtual thumbstick drawn by Slate (replaces stock UE4 DefaultVirtualJoysticks).
class SMobileVirtualJoystick final : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMobileVirtualJoystick)
		: _ThumbOffset(FVector2D::ZeroVector)
		, _IsActive(false)
		, _IsSprinting(false)
		, _AutoSprintEnabled(true)
		, _IsFloating(true)
		, _IsEditing(false)
		, _Opacity(0.65f)
	{}
		SLATE_ATTRIBUTE(FVector2D, ThumbOffset)
		SLATE_ATTRIBUTE(bool, IsActive)
		SLATE_ATTRIBUTE(bool, IsSprinting)
		SLATE_ATTRIBUTE(bool, AutoSprintEnabled)
		SLATE_ATTRIBUTE(bool, IsFloating)
		SLATE_ATTRIBUTE(bool, IsEditing)
		SLATE_ATTRIBUTE(float, Opacity)
		SLATE_ATTRIBUTE(FSlateFontInfo, Font)
	SLATE_END_ARGS()

	void Construct(const FArguments& Args)
	{
		ThumbOffsetAttr = Args._ThumbOffset;
		IsActiveAttr = Args._IsActive;
		IsSprintingAttr = Args._IsSprinting;
		AutoSprintEnabledAttr = Args._AutoSprintEnabled;
		IsFloatingAttr = Args._IsFloating;
		IsEditingAttr = Args._IsEditing;
		OpacityAttr = Args._Opacity;
		FontAttr = Args._Font;
		SetVisibility(EVisibility::HitTestInvisible);
	}

	virtual FVector2D ComputeDesiredSize(float) const override
	{
		return FVector2D(180.0f, 180.0f);
	}

	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&,
		FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle&, bool) const override
	{
		const FVector2D Size = Geometry.GetLocalSize();
		if (Size.X <= 4.0f || Size.Y <= 4.0f)
		{
			return Layer;
		}

		const FVector2D Center = Size * 0.5f;
		const float OuterRadius = FMath::Min(Size.X, Size.Y) * 0.44f;
		const bool bActive = IsActiveAttr.Get(false);
		const bool bSprint = IsSprintingAttr.Get(false);
		const bool bAutoSprint = AutoSprintEnabledAttr.Get(true);
		const bool bFloating = IsFloatingAttr.Get(true);
		const bool bEditing = IsEditingAttr.Get(false);
		const float BaseAlpha = FMath::Clamp(OpacityAttr.Get(0.65f), 0.15f, 1.0f);
		const float Alpha = bEditing ? 0.95f : (bActive ? FMath::Clamp(BaseAlpha + 0.25f, 0.35f, 1.0f) : (bFloating ? BaseAlpha * 0.58f : BaseAlpha));

		const FLinearColor AccentColor = (bActive || bEditing)
			? FLinearColor(1.0f, 0.62f, 0.08f, Alpha)
			: FLinearColor(0.86f, 0.80f, 0.62f, Alpha);
		const FLinearColor SoftAccent = FLinearColor(AccentColor.R, AccentColor.G, AccentColor.B, Alpha * 0.36f);
		const FLinearColor DarkBacking = FLinearColor(0.02f, 0.02f, 0.025f, Alpha * (bActive ? 0.58f : 0.42f));
		const FLinearColor DarkShadow = FLinearColor(0.0f, 0.0f, 0.0f, Alpha * 0.55f);

		auto DrawCircle = [&](const FVector2D& CircleCenter, float Radius, int32 Segments, const FLinearColor& Color, float Thickness)
		{
			if (Radius <= 0.5f || Color.A <= 0.01f) { return; }
			TArray<FVector2D> Pts;
			Pts.Reserve(Segments + 1);
			for (int32 i = 0; i <= Segments; ++i)
			{
				const float Angle = (2.0f * PI * float(i)) / float(Segments);
				Pts.Add(CircleCenter + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Radius);
			}
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), Pts,
				ESlateDrawEffect::None, Color, true, Thickness);
		};

		auto DrawSegment = [&](const FVector2D& A, const FVector2D& B, const FLinearColor& Color, float Thickness)
		{
			TArray<FVector2D> Pts;
			Pts.Add(A);
			Pts.Add(B);
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), Pts,
				ESlateDrawEffect::None, Color, true, Thickness);
		};

		// Soft dark disc backing via concentric bands (no texture asset required).
		for (int32 Band = 0; Band < 5; ++Band)
		{
			const float T = (float(Band) + 0.5f) / 5.0f;
			DrawCircle(Center, OuterRadius * T, 36, DarkBacking, OuterRadius * 0.22f);
		}
		++Layer;

		// Outer ring + subtle inner guide ring + cardinal directional ticks.
		DrawCircle(Center, OuterRadius, 48, DarkShadow, 4.5f);
		DrawCircle(Center, OuterRadius, 48, AccentColor, bActive || bEditing ? 2.2f : 1.6f);
		DrawCircle(Center, OuterRadius * 0.48f, 36, SoftAccent, 1.0f);

		const float TickIn = OuterRadius * 0.80f;
		const float TickOut = OuterRadius * 0.96f;
		const FVector2D Dirs[4] = { {0, -1}, {1, 0}, {0, 1}, {-1, 0} };
		for (const FVector2D& Dir : Dirs)
		{
			DrawSegment(Center + Dir * TickIn, Center + Dir * TickOut, AccentColor, 1.8f);
		}

		// Optional auto-sprint indicator chevron above top rim.
		if (bAutoSprint && (bActive || bEditing))
		{
			const FLinearColor SprintColor = bSprint
				? FLinearColor(1.0f, 0.55f, 0.05f, 1.0f)
				: FLinearColor(0.86f, 0.80f, 0.62f, Alpha * 0.55f);
			const float ChevY = Center.Y - OuterRadius - 5.0f;
			const float ChevW = FMath::Clamp(OuterRadius * 0.16f, 6.0f, 13.0f);
			const float ChevH = ChevW * 0.55f;
			TArray<FVector2D> C1 = {
				FVector2D(Center.X - ChevW, ChevY),
				FVector2D(Center.X, ChevY - ChevH),
				FVector2D(Center.X + ChevW, ChevY)
			};
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), C1,
				ESlateDrawEffect::None, SprintColor, true, bSprint ? 2.4f : 1.5f);
			if (bSprint)
			{
				TArray<FVector2D> C2 = {
					FVector2D(Center.X - ChevW * 0.78f, ChevY - ChevH * 0.85f),
					FVector2D(Center.X, ChevY - ChevH * 1.70f),
					FVector2D(Center.X + ChevW * 0.78f, ChevY - ChevH * 0.85f)
				};
				FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), C2,
					ESlateDrawEffect::None, SprintColor, true, 2.2f);
			}
		}
		++Layer;

		// Thumbstick knob (ThumbOffset: +X right, +Y up -> negate Y for screen space).
		FVector2D Norm = ThumbOffsetAttr.Get(FVector2D::ZeroVector);
		const float Len = Norm.Size();
		if (Len > 1.0f) { Norm /= Len; }
		const float MaxTravel = OuterRadius * 0.68f;
		const FVector2D KnobCenter = Center + FVector2D(Norm.X, -Norm.Y) * MaxTravel;
		const float KnobRadius = OuterRadius * 0.34f;

		const FLinearColor KnobFill = bActive
			? FLinearColor(0.14f, 0.09f, 0.03f, FMath::Clamp(Alpha * 0.88f, 0.45f, 0.95f))
			: FLinearColor(0.05f, 0.05f, 0.05f, Alpha * 0.78f);
		const FLinearColor KnobRim = bSprint
			? FLinearColor(1.0f, 0.75f, 0.22f, 1.0f)
			: (bActive
				? FLinearColor(1.0f, 0.64f, 0.12f, 1.0f)
				: FLinearColor(0.92f, 0.86f, 0.68f, Alpha));

		// Subtle vector tether when deflected.
		if (bActive && Len > 0.08f)
		{
			DrawSegment(Center, KnobCenter, FLinearColor(1.0f, 0.62f, 0.08f, Alpha * 0.45f), 2.0f);
		}
		for (int32 Band = 0; Band < 3; ++Band)
		{
			const float T = (float(Band) + 0.5f) / 3.0f;
			DrawCircle(KnobCenter, KnobRadius * T, 28, KnobFill, KnobRadius * 0.38f);
		}
		DrawCircle(KnobCenter, KnobRadius, 32, DarkShadow, 4.0f);
		DrawCircle(KnobCenter, KnobRadius, 32, KnobRim, bActive ? 2.5f : 1.8f);
		DrawCircle(KnobCenter, KnobRadius * 0.22f, 16, KnobRim, 2.0f);
		++Layer;

		// Layout-edit mode framing + label so player sees the joystick can be dragged.
		if (bEditing)
		{
			const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush");
			const FSlateFontInfo LabelFont = FontAttr.IsSet()
				? FontAttr.Get()
				: FCoreStyle::GetDefaultFontStyle("Bold", 12);
			const FString Label = bFloating
				? VotvMobText(TEXT("ДЖОЙСТИК (ПЛАВ.)"), TEXT("JOYSTICK (FLOAT)"))
				: VotvMobText(TEXT("ДЖОЙСТИК (ФИКС.)"), TEXT("JOYSTICK (FIXED)"));
			if (WhiteBrush && FSlateApplication::IsInitialized())
			{
				const FVector2D TextSize = FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(Label, LabelFont);
				const FVector2D PillSize(TextSize.X + 12.0f, TextSize.Y + 6.0f);
				const FVector2D PillPos(Center.X - PillSize.X * 0.5f, Center.Y + OuterRadius * 0.42f - PillSize.Y * 0.5f);
				FSlateDrawElement::MakeBox(Elements, Layer, Geometry.ToPaintGeometry(PillPos, PillSize),
					WhiteBrush, ESlateDrawEffect::None, FLinearColor(0.02f, 0.02f, 0.02f, 0.88f));
				++Layer;
				FSlateDrawElement::MakeText(Elements, Layer,
					Geometry.ToPaintGeometry(PillPos + FVector2D(6.0f, 3.0f), TextSize),
					Label, LabelFont, ESlateDrawEffect::None, FLinearColor(1.0f, 0.72f, 0.16f, 1.0f));
			}
		}

		return Layer;
	}

private:
	TAttribute<FVector2D> ThumbOffsetAttr;
	TAttribute<bool> IsActiveAttr;
	TAttribute<bool> IsSprintingAttr;
	TAttribute<bool> AutoSprintEnabledAttr;
	TAttribute<bool> IsFloatingAttr;
	TAttribute<bool> IsEditingAttr;
	TAttribute<float> OpacityAttr;
	TAttribute<FSlateFontInfo> FontAttr;
};
