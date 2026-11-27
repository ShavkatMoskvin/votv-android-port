#include "MobileHoverFix.h"
#include "MobilePerformanceProbe.h"
#include "MobileRenderCandidates.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/PanelWidget.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/Widget.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Layout/Geometry.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/Class.h"
#include "UObject/ObjectKey.h"
#include "UObject/Script.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogVotVMobileHover, Log, All);

namespace
{
#if PLATFORM_ANDROID
	struct FUiHoverRefs
	{
		UUserWidget* Root = nullptr;
		UWidget* LookatP = nullptr;
		UCanvasPanelSlot* LookatPSlot = nullptr;
		UWidget* LookatBounds = nullptr;
		UCanvasPanelSlot* BoundsSlot = nullptr;
		UWidget* HideBoundingBox = nullptr;
		UTextBlock* TextHoverName = nullptr;
		UCanvasPanelSlot* NameSlot = nullptr;
		UTextBlock* TextHoverHelp = nullptr;
		UCanvasPanelSlot* HelpSlot = nullptr;
		UWidget* BottomTextCanvas = nullptr;
		UCanvasPanelSlot* BottomContainerSlot = nullptr;
		UTextBlock* TextHoverBottom = nullptr;
		UCanvasPanelSlot* BottomTextSlot = nullptr;
		UWidget* BottomBorderCanvas = nullptr;
		UCanvasPanelSlot* BottomBorderSlot = nullptr;
		UWidget* ActionListCanvas = nullptr;
		UVerticalBox* ActionListVBox = nullptr;
		UCanvasPanelSlot* ActionVBoxSlot = nullptr;
	};

	static bool IsUiHoverWidget(const UUserWidget* Widget)
	{
		if (!Widget || Widget->IsPendingKillOrUnreachable())
		{
			return false;
		}
		if (Widget->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			return false;
		}
		UWorld* World = Widget->GetWorld();
		if (!World || !World->IsGameWorld() || !World->GetGameViewport())
		{
			return false;
		}
		UClass* Cls = Widget->GetClass();
		if (!Cls || !Cls->GetName().StartsWith(TEXT("ui_UI")))
		{
			return false;
		}
		return Widget->WidgetTree != nullptr && Widget->WidgetTree->FindWidget(TEXT("canvas_lookatP")) != nullptr;
	}

	static FUiHoverRefs ResolveHoverRefs(UUserWidget* Root)
	{
		FUiHoverRefs Refs;
		Refs.Root = Root;
		if (!Root || !Root->WidgetTree)
		{
			return Refs;
		}

		// UE4 FindWidget walks the entire tree for each name. Use the same
		// traversal once, keeping the last match just as FindWidget does.
		static const FName LookatP(TEXT("canvas_lookatP"));
		static const FName Bounds(TEXT("canvas_lookatBounds"));
		static const FName HideBounds(TEXT("canvas_hideBoundingbox"));
		static const FName ItemName(TEXT("text_hoverItemName"));
		static const FName Help(TEXT("text_hoverItemHelp"));
		static const FName BottomCanvas(TEXT("canvas_hovertext_bottomtext"));
		static const FName BottomText(TEXT("text_hovertext_bottom"));
		static const FName BottomBorder(TEXT("canvas_hovertext_bottomtextBorder"));
		static const FName Actions(TEXT("canvas_actionList"));
		static const FName ActionBox(TEXT("vbox_actionList"));
		Root->WidgetTree->ForEachWidget([&Refs](UWidget* Widget)
		{
			const FName Name = Widget->GetFName();
			if (Name == LookatP) { Refs.LookatP = Widget; }
			else if (Name == Bounds) { Refs.LookatBounds = Widget; }
			else if (Name == HideBounds) { Refs.HideBoundingBox = Widget; }
			else if (Name == ItemName) { Refs.TextHoverName = Cast<UTextBlock>(Widget); }
			else if (Name == Help) { Refs.TextHoverHelp = Cast<UTextBlock>(Widget); }
			else if (Name == BottomCanvas) { Refs.BottomTextCanvas = Widget; }
			else if (Name == BottomText) { Refs.TextHoverBottom = Cast<UTextBlock>(Widget); }
			else if (Name == BottomBorder) { Refs.BottomBorderCanvas = Widget; }
			else if (Name == Actions) { Refs.ActionListCanvas = Widget; }
			else if (Name == ActionBox) { Refs.ActionListVBox = Cast<UVerticalBox>(Widget); }
		});
		Refs.LookatPSlot = Refs.LookatP ? Cast<UCanvasPanelSlot>(Refs.LookatP->Slot) : nullptr;
		Refs.BoundsSlot = Refs.LookatBounds ? Cast<UCanvasPanelSlot>(Refs.LookatBounds->Slot) : nullptr;
		Refs.NameSlot = Refs.TextHoverName ? Cast<UCanvasPanelSlot>(Refs.TextHoverName->Slot) : nullptr;
		Refs.HelpSlot = Refs.TextHoverHelp ? Cast<UCanvasPanelSlot>(Refs.TextHoverHelp->Slot) : nullptr;
		Refs.BottomContainerSlot = Refs.BottomTextCanvas ? Cast<UCanvasPanelSlot>(Refs.BottomTextCanvas->Slot) : nullptr;
		Refs.BottomTextSlot = Refs.TextHoverBottom ? Cast<UCanvasPanelSlot>(Refs.TextHoverBottom->Slot) : nullptr;
		Refs.BottomBorderSlot = Refs.BottomBorderCanvas ? Cast<UCanvasPanelSlot>(Refs.BottomBorderCanvas->Slot) : nullptr;
		Refs.ActionVBoxSlot = Refs.ActionListVBox ? Cast<UCanvasPanelSlot>(Refs.ActionListVBox->Slot) : nullptr;
		return Refs;
	}

