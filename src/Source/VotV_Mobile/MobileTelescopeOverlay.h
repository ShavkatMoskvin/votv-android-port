#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MobileRenderCandidates.h"
#include "MobilePerformanceProbe.h"
#include "MobileLocalization.h"
#include "Components/Image.h"
#include "Components/SceneCaptureComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Input/Events.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Styling/CoreStyle.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SDPIScaler.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "VotV_Mobile.h"

/**
 * Dedicated touch controls and diagnostics overlay for the observatory telescope UI (/Game/umg/interfaces/ui_telescope).
 * Drives telescope_C's move_* booleans and setInTelescope(false) directly because SetInputMode_UIOnlyEx + bShowMouseCursor
 * disables normal PlayerController movement/wheel forwarding.
 */
class FMobileTelescopeOverlay final
{
public:
	FMobileTelescopeOverlay()
	{
		auto AddBtn = [this](const TCHAR* Label, const TCHAR* SubLabel, FName MoveProp, float X, float Y, float W, float H, bool bExit = false)
		{
			FTelescopeButton Btn;
			Btn.Label = Label;
			Btn.SubLabel = SubLabel;
			Btn.MoveProperty = MoveProp;
			Btn.Anchor = FVector2D(X, Y);
			Btn.Size = FVector2D(W, H);
			Btn.bExit = bExit;
			Buttons.Add(MoveTemp(Btn));
		};

		// Left-hand D-pad for smooth pan/pitch without obscuring the center eyepiece view.
		AddBtn(TEXT("▲"), TEXT(""), TEXT("move_up"), 0.13f, 0.63f, 64.0f, 64.0f);
		AddBtn(TEXT("▼"), TEXT(""), TEXT("move_down"), 0.13f, 0.85f, 64.0f, 64.0f);
		AddBtn(TEXT("◀"), TEXT(""), TEXT("move_left"), 0.06f, 0.74f, 64.0f, 64.0f);
		AddBtn(TEXT("▶"), TEXT(""), TEXT("move_right"), 0.20f, 0.74f, 64.0f, 64.0f);
		// Right-hand zoom & exit controls.
		AddBtn(TEXT("+"), TEXT("ЗУМ"), TEXT("move_zoomIn"), 0.90f, 0.64f, 74.0f, 74.0f);
		AddBtn(TEXT("−"), TEXT("ОТД"), TEXT("move_zoomOut"), 0.90f, 0.80f, 74.0f, 74.0f);
		AddBtn(TEXT("✕"), TEXT("ВЫХОД"), NAME_None, 0.91f, 0.11f, 108.0f, 52.0f, true);
	}

	~FMobileTelescopeOverlay()
	{
		Reset();
		RemoveOverlay();
	}

	bool IsActive() const
	{
		return bOverlayVisible && ActiveScope.IsValid() && ActiveWidget.IsValid();
	}

	void Reset()
	{
		AActor* ScopeActor = ActiveScope.Get();
		Pointers.Empty();
		for (int32 Index = 0; Index < Buttons.Num(); ++Index)
		{
			SetButtonVisual(Index, false);
			if (IsValid(ScopeActor) && !Buttons[Index].MoveProperty.IsNone())
			{
				SetMoveBool(ScopeActor, Buttons[Index].MoveProperty, false);
			}
		}
	}

	void RemoveOverlay()
	{
		if (Overlay.IsValid() && OverlayViewport.IsValid())
		{
			OverlayViewport->RemoveViewportWidgetContent(Overlay.ToSharedRef());
		}
		Overlay.Reset();
		OverlayViewport.Reset();
		for (FTelescopeButton& Btn : Buttons)
		{
			Btn.Widget.Reset();
			Btn.Slot = nullptr;
		}
		LastScale = -1.0f;
		LastOpacity = -1.0f;
		bOverlayVisible = false;
	}

