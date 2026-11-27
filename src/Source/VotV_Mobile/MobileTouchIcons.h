#pragma once

#include <initializer_list>

#include "Rendering/DrawElements.h"
#include "Widgets/SLeafWidget.h"

// Crisp vector icons drawn by Slate, matching VotV's tactical terminal HUD without external texture atlases.
class SMobileTouchIcon final : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMobileTouchIcon) {}
		SLATE_ARGUMENT(FKey, Key)
	SLATE_END_ARGS()
	void Construct(const FArguments& Args) { Key = Args._Key; }
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(36, 34); }
	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&,
		FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle& Style, bool) const override
	{
		const FVector2D Size = Geometry.GetLocalSize();
		const float Scale = FMath::Min(Size.X / 32.0f, Size.Y / 32.0f);
		const FVector2D Offset = (Size - FVector2D(32, 32) * Scale) * 0.5f;
		const FLinearColor Color = Style.GetColorAndOpacityTint() *
			(Key == EKeys::E ? FLinearColor(1.0f, 0.65f, 0.08f) : FLinearColor(0.94f, 0.87f, 0.68f));
		const float Thickness = FMath::Max(1.35f, Scale * 1.15f);
		auto Line = [&](std::initializer_list<FVector2D> Points)
		{
			TArray<FVector2D> Scaled;
			Scaled.Reserve(static_cast<int32>(Points.size()));
			for (const FVector2D& Point : Points) { Scaled.Add(Offset + Point * Scale); }
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), Scaled,
				ESlateDrawEffect::None, Color, true, Thickness);
		};
		if (Key == EKeys::E || Key == EKeys::R)
		{
			Line({{8,27},{5,18},{7,16},{11,21},{11,8},{14,8},{14,18},{14,5},{17,5},{17,18},{17,7},{20,7},{20,19},{20,11},{23,11},{24,23},{21,28},{8,28}});
			if (Key == EKeys::R) { Line({{24,3},{30,3},{30,9},{24,9},{24,3}}); }
		}
		else if (Key == EKeys::LeftMouseButton || Key == EKeys::RightMouseButton || Key == EKeys::MiddleMouseButton)
		{
			Line({{10,4},{22,4},{26,9},{26,24},{22,29},{10,29},{6,24},{6,9},{10,4}});
			Line({{16,4},{16,15},{6,15}}); Line({{16,15},{26,15}});
			if (Key == EKeys::MiddleMouseButton)
			{
				Line({{14,6},{18,6},{18,13},{14,13},{14,6}});
			}
			else
			{
				const float X = Key == EKeys::LeftMouseButton ? 10.0f : 22.0f;
				Line({{X,7},{X,12}});
			}
		}
		else if (Key == EKeys::MouseScrollUp || Key == EKeys::MouseScrollDown)
		{
			Line({{9,11},{9,27},{23,27},{23,11},{9,11}}); Line({{16,15},{16,21}});
			if (Key == EKeys::MouseScrollUp) { Line({{11,8},{16,3},{21,8}}); }
			else { Line({{11,3},{16,8},{21,3}}); }
		}
		else if (Key == EKeys::SpaceBar)
		{
			Line({{16,27},{16,5},{7,14}}); Line({{16,5},{25,14}}); Line({{5,29},{27,29}});
		}
		else if (Key == EKeys::LeftControl)
		{
			Line({{20,4},{24,4},{24,8},{20,8},{20,4}}); Line({{20,11},{14,15},{20,21},{12,27},{4,27}});
			Line({{14,15},{7,16},{4,21}}); Line({{20,21},{27,27}});
		}
		else if (Key == EKeys::LeftShift)
		{
			Line({{20,3},{24,3},{24,7},{20,7},{20,3}}); Line({{20,10},{15,17},{23,20},{26,28}});
			Line({{15,17},{10,25},{4,26}}); Line({{19,11},{26,14},{29,10}}); Line({{18,12},{11,9},{6,15}});
		}
		else if (Key == EKeys::F)
		{
			Line({{5,24},{19,10},{24,15},{10,29},{5,24}}); Line({{17,8},{23,2},{30,9},{24,15}});
			Line({{9,8},{6,5}}); Line({{16,5},{15,1}}); Line({{5,15},{1,14}});
		}
		else if (Key == EKeys::F5)
		{
			// Floppy disk / quick-save icon.
			Line({{5,5},{23,5},{27,9},{27,27},{5,27},{5,5}});
			Line({{10,5},{10,13},{21,13},{21,5}});
			Line({{17,7},{17,11}});
			Line({{9,27},{9,18},{23,18},{23,27}});
		}
		else if (Key == EKeys::Tab)
		{
			Line({{8,10},{24,10},{27,28},{5,28},{8,10}}); Line({{12,10},{12,4},{20,4},{20,10}});
			Line({{10,18},{22,18},{22,25},{10,25},{10,18}});
		}
		else if (Key == EKeys::X)
		{
			Line({{5,6},{16,6},{20,10},{20,20},{16,24},{5,24},{1,20},{1,10},{5,6}});
			Line({{19,22},{29,31}}); Line({{6,15},{15,15}}); Line({{11,10},{11,20}});
		}
		else if (Key == EKeys::Virtual_Accept)
		{
			Line({{2,7},{30,7},{30,26},{2,26},{2,7}});
			Line({{7,12},{25,12}}); Line({{7,17},{25,17}}); Line({{10,22},{22,22}});
		}
		else if (Key == EKeys::Enter)
		{
			Line({{25,7},{25,20},{7,20}});
			Line({{13,14},{7,20},{13,26}});
		}
		else if (Key == EKeys::LeftAlt)
		{
			Line({{16,4},{28,16},{16,28},{4,16},{16,4}});
			Line({{16,11},{21,16},{16,21},{11,16},{16,11}});
		}
		else if (Key == EKeys::Q)
		{
			Line({{16,5},{16,26}});
			Line({{9,19},{16,26},{23,19}});
			Line({{6,5},{26,5}});
		}
		else if (Key == EKeys::C)
		{
			Line({{24,10},{19,6},{12,6},{7,11},{7,21},{12,26},{19,26},{24,22}});
		}
		else
		{
			// Escape / Pause icon.
			Line({{10,6},{10,26}}); Line({{22,6},{22,26}});
		}
		return Layer;
	}
private:
	FKey Key;
};