	static FVector2D ResolveUiLocalViewportSize(UUserWidget* Root)
	{
		if (!Root)
		{
			return FVector2D::ZeroVector;
		}

		const FVector2D CachedLocal = Root->GetCachedGeometry().GetLocalSize();
		if (CachedLocal.X > 64.0f && CachedLocal.Y > 64.0f)
		{
			return CachedLocal;
		}

		UWorld* World = Root->GetWorld();
		UGameViewportClient* GVC = World ? World->GetGameViewport() : nullptr;
		if (!GVC)
		{
			return FVector2D::ZeroVector;
		}

		FVector2D PixelSize(0.0f, 0.0f);
		GVC->GetViewportSize(PixelSize);
		const float Scale = FMath::Max(0.1f, UWidgetLayoutLibrary::GetViewportScale(GVC));
		if (PixelSize.X > 64.0f && PixelSize.Y > 64.0f)
		{
			return PixelSize / Scale;
		}
		return FVector2D::ZeroVector;
	}

	static bool ReadVector2DProperty(const UObject* Obj, FName PropName, FVector2D& OutValue)
	{
		if (!Obj)
		{
			return false;
		}
		FStructProperty* Prop = FindFProperty<FStructProperty>(Obj->GetClass(), PropName);
		if (!Prop || !Prop->Struct || Prop->Struct->GetFName() != NAME_Vector2D || Prop->GetSize() != sizeof(FVector2D))
		{
			return false;
		}
		const FVector2D* Ptr = Prop->ContainerPtrToValuePtr<FVector2D>(Obj);
		if (!Ptr)
		{
			return false;
		}
		OutValue = *Ptr;
		return true;
	}

	static bool WriteVector2DProperty(UObject* Obj, FName PropName, const FVector2D& InValue)
	{
		if (!Obj)
		{
			return false;
		}
		FStructProperty* Prop = FindFProperty<FStructProperty>(Obj->GetClass(), PropName);
		if (!Prop || !Prop->Struct || Prop->Struct->GetFName() != NAME_Vector2D || Prop->GetSize() != sizeof(FVector2D))
		{
			return false;
		}
		FVector2D* Ptr = Prop->ContainerPtrToValuePtr<FVector2D>(Obj);
		if (!Ptr)
		{
			return false;
		}
		if (!Ptr->Equals(InValue, 0.5f))
		{
			*Ptr = InValue;
			return true;
		}
		return false;
	}

	static void ConfigureTextWrap(UTextBlock* TextBlock, float WrapWidth, bool bEnableWrap)
	{
		if (!TextBlock)
		{
			return;
		}
		static FFloatProperty* WrapAtProp = FindFProperty<FFloatProperty>(UTextLayoutWidget::StaticClass(), TEXT("WrapTextAt"));
		if (bEnableWrap && !WrapAtProp)
		{
			// Never enable AutoWrapText with WrapTextAt==0, otherwise fallback slots break words vertically.
			return;
		}

		bool bChanged = false;
		if (TextBlock->GetAutoWrapText() != bEnableWrap)
		{
			TextBlock->SetAutoWrapText(bEnableWrap);
			bChanged = true;
		}
		if (WrapAtProp)
		{
			float* WrapPtr = WrapAtProp->ContainerPtrToValuePtr<float>(TextBlock);
			if (WrapPtr && !FMath::IsNearlyEqual(*WrapPtr, WrapWidth, 0.5f))
			{
				*WrapPtr = WrapWidth;
				bChanged = true;
			}
		}
		if (bChanged)
		{
			TextBlock->SynchronizeProperties();
		}
	}

	static bool IsSelfVisible(const UWidget* Widget)
	{
		if (!Widget)
		{
			return false;
		}
		const ESlateVisibility Vis = Widget->GetVisibility();
		return Vis != ESlateVisibility::Collapsed && Vis != ESlateVisibility::Hidden;
	}

	static int32 CountVisibleChildren(const UPanelWidget* Panel)
	{
		if (!Panel)
		{
			return 0;
		}
		int32 Count = 0;
		const int32 Total = Panel->GetChildrenCount();
		for (int32 Index = 0; Index < Total; ++Index)
		{
			if (IsSelfVisible(Panel->GetChildAt(Index)))
			{
				++Count;
			}
		}
		return Count;
	}

	static bool ApplyOffsetsIfChanged(UCanvasPanelSlot* Slot, const FMargin& Target)
	{
		if (!Slot)
		{
			return false;
		}
		const FMargin Current = Slot->GetOffsets();
		if (FMath::IsNearlyEqual(Current.Left, Target.Left, 0.5f)
			&& FMath::IsNearlyEqual(Current.Top, Target.Top, 0.5f)
			&& FMath::IsNearlyEqual(Current.Right, Target.Right, 0.5f)
			&& FMath::IsNearlyEqual(Current.Bottom, Target.Bottom, 0.5f))
		{
			return false;
		}
		Slot->SetOffsets(Target);
		return true;
	}

	static void EnsurePreLayoutDesiredSize(UTextBlock* TextBlock, FVector2D& InOutDesired)
	{
		if (TextBlock)
		{
			// Always prepass active hover text blocks so changing targets never reuses stale prior sizes.
			TextBlock->ForceLayoutPrepass();
			InOutDesired = TextBlock->GetDesiredSize();
		}
	}