	void Tick(APlayerController* PC, bool bSuspended, bool bAppActive, bool bEditingLayout, float ButtonScale, float ButtonOpacity)
	{
		CurrentOpacity = ButtonOpacity;
		AActor* NewScope = nullptr;
		UUserWidget* NewWidget = (!bSuspended && bAppActive && !bEditingLayout && IsValid(PC) && !PC->IsPaused() && !VotVMobileInputGuard::IsCoopPauseMenuOpen())
			? FindActiveTelescopeWidget(PC, NewScope) : nullptr;

		if (NewWidget != ActiveWidget.Get() || NewScope != ActiveScope.Get())
		{
			Reset();
			ActiveWidget = NewWidget;
			ActiveScope = NewScope;
			if (NewWidget && NewScope)
			{
				LogTelescopeDiagnostics(PC, NewWidget, NewScope);
			}
		}

		const bool bShouldShow = IsValid(NewWidget) && IsValid(NewScope);
		if (!bShouldShow)
		{
			bOverlayVisible = false;
			if (Overlay.IsValid())
			{
				Overlay->SetVisibility(EVisibility::Collapsed);
			}
			return;
		}

		EnsureOverlay(ButtonScale, ButtonOpacity);
		bOverlayVisible = Overlay.IsValid();
		if (Overlay.IsValid())
		{
			Overlay->SetVisibility(EVisibility::SelfHitTestInvisible);
		}
	}

	bool HandleTouchDown(const FPointerEvent& Event)
	{
		if (!Event.IsTouchEvent() || !IsActive() || !Overlay.IsValid()) { return false; }
		const FVector2D ScreenPos = Event.GetScreenSpacePosition();
		for (int32 Index = 0; Index < Buttons.Num(); ++Index)
		{
			const FTelescopeButton& Btn = Buttons[Index];
			if (!Btn.Widget.IsValid()) { continue; }
			const FGeometry& Geometry = Btn.Widget->GetCachedGeometry();
			const FVector2D Local = Geometry.AbsoluteToLocal(ScreenPos);
			const FVector2D Size = Geometry.GetLocalSize();
			if (Size.X > 0.0f && Size.Y > 0.0f && Local.X >= 0.0f && Local.Y >= 0.0f && Local.X <= Size.X && Local.Y <= Size.Y)
			{
				const uint64 Pointer = MakePointerId(Event);
				Pointers.Add(Pointer, Index);
				if (Btn.bExit)
				{
					SetButtonVisual(Index, true);
					ExitTelescope(ActiveScope.Get());
				}
				else
				{
					SetButtonState(Index, true);
				}
				return true;
			}
		}
		return false;
	}

	bool HandleTouchMove(const FPointerEvent& Event) const
	{
		return Event.IsTouchEvent() && Pointers.Contains(MakePointerId(Event));
	}

	bool HandleTouchUp(const FPointerEvent& Event)
	{
		if (!Event.IsTouchEvent()) { return false; }
		int32 Index = INDEX_NONE;
		if (!Pointers.RemoveAndCopyValue(MakePointerId(Event), Index)) { return false; }
		if (!Pointers.FindKey(Index))
		{
			if (Buttons[Index].bExit) { SetButtonVisual(Index, false); }
			else { SetButtonState(Index, false); }
		}
		return true;
	}

private:
	struct FTelescopeButton
	{
		FString Label;
		FString SubLabel;
		FName MoveProperty;
		FVector2D Anchor;
		FVector2D Size;
		bool bExit = false;
		bool bDown = false;
		SConstraintCanvas::FSlot* Slot = nullptr;
		TSharedPtr<SBorder> Widget;
	};