	static FString MakeDiagnosticSummary(
		const FVector2D& ViewportLocal,
		const FVector2D& OrigPos,
		const FVector2D& OrigSize,
		const FVector2D& FinalPos,
		const FVector2D& FinalSize,
		const FString& ItemName,
		const FString& BottomText,
		bool bHelpVisible,
		bool bActionOpen,
		int32 ActionCount)
	{
		FString CleanName = ItemName;
		CleanName.ReplaceInline(TEXT("\n"), TEXT(" "));
		FString CleanBottom = BottomText;
		CleanBottom.ReplaceInline(TEXT("\n"), TEXT(" | "));
		if (CleanBottom.Len() > 64)
		{
			CleanBottom.LeftInline(64);
		}
		return FString::Printf(
			TEXT("vp=%.0fx%.0f rawPos=%.0f,%.0f rawSize=%.0fx%.0f finalPos=%.0f,%.0f finalSize=%.0fx%.0f name='%s' help=%d act=%d(open=%d) bottom='%s'"),
			ViewportLocal.X, ViewportLocal.Y,
			OrigPos.X, OrigPos.Y,
			OrigSize.X, OrigSize.Y,
			FinalPos.X, FinalPos.Y,
			FinalSize.X, FinalSize.Y,
			*CleanName,
			bHelpVisible ? 1 : 0,
			ActionCount,
			bActionOpen ? 1 : 0,
			*CleanBottom);
	}

	struct FHoverWidgetFrameCache
	{
		uint64 LastPreTickFrame = MAX_uint64;
		uint64 LastPostTickFrame = MAX_uint64;
		bool bLastHoverOpen = false;
	};

	static FString GLastHoverSummary;
	static bool GWasHoverOpen = false;
	static TMap<FObjectKey, FNativeFuncPtr> GOriginalUiHoverTickFuncs;
	static TMap<FObjectKey, FHoverWidgetFrameCache> GHoverFrameCache;
	static uint64 GLastHoverPruneFrame = MAX_uint64;
	using FHoverWidgetSnapshot = TArray<TWeakObjectPtr<UUserWidget>, TInlineAllocator<8>>;
	static uint64 GLastPreTickCallFrame = MAX_uint64;
	static uint64 GLastPostTickCallFrame = MAX_uint64;
	static FDelegateHandle GEnginePreExitHandle;
	static FDelegateHandle GPreExitHandle;

	static void MeasureHelpBoxLayout(const FUiHoverRefs& Refs, const FVector2D& ViewportLocal, FVector2D& OutBoxSize, FVector2D& OutDesired)
	{
		OutBoxSize = FVector2D::ZeroVector;
		OutDesired = FVector2D::ZeroVector;
		if (!Refs.TextHoverHelp || !Refs.HelpSlot)
		{
			return;
		}
		if (Refs.HelpSlot->GetAutoSize())
		{
			Refs.HelpSlot->SetAutoSize(false);
		}
		const float HelpMaxW = FMath::Clamp(ViewportLocal.X * 0.28f, 180.0f, 260.0f);
		ConfigureTextWrap(Refs.TextHoverHelp, HelpMaxW - 8.0f, true);
		EnsurePreLayoutDesiredSize(Refs.TextHoverHelp, OutDesired);
		const float HelpW = FMath::Clamp(OutDesired.X + 8.0f, 130.0f, HelpMaxW);
		const float HelpH = FMath::Max(OutDesired.Y + 8.0f, 32.0f);
		ApplyOffsetsIfChanged(Refs.HelpSlot, FMargin(-(HelpW + 8.0f), 0.0f, HelpW, HelpH));
		OutBoxSize = FVector2D(HelpW, HelpH);
	}

	static FVector2D SyncBottomPromptLayout(UUserWidget* Root, const FUiHoverRefs& Refs, const FVector2D& ViewportLocal, bool bAllowRestoreVisibility)
	{
		if (Refs.BottomContainerSlot && !Refs.BottomContainerSlot->GetAutoSize())
		{
			Refs.BottomContainerSlot->SetAutoSize(true);
		}
		if (!Refs.TextHoverBottom || !Refs.BottomTextSlot)
		{
			WriteVector2DProperty(Root, TEXT("hovertextSize"), FVector2D::ZeroVector);
			return FVector2D::ZeroVector;
		}

		if (!Refs.BottomTextSlot->GetAutoSize())
		{
			Refs.BottomTextSlot->SetAutoSize(true);
		}
		const float BottomWrapW = FMath::Clamp(ViewportLocal.X * 0.48f, 260.0f, 560.0f);
		ConfigureTextWrap(Refs.TextHoverBottom, BottomWrapW, true);

		const bool bHasBottomText = !Refs.TextHoverBottom->GetText().IsEmpty();
		if (bAllowRestoreVisibility && bHasBottomText && IsSelfVisible(Refs.LookatP) && IsSelfVisible(Refs.HideBoundingBox))
		{
			// Non-props can arrive on frame 1 with text populated while bottom canvas was left collapsed.
			if (Refs.BottomTextCanvas && !IsSelfVisible(Refs.BottomTextCanvas))
			{
				Refs.BottomTextCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
			}
			if (!IsSelfVisible(Refs.TextHoverBottom))
			{
				Refs.TextHoverBottom->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
			}
			if (Refs.BottomBorderCanvas && !IsSelfVisible(Refs.BottomBorderCanvas))
			{
				Refs.BottomBorderCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
			}
		}

		if (!bHasBottomText || !IsSelfVisible(Refs.BottomTextCanvas) || !IsSelfVisible(Refs.TextHoverBottom))
		{
			WriteVector2DProperty(Root, TEXT("hovertextSize"), FVector2D::ZeroVector);
			return FVector2D::ZeroVector;
		}

		FVector2D BottomDesired = FVector2D::ZeroVector;
		EnsurePreLayoutDesiredSize(Refs.TextHoverBottom, BottomDesired);
		const FVector2D TargetBorder(
			FMath::Max(BottomDesired.X, 16.0f),
			FMath::Max(BottomDesired.Y, 16.0f));
		if (Refs.BottomBorderSlot && IsSelfVisible(Refs.BottomBorderCanvas))
		{
			const FVector2D CurBorder = Refs.BottomBorderSlot->GetSize();
			if (!CurBorder.Equals(TargetBorder, 0.5f))
			{
				Refs.BottomBorderSlot->SetSize(TargetBorder);
			}
		}
		WriteVector2DProperty(Root, TEXT("hovertextSize"), TargetBorder);
		return TargetBorder;
	}

	static void PrepareHoverWidgetBeforeTick(UUserWidget* Root, const FVector2D& ViewportLocal)
	{
		const FUiHoverRefs Refs = ResolveHoverRefs(Root);

		// Fix Root->viewport == (0,0) before ExecuteUbergraph_ui_UI runs its clamp math.
		WriteVector2DProperty(Root, TEXT("viewport"), ViewportLocal);

		// Allow long localized item names above the hover box without fixed 200x25 truncation.
		if (Refs.TextHoverName && Refs.NameSlot)
		{
			if (!Refs.NameSlot->GetAutoSize())
			{
				Refs.NameSlot->SetAutoSize(true);
			}
			const float NameWrapW = FMath::Clamp(ViewportLocal.X * 0.44f, 220.0f, 520.0f);
			ConfigureTextWrap(Refs.TextHoverName, NameWrapW, true);
		}

		FVector2D HelpBoxSize, HelpDesired;
		MeasureHelpBoxLayout(Refs, ViewportLocal, HelpBoxSize, HelpDesired);
		SyncBottomPromptLayout(Root, Refs, ViewportLocal, false);
	}

	static bool ClampHoverWidgetLayout(UUserWidget* Root, const FVector2D& ViewportLocal)
	{
		const FUiHoverRefs Refs = ResolveHoverRefs(Root);
		if (!Refs.LookatP || !Refs.LookatPSlot || !Refs.LookatBounds || !Refs.BoundsSlot)
		{
			return false;
		}

		if (!Root->IsVisible() || !IsSelfVisible(Refs.LookatP) || !IsSelfVisible(Refs.LookatBounds))
		{
			return false;
		}

		FVector2D Pos = Refs.LookatPSlot->GetPosition();
		FVector2D Size = Refs.BoundsSlot->GetSize();
		const FVector2D OrigPos = Pos;
		const FVector2D OrigSize = Size;

		const bool bBoxContentVisible = IsSelfVisible(Refs.HideBoundingBox);

		const bool bNameVisible = bBoxContentVisible
			&& IsSelfVisible(Refs.TextHoverName)
			&& !Refs.TextHoverName->GetText().IsEmpty();
		FVector2D NameDesired = FVector2D::ZeroVector;
		if (bNameVisible && Refs.NameSlot)
		{
			if (!Refs.NameSlot->GetAutoSize())
			{
				Refs.NameSlot->SetAutoSize(true);
			}
			const float NameWrapW = FMath::Clamp(ViewportLocal.X * 0.44f, 220.0f, 520.0f);
			ConfigureTextWrap(Refs.TextHoverName, NameWrapW, true);
			EnsurePreLayoutDesiredSize(Refs.TextHoverName, NameDesired);
			const float TopOffset = -(FMath::Max(NameDesired.Y, 22.0f) + 4.0f);
			FMargin NameOffsets = Refs.NameSlot->GetOffsets();
			NameOffsets.Left = 0.0f;
			NameOffsets.Top = TopOffset;
			ApplyOffsetsIfChanged(Refs.NameSlot, NameOffsets);
		}

		FVector2D HelpBoxSize = FVector2D::ZeroVector;
		FVector2D HelpDesired = FVector2D::ZeroVector;
		const bool bHelpVisible = bBoxContentVisible
			&& IsSelfVisible(Refs.TextHoverHelp)
			&& !Refs.TextHoverHelp->GetText().IsEmpty();
		if (bHelpVisible)
		{
			MeasureHelpBoxLayout(Refs, ViewportLocal, HelpBoxSize, HelpDesired);
		}

		const FVector2D BottomEffSize = bBoxContentVisible
			? SyncBottomPromptLayout(Root, Refs, ViewportLocal, true)
			: FVector2D::ZeroVector;
		const bool bBottomVisible = bBoxContentVisible && BottomEffSize.X > 1.0f && BottomEffSize.Y > 1.0f;

		const int32 VisibleActionCount = (IsSelfVisible(Refs.ActionListCanvas) && IsSelfVisible(Refs.ActionListVBox))
			? CountVisibleChildren(Refs.ActionListVBox)
			: 0;
		const bool bActionSlideOpen = (Refs.ActionListVBox && Refs.ActionListVBox->RenderTransform.Translation.X > -190.0f)
			|| (Refs.ActionVBoxSlot && Refs.ActionVBoxSlot->GetPosition().X > -190.0f);
		const bool bActionOpen = VisibleActionCount > 0 && bActionSlideOpen;
		float ActionTotalH = 0.0f;
		float ActionMaxW = 0.0f;
		if (bActionOpen && Refs.ActionListVBox)
		{
			const int32 TotalChildren = Refs.ActionListVBox->GetChildrenCount();
			for (int32 ChildIndex = 0; ChildIndex < TotalChildren; ++ChildIndex)
			{
				UWidget* Child = Refs.ActionListVBox->GetChildAt(ChildIndex);
				if (!IsSelfVisible(Child))
				{
					continue;
				}
				Child->ForceLayoutPrepass();
				const FVector2D ChildDesired = Child->GetDesiredSize();
				ActionTotalH += FMath::Max(ChildDesired.Y, 28.0f);
				ActionMaxW = FMath::Max(ActionMaxW, ChildDesired.X);
			}
		}
		const float ActionOverhangW = bActionOpen ? FMath::Clamp(FMath::Max(ActionMaxW, 180.0f) + 14.0f, 190.0f, 250.0f) : 0.0f;

		// Repair negative/crushed box sizes and ensure thin objects don't clip open action rows via ClipToBounds.
		const float MinBoxW = FMath::Max(48.0f, bBottomVisible ? FMath::Min(BottomEffSize.X, ViewportLocal.X * 0.65f) : 48.0f);
		float MinBoxH = 44.0f;
		if (bActionOpen)
		{
			MinBoxH = FMath::Max(MinBoxH, FMath::Clamp(ActionTotalH + 8.0f, VisibleActionCount * 30.0f + 8.0f, 380.0f));
		}

		// Behind-camera or close-up projections can yield raw bounds like pos=(250,-5877) size=(1055x6616); center sanely around reticle.
		const bool bExplodedProjection = OrigSize.X <= 1.0f || OrigSize.Y <= 1.0f
			|| OrigSize.X > ViewportLocal.X * 0.90f || OrigSize.Y > ViewportLocal.Y * 0.90f
			|| OrigPos.Y < -140.0f || OrigPos.Y > ViewportLocal.Y + 60.0f
			|| OrigPos.X < -ViewportLocal.X * 0.45f || OrigPos.X > ViewportLocal.X * 1.15f;
		if (bExplodedProjection)
		{
			const float FallbackW = FMath::Clamp(ViewportLocal.X * 0.14f, MinBoxW, 240.0f);
			const float FallbackH = FMath::Clamp(ViewportLocal.Y * 0.18f, MinBoxH, 180.0f);
			Size = FVector2D(FallbackW, FallbackH);
			Pos = FVector2D(ViewportLocal.X * 0.5f - FallbackW * 0.5f, ViewportLocal.Y * 0.44f - FallbackH * 0.5f);
		}
		else
		{
			Size.X = FMath::Max(Size.X, MinBoxW);
			Size.Y = FMath::Max(Size.Y, MinBoxH);
		}

		const float SafeTop = bNameVisible
			? FMath::Clamp(NameDesired.Y + 10.0f, 34.0f, 110.0f)
			: 12.0f;

		const float HelpHeight = bHelpVisible ? HelpBoxSize.Y : 0.0f;
		const float HelpTailH = bHelpVisible ? FMath::Max(0.0f, HelpHeight - Size.Y) : 0.0f;
		const float BottomReserve = FMath::Max(
			bBottomVisible ? (BottomEffSize.Y + 14.0f) : 14.0f,
			HelpTailH + 14.0f);

		// Reserve full left overhang so help hints never clip past the left screen border.
		const float SafeLeft = bHelpVisible
			? FMath::Clamp(HelpBoxSize.X + 14.0f, 120.0f, ViewportLocal.X * 0.40f)
			: 12.0f;

		const float MaxEdge = ViewportLocal.X - 12.0f;
		const float TouchSafeEdge = FMath::Min(ViewportLocal.X - 10.0f, ViewportLocal.X * 0.74f);
		float SafeRight = MaxEdge;
		if (bActionOpen)
		{
			// Keep expanded action list inside viewport and clear of right-side touch action buttons (~26% right edge).
			SafeRight = FMath::Max(SafeLeft + 64.0f, TouchSafeEdge - ActionOverhangW);
		}

		// Clamp vertical placement and span while keeping the screen projection anchor stable.
		const float MaxSpanH = FMath::Max(MinBoxH, ViewportLocal.Y - SafeTop - BottomReserve);
		if (Pos.Y < SafeTop)
		{
			const float OrigBottomY = Pos.Y + Size.Y;
			Pos.Y = SafeTop;
			Size.Y = FMath::Clamp(OrigBottomY - Pos.Y, MinBoxH, MaxSpanH);
		}
		if (Size.Y > MaxSpanH)
		{
			Size.Y = MaxSpanH;
		}
		if (Pos.Y + Size.Y > ViewportLocal.Y - BottomReserve)
		{
			Pos.Y = FMath::Max(SafeTop, ViewportLocal.Y - BottomReserve - Size.Y);
		}

		// Clamp horizontal placement and span cleanly inside left/right safe zones.
		const float MaxSpanW = FMath::Max(MinBoxW, SafeRight - SafeLeft);
		if (Pos.X < SafeLeft)
		{
			const float OrigRightX = Pos.X + Size.X;
			Pos.X = SafeLeft;
			if (OrigRightX > Pos.X + 48.0f)
			{
				Size.X = FMath::Clamp(OrigRightX - Pos.X, MinBoxW, MaxSpanW);
			}
		}
		if (Size.X > MaxSpanW)
		{
			Size.X = MaxSpanW;
		}
		const float MaxBoxPosX = FMath::Max(SafeLeft, SafeRight - Size.X);
		if (Pos.X > MaxBoxPosX)
		{
			Pos.X = MaxBoxPosX;
		}
		const float TextRightLimit = bActionOpen ? TouchSafeEdge : MaxEdge;
		auto ClampOverhangRight = [SafeLeft, MaxBoxPosX, TextRightLimit, &Pos, &Size](bool bVisible, float OverhangWidth)
		{
			if (bVisible && OverhangWidth > Size.X && Pos.X + OverhangWidth > TextRightLimit)
			{
				const float ClampedW = FMath::Min(OverhangWidth, FMath::Max(0.0f, TextRightLimit - SafeLeft));
				Pos.X = FMath::Clamp(TextRightLimit - ClampedW, SafeLeft, MaxBoxPosX);
			}
		};
		ClampOverhangRight(bNameVisible, NameDesired.X);
		ClampOverhangRight(bBottomVisible, BottomEffSize.X);

		if (!Pos.Equals(OrigPos, 0.25f))
		{
			Refs.LookatPSlot->SetPosition(Pos);
		}
		if (!Size.Equals(OrigSize, 0.25f))
		{
			Refs.BoundsSlot->SetSize(Size);
		}

		static const bool bDetailedDiagnostics = FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics"));
		if (bDetailedDiagnostics)
		{
		const FString Summary = MakeDiagnosticSummary(
			ViewportLocal,
			OrigPos, OrigSize,
			Pos, Size,
			bNameVisible ? Refs.TextHoverName->GetText().ToString() : FString(),
			bBottomVisible ? Refs.TextHoverBottom->GetText().ToString() : FString(),
			bHelpVisible,
			bActionOpen,
			VisibleActionCount);
		if (!GWasHoverOpen || Summary != GLastHoverSummary)
		{
			UE_LOG(LogVotVMobileHover, Log, TEXT("MOBILE_HOVER_FIX: %s"), *Summary);
			GLastHoverSummary = Summary;
		}
		}
		GWasHoverOpen = true;
		return true;
	}