	static uint64 MakePointerId(const FPointerEvent& Event)
	{
		return (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	}

	static FLinearColor RestingBorderColor(const FTelescopeButton& Btn)
	{
		return Btn.bExit ? FLinearColor(1.0f, 0.64f, 0.08f) : FLinearColor(0.84f, 0.78f, 0.59f);
	}

	static void SetMoveBool(AActor* ScopeActor, FName PropName, bool bValue)
	{
		if (!IsValid(ScopeActor) || PropName.IsNone()) { return; }
		if (FBoolProperty* Prop = FindFProperty<FBoolProperty>(ScopeActor->GetClass(), PropName))
		{
			Prop->SetPropertyValue_InContainer(ScopeActor, bValue);
		}
	}

	void SetButtonVisual(int32 Index, bool bDown)
	{
		if (!Buttons.IsValidIndex(Index)) { return; }
		FTelescopeButton& Btn = Buttons[Index];
		Btn.bDown = bDown;
		if (Btn.Widget.IsValid())
		{
			Btn.Widget->SetBorderBackgroundColor(bDown ? FLinearColor(1.0f, 0.65f, 0.15f, 1.0f) : RestingBorderColor(Btn));
		}
	}

	void SetButtonState(int32 Index, bool bDown)
	{
		if (!Buttons.IsValidIndex(Index)) { return; }
		const bool bChanged = Buttons[Index].bDown != bDown;
		SetButtonVisual(Index, bDown);
		if (bChanged && !Buttons[Index].MoveProperty.IsNone())
		{
			SetMoveBool(ActiveScope.Get(), Buttons[Index].MoveProperty, bDown);
		}
	}

	void ExitTelescope(AActor* ScopeActor)
	{
		Reset();
		if (!IsValid(ScopeActor)) { return; }
		UFunction* ExitFn = ScopeActor->FindFunction(TEXT("setInTelescope"));
		if (!ExitFn)
		{
			UE_LOG(LogTemp, Warning, TEXT("TOUCH_TELESCOPE_EXIT_MISSING_FN: actor=%s"), *ScopeActor->GetPathName());
			return;
		}
		FStructOnScope Params(ExitFn);
		if (uint8* Memory = Params.GetStructMemory())
		{
			for (TFieldIterator<FBoolProperty> It(ExitFn); It; ++It)
			{
				if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					It->SetPropertyValue_InContainer(Memory, false);
				}
			}
			ScopeActor->ProcessEvent(ExitFn, Memory);
			UE_LOG(LogTemp, Display, TEXT("TOUCH_TELESCOPE_EXIT: actor=%s"), *ScopeActor->GetPathName());
		}
	}

	static UUserWidget* FindActiveTelescopeWidget(APlayerController* PC, AActor*& OutScope)
	{
		FMobilePerfScope Perf(EMobilePerfScope::TelescopeDiscovery);
		OutScope = nullptr;
		const UWorld* World = IsValid(PC) ? PC->GetWorld() : nullptr;
		if (!World) { return nullptr; }
		for (const TWeakObjectPtr<UUserWidget>& WeakWidget : GetMobileRenderCandidates().TelescopeWidgets)
		{
			UUserWidget* Widget = WeakWidget.Get();
			if (!IsValid(Widget) || Widget->GetWorld() != World || !Widget->IsVisible() || (!Widget->IsInViewport() && !Widget->GetParent())) { continue; }
			if (const FObjectPropertyBase* ScopeProp = FindFProperty<FObjectPropertyBase>(Widget->GetClass(), TEXT("scope")))
			{
				OutScope = Cast<AActor>(ScopeProp->GetObjectPropertyValue_InContainer(Widget));
			}
			return Widget;
		}
		return nullptr;
	}