	static void PruneHoverFrameCache()
	{
		if (GLastHoverPruneFrame != MAX_uint64 && GFrameCounter - GLastHoverPruneFrame < 15)
		{
			return;
		}
		GLastHoverPruneFrame = GFrameCounter;
		for (auto It = GHoverFrameCache.CreateIterator(); It; ++It)
		{
			if (!It.Key().ResolveObjectPtr())
			{
				It.RemoveCurrent();
			}
		}
	}

	static void PrepareHoverWidgetBeforeTickIfNeeded(UUserWidget* Root, const FVector2D& ViewportLocal)
	{
		FHoverWidgetFrameCache& FrameState = GHoverFrameCache.FindOrAdd(FObjectKey(Root));
		if (FrameState.LastPreTickFrame == GFrameCounter)
		{
			return;
		}
		FrameState.LastPreTickFrame = GFrameCounter;
		PrepareHoverWidgetBeforeTick(Root, ViewportLocal);
	}

	static bool ClampHoverWidgetLayoutIfNeeded(UUserWidget* Root, const FVector2D& ViewportLocal)
	{
		FHoverWidgetFrameCache& FrameState = GHoverFrameCache.FindOrAdd(FObjectKey(Root));
		if (FrameState.LastPostTickFrame == GFrameCounter)
		{
			return FrameState.bLastHoverOpen;
		}
		FrameState.LastPostTickFrame = GFrameCounter;
		FrameState.bLastHoverOpen = ClampHoverWidgetLayout(Root, ViewportLocal);
		return FrameState.bLastHoverOpen;
	}

	static void UiHoverTickHook(UObject* Context, FFrame& TheStack, RESULT_DECL)
	{
		UUserWidget* Root = Cast<UUserWidget>(Context);
		UClass* Cls = Context ? Context->GetClass() : nullptr;
		static const FName NAME_TickFn(TEXT("Tick"));
		UFunction* TickFn = Cls ? Cls->FindFunctionByName(NAME_TickFn) : nullptr;
		FNativeFuncPtr* OrigPtr = TickFn ? GOriginalUiHoverTickFuncs.Find(FObjectKey(TickFn)) : nullptr;

		if (IsEngineExitRequested() || GExitPurge)
		{
			if (OrigPtr && *OrigPtr && *OrigPtr != &UiHoverTickHook)
			{
				(*OrigPtr)(Context, TheStack, RESULT_PARAM);
			}
			return;
		}

		const FVector2D ViewportLocal = IsUiHoverWidget(Root) ? ResolveUiLocalViewportSize(Root) : FVector2D::ZeroVector;
		if (ViewportLocal.X > 64.0f && ViewportLocal.Y > 64.0f)
		{
			PrepareHoverWidgetBeforeTickIfNeeded(Root, ViewportLocal);
		}

		if (OrigPtr && *OrigPtr && *OrigPtr != &UiHoverTickHook)
		{
			(*OrigPtr)(Context, TheStack, RESULT_PARAM);
		}

		if (ViewportLocal.X > 64.0f && ViewportLocal.Y > 64.0f)
		{
			if (!ClampHoverWidgetLayoutIfNeeded(Root, ViewportLocal) && GWasHoverOpen)
			{
				GWasHoverOpen = false;
				GLastHoverSummary.Reset();
			}
		}
	}