	static void LogTelescopeDiagnostics(APlayerController* PC, UUserWidget* Widget, AActor* ScopeActor)
	{
		USceneCaptureComponent2D* Cam = nullptr;
		if (const FObjectPropertyBase* CamProp = FindFProperty<FObjectPropertyBase>(ScopeActor->GetClass(), TEXT("cam")))
		{
			Cam = Cast<USceneCaptureComponent2D>(CamProp->GetObjectPropertyValue_InContainer(ScopeActor));
		}
		UTextureRenderTarget2D* RT = Cam ? Cam->TextureTarget : nullptr;
		UImage* ImgRt = Cast<UImage>(Widget->GetWidgetFromName(TEXT("img_rt")));
		UObject* BrushObj = ImgRt ? ImgRt->Brush.GetResourceObject() : nullptr;
		const UMaterialInterface* ImgMat = Cast<UMaterialInterface>(BrushObj);
		const UMaterial* ImgBase = ImgMat ? ImgMat->GetMaterial() : nullptr;
		const bool bImgShaderValid = ImgMat && VotVMobileRenderGuard::HasValidMobileShaderMap(ImgMat);

		const UMaterialInterface* BackMat = nullptr;
		if (const FObjectPropertyBase* BackProp = FindFProperty<FObjectPropertyBase>(ScopeActor->GetClass(), TEXT("back")))
		{
			if (const UStaticMeshComponent* BackMesh = Cast<UStaticMeshComponent>(BackProp->GetObjectPropertyValue_InContainer(ScopeActor)))
			{
				BackMat = BackMesh->GetMaterial(0);
			}
		}
		const bool bBackShaderValid = BackMat && VotVMobileRenderGuard::HasValidMobileShaderMap(BackMat);

		UE_LOG(LogTemp, Display,
			TEXT("TOUCH_TELESCOPE_ACTIVE: widget=%s scope=%s cursor=%d cam=%s captureEveryFrame=%d captureSource=%d renderMode=%d fov=%.1f showOnlyActors=%d showOnlyComps=%d rt=%s (%dx%d fmt=%d res=%d) imgMat=%s imgBase=%s imgShaderValid=%d backMat=%s backShaderValid=%d"),
			*Widget->GetPathName(), *ScopeActor->GetPathName(), PC ? int32(PC->bShowMouseCursor) : -1,
			*GetPathNameSafe(Cam), Cam ? int32(Cam->bCaptureEveryFrame) : -1,
			Cam ? int32(Cam->CaptureSource) : -1, Cam ? int32(Cam->PrimitiveRenderMode) : -1,
			Cam ? Cam->FOVAngle : -1.0f,
			Cam ? Cam->ShowOnlyActors.Num() : -1, Cam ? Cam->ShowOnlyComponents.Num() : -1,
			*GetPathNameSafe(RT), RT ? RT->SizeX : 0, RT ? RT->SizeY : 0,
			RT ? int32(RT->RenderTargetFormat) : -1, (RT && RT->Resource != nullptr) ? 1 : 0,
			*GetPathNameSafe(BrushObj), *GetPathNameSafe(ImgBase), bImgShaderValid ? 1 : 0,
			*GetPathNameSafe(BackMat), bBackShaderValid ? 1 : 0);
	}