	static void EnsureUiTickHook(UUserWidget* Root)
	{
		if (!Root || IsEngineExitRequested() || GExitPurge)
		{
			return;
		}
		UClass* Cls = Root->GetClass();
		static const FName NAME_TickFn(TEXT("Tick"));
		UFunction* TickFn = Cls ? Cls->FindFunctionByName(NAME_TickFn) : nullptr;
		if (!TickFn || TickFn->GetOwnerClass() != Cls)
		{
			return;
		}
		if (TickFn->GetNativeFunc() == &UiHoverTickHook)
		{
			return;
		}
		FNativeFuncPtr OrigFunc = TickFn->GetNativeFunc();
		if (!OrigFunc)
		{
			return;
		}
		GOriginalUiHoverTickFuncs.Add(FObjectKey(TickFn), OrigFunc);
		TickFn->SetNativeFunc(&UiHoverTickHook);
		if (!GEnginePreExitHandle.IsValid())
		{
			GEnginePreExitHandle = FCoreDelegates::OnEnginePreExit.AddStatic(&ShutdownMobileHoverFix);
		}
		if (!GPreExitHandle.IsValid())
		{
			GPreExitHandle = FCoreDelegates::OnPreExit.AddStatic(&ShutdownMobileHoverFix);
		}
		UE_LOG(LogVotVMobileHover, Log, TEXT("MOBILE_HOVER_FIX: hooked Tick on %s"), *Cls->GetPathName());
	}
	static void FixSecondaryHoverWidget(UUserWidget* Widget, const FVector2D& ViewportLocal)
	{
		if (!Widget || Widget->IsPendingKillOrUnreachable() || Widget->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			return;
		}
		UWorld* World = Widget->GetWorld();
		if (!World || !World->IsGameWorld() || !Widget->IsVisible() || !Widget->WidgetTree)
		{
			return;
		}
		const FString ClassName = Widget->GetClass() ? Widget->GetClass()->GetName() : FString();
		if (!ClassName.StartsWith(TEXT("ui_hovertext")))
		{
			return;
		}

		UTextBlock* TextMain = Cast<UTextBlock>(Widget->WidgetTree->FindWidget(TEXT("TextBlock_41")));
		if (!TextMain || TextMain->GetText().IsEmpty() || !IsSelfVisible(TextMain))
		{
			return;
		}

		if (ClassName.Contains(TEXT("typing")))
		{
			// Original ui_hovertext_typing sets WrapTextAt=1000 with AutoWrapText=false.
			// Enabling AutoWrapText=true on TextBlock_41 inside its CanvasPanelSlot collapses text
			// to the narrow default slot width (~100px = one word per line). Keep AutoWrapText=false,
			// auto-size the canvas slot, and wrap cleanly at MaxWrap inside the tutorial backdrop.
			const float MaxWrap = FMath::Clamp(ViewportLocal.X * 0.62f, 380.0f, 880.0f);
			if (UCanvasPanelSlot* TextSlot = Cast<UCanvasPanelSlot>(TextMain->Slot))
			{
				if (!TextSlot->GetAutoSize())
				{
					TextSlot->SetAutoSize(true);
				}
			}
			ConfigureTextWrap(TextMain, MaxWrap, false);
			if (UWidget* Panel = Widget->WidgetTree->FindWidget(TEXT("CanvasPanel_0")))
			{
				const float TargetScale = ViewportLocal.X < 1040.0f
					? FMath::Clamp((ViewportLocal.X - 28.0f) / 1000.0f, 0.56f, 1.0f)
					: 1.0f;
				Panel->SetRenderTransformPivot(FVector2D(0.5f, 0.5f));
				Panel->SetRenderScale(FVector2D(TargetScale, TargetScale));
				if (UCanvasPanelSlot* RootSlot = Cast<UCanvasPanelSlot>(Panel->Slot))
				{
					FVector2D SlotPos = RootSlot->GetPosition();
					SlotPos.X = FMath::Clamp(SlotPos.X, 16.0f, ViewportLocal.X - 16.0f);
					SlotPos.Y = FMath::Clamp(SlotPos.Y, 24.0f, ViewportLocal.Y - 76.0f);
					RootSlot->SetPosition(SlotPos);
				}
			}
			return;
		}

		// Spatial/nametag/propHealth world-projected floating hover texts: prepass + clamp inside viewport.
		const float WorldWrap = FMath::Clamp(ViewportLocal.X * 0.42f, 220.0f, 440.0f);
		if (UCanvasPanelSlot* WorldTextSlot = Cast<UCanvasPanelSlot>(TextMain->Slot))
		{
			if (!WorldTextSlot->GetAutoSize())
			{
				WorldTextSlot->SetAutoSize(true);
			}
		}
		ConfigureTextWrap(TextMain, WorldWrap, false);
		FVector2D Desired = FVector2D::ZeroVector;
		EnsurePreLayoutDesiredSize(TextMain, Desired);

		UWidget* OuterCanvas = Widget->WidgetTree->FindWidget(TEXT("CanvasPanel_31"));
		if (!OuterCanvas)
		{
			OuterCanvas = Widget->WidgetTree->FindWidget(TEXT("canvas_root"));
		}
		UWidget* InnerCanvas = Widget->WidgetTree->FindWidget(TEXT("CanvasPanel"));
		if (InnerCanvas)
		{
			if (UCanvasPanelSlot* InnerSlot = Cast<UCanvasPanelSlot>(InnerCanvas->Slot))
			{
				InnerSlot->SetPosition(-Desired * 0.5f);
			}
		}

		if (OuterCanvas)
		{
			if (UCanvasPanelSlot* OuterSlot = Cast<UCanvasPanelSlot>(OuterCanvas->Slot))
			{
				const FVector2D CurScale = OuterCanvas->RenderTransform.Scale;
				const float ScaleX = CurScale.X > 0.05f ? CurScale.X : 1.0f;
				const float ScaleY = CurScale.Y > 0.05f ? CurScale.Y : 1.0f;
				const float HalfW = Desired.X * 0.5f * ScaleX;
				const float HalfH = Desired.Y * 0.5f * ScaleY;
				const float MinX = FMath::Min(ViewportLocal.X * 0.5f, HalfW + 10.0f);
				const float MaxX = FMath::Max(MinX, ViewportLocal.X - HalfW - 10.0f);
				const float MinY = FMath::Min(ViewportLocal.Y * 0.5f, HalfH + 10.0f);
				const float MaxY = FMath::Max(MinY, ViewportLocal.Y - HalfH - 10.0f);
				FVector2D Pos = OuterSlot->GetPosition();
				const FVector2D Clamped(FMath::Clamp(Pos.X, MinX, MaxX), FMath::Clamp(Pos.Y, MinY, MaxY));
				if (!Pos.Equals(Clamped, 0.25f))
				{
					OuterSlot->SetPosition(Clamped);
				}
			}
		}
	}
#endif
}

void TickMobileHoverPreTick()
{
	FMobilePerfScope Perf(EMobilePerfScope::HoverPre);
#if PLATFORM_ANDROID
	if (IsEngineExitRequested() || GExitPurge || GLastPreTickCallFrame == GFrameCounter)
	{
		return;
	}
	GLastPreTickCallFrame = GFrameCounter;

	PruneHoverFrameCache();
	const FHoverWidgetSnapshot Roots(GetMobileRenderCandidates().HoverRoots);
	for (const TWeakObjectPtr<UUserWidget>& WeakRoot : Roots)
	{
		UUserWidget* Root = WeakRoot.Get();
		if (!IsUiHoverWidget(Root))
		{
			continue;
		}

		EnsureUiTickHook(Root);

		const FVector2D ViewportLocal = ResolveUiLocalViewportSize(Root);
		if (ViewportLocal.X <= 64.0f || ViewportLocal.Y <= 64.0f)
		{
			continue;
		}

		PrepareHoverWidgetBeforeTickIfNeeded(Root, ViewportLocal);
	}
#endif
}

void TickMobileHoverPostTick()
{
	FMobilePerfScope Perf(EMobilePerfScope::HoverPost);
#if PLATFORM_ANDROID
	if (IsEngineExitRequested() || GExitPurge || GLastPostTickCallFrame == GFrameCounter)
	{
		return;
	}
	GLastPostTickCallFrame = GFrameCounter;

	PruneHoverFrameCache();
	const FMobileRenderCandidates& Candidates = GetMobileRenderCandidates();
	// Layout can call into widgets, so iterate weak snapshots of the short lists.
	const FHoverWidgetSnapshot Roots(Candidates.HoverRoots);
	const FHoverWidgetSnapshot HoverTexts(Candidates.HoverTextWidgets);

	bool bAnyHoverOpen = false;
	FVector2D CachedViewport = FVector2D::ZeroVector;

	for (const TWeakObjectPtr<UUserWidget>& WeakRoot : Roots)
	{
		UUserWidget* Root = WeakRoot.Get();
		if (!IsUiHoverWidget(Root))
		{
			continue;
		}
		EnsureUiTickHook(Root);

		const FHoverWidgetFrameCache* CachedState = GHoverFrameCache.Find(FObjectKey(Root));
		if (CachedState && CachedState->LastPostTickFrame == GFrameCounter)
		{
			bAnyHoverOpen |= CachedState->bLastHoverOpen;
			continue;
		}

		const FVector2D ViewportLocal = ResolveUiLocalViewportSize(Root);
		if (ViewportLocal.X <= 64.0f || ViewportLocal.Y <= 64.0f)
		{
			continue;
		}
		CachedViewport = ViewportLocal;
		if (ClampHoverWidgetLayoutIfNeeded(Root, ViewportLocal))
		{
			bAnyHoverOpen = true;
		}
	}

	for (const TWeakObjectPtr<UUserWidget>& WeakSecondary : HoverTexts)
	{
		UUserWidget* Secondary = WeakSecondary.Get();
		UWorld* World = Secondary ? Secondary->GetWorld() : nullptr;
		if (!World || !World->IsGameWorld())
		{
			continue;
		}
		FHoverWidgetFrameCache& FrameState = GHoverFrameCache.FindOrAdd(FObjectKey(Secondary));
		if (FrameState.LastPostTickFrame == GFrameCounter)
		{
			continue;
		}
		FrameState.LastPostTickFrame = GFrameCounter;
		const FVector2D ViewportLocal = CachedViewport.X > 64.0f ? CachedViewport : ResolveUiLocalViewportSize(Secondary);
		if (ViewportLocal.X > 64.0f && ViewportLocal.Y > 64.0f)
		{
			FixSecondaryHoverWidget(Secondary, ViewportLocal);
		}
	}

	if (!bAnyHoverOpen && GWasHoverOpen)
	{
		GWasHoverOpen = false;
		GLastHoverSummary.Reset();
	}
#endif
}

void ShutdownMobileHoverFix()
{
#if PLATFORM_ANDROID
	for (const TPair<FObjectKey, FNativeFuncPtr>& Pair : GOriginalUiHoverTickFuncs)
	{
		UFunction* TickFn = Cast<UFunction>(Pair.Key.ResolveObjectPtr());
		if (TickFn && Pair.Value && TickFn->GetNativeFunc() == &UiHoverTickHook)
		{
			TickFn->SetNativeFunc(Pair.Value);
		}
	}
	GOriginalUiHoverTickFuncs.Empty();
	GHoverFrameCache.Empty();
	GLastHoverSummary.Reset();
	GWasHoverOpen = false;
	GLastHoverPruneFrame = MAX_uint64;
	GLastPreTickCallFrame = MAX_uint64;
	GLastPostTickCallFrame = MAX_uint64;
	if (GEnginePreExitHandle.IsValid())
	{
		FCoreDelegates::OnEnginePreExit.Remove(GEnginePreExitHandle);
		GEnginePreExitHandle.Reset();
	}
	if (GPreExitHandle.IsValid())
	{
		FCoreDelegates::OnPreExit.Remove(GPreExitHandle);
		GPreExitHandle.Reset();
	}
#endif
}