	void EnsureOverlay(float ButtonScale, float ButtonOpacity)
	{
		UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr;
		if (OverlayViewport.Get() != Viewport) { RemoveOverlay(); }
		if (!Viewport) { return; }

		if (!Overlay.IsValid())
		{
			UObject* PixelFont = LoadObject<UObject>(nullptr, TEXT("/Game/main/fonts/font_terminal.font_terminal"));
			const FSlateFontInfo MainFont = PixelFont ? FSlateFontInfo(PixelFont, 20) : FCoreStyle::GetDefaultFontStyle("Bold", 15);
			const FSlateFontInfo SubFont = PixelFont ? FSlateFontInfo(PixelFont, 12) : FCoreStyle::GetDefaultFontStyle("Bold", 9);

			SAssignNew(Overlay, SConstraintCanvas).Visibility(EVisibility::Collapsed);
			for (FTelescopeButton& Btn : Buttons)
			{
				TSharedRef<SVerticalBox> Box = SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
					[
						SNew(STextBlock).Text(FText::FromString(Btn.Label)).Font(MainFont)
						.ColorAndOpacity(Btn.bExit ? FLinearColor(1.0f, 0.72f, 0.18f) : FLinearColor(0.94f, 0.87f, 0.68f))
					];
				if (!Btn.SubLabel.IsEmpty())
				{
					const FString Sub = Btn.SubLabel;
					const bool bIsExit = Btn.bExit;
					Box->AddSlot().AutoHeight().HAlign(HAlign_Center)
					[
						SNew(STextBlock)
						.Text_Lambda([Sub, bIsExit]()
						{
							if (bIsExit || Sub == TEXT("\x0412\x042B\x0425\x041E\x0414"))
							{
								return FText::FromString(VotvMobText(TEXT("\x0412\x042B\x0425\x041E\x0414"), TEXT("EXIT")));
							}
							if (Sub == TEXT("\x0417\x0423\x041C"))
							{
								return FText::FromString(VotvMobText(TEXT("\x0417\x0423\x041C"), TEXT("ZOOM")));
							}
							if (Sub == TEXT("\x041E\x0422\x0414"))
							{
								return FText::FromString(VotvMobText(TEXT("\x041E\x0422\x0414"), TEXT("OUT")));
							}
							return FText::FromString(Sub);
						})
						.Font(SubFont)
						.ColorAndOpacity(Btn.bExit ? FLinearColor(1.0f, 0.65f, 0.08f) : FLinearColor(0.84f, 0.78f, 0.59f))
					];
				}

				SConstraintCanvas::FSlot& Slot = Overlay->AddSlot()
					.Anchors(FAnchors(Btn.Anchor.X, Btn.Anchor.Y))
					.Alignment(FVector2D(0.5f, 0.5f))
					.Offset(FMargin(0, 0, Btn.Size.X * ButtonScale, Btn.Size.Y * ButtonScale))
					[
						SAssignNew(Btn.Widget, SBorder)
						.Visibility(EVisibility::HitTestInvisible)
						.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
						.BorderBackgroundColor(RestingBorderColor(Btn)).Padding(1)
						.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
						[
							SNew(SDPIScaler)
							.DPIScale_Lambda([this]() { return FMath::Clamp(LastScale > 0.0f ? LastScale : 1.0f, 0.4f, 2.5f); })
							[
								SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
								.BorderBackgroundColor_Lambda([this]() { return FLinearColor(0.015f, 0.015f, 0.015f, CurrentOpacity); })
								.Padding(3).HAlign(HAlign_Center).VAlign(VAlign_Center)
								[
									Box
								]
							]
						]
					];
				Btn.Slot = &Slot;
			}
			// ZOrder 155 stays above normal ActionOverlay (150) and ui_telescope (0).
			Viewport->AddViewportWidgetContent(Overlay.ToSharedRef(), 155);
			OverlayViewport = Viewport;
		}

		if (!FMath::IsNearlyEqual(LastScale, ButtonScale, 0.001f) || !FMath::IsNearlyEqual(LastOpacity, ButtonOpacity, 0.001f))
		{
			LastScale = ButtonScale;
			LastOpacity = ButtonOpacity;
			for (FTelescopeButton& Btn : Buttons)
			{
				if (Btn.Slot)
				{
					Btn.Slot->Offset(FMargin(0, 0, Btn.Size.X * ButtonScale, Btn.Size.Y * ButtonScale));
				}
				if (Btn.Widget.IsValid())
				{
					Btn.Widget->Invalidate(EInvalidateWidgetReason::Layout);
				}
			}
			if (Overlay.IsValid())
			{
				Overlay->Invalidate(EInvalidateWidgetReason::Layout);
			}
		}
	}

	TArray<FTelescopeButton> Buttons;
	TMap<uint64, int32> Pointers;
	TSharedPtr<SConstraintCanvas> Overlay;
	TWeakObjectPtr<UGameViewportClient> OverlayViewport;
	TWeakObjectPtr<UUserWidget> ActiveWidget;
	TWeakObjectPtr<AActor> ActiveScope;
	float CurrentOpacity = 0.52f;
	float LastScale = -1.0f;
	float LastOpacity = -1.0f;
	bool bOverlayVisible = false;
};
