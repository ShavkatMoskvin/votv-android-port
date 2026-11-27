#pragma once

#include "CoreMinimal.h"
#include "MobileLocalization.h"
#include "MobilePerformanceProbe.h"
#include "MobileRenderCandidates.h"
#include "VotV_Mobile.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "Styling/CoreStyle.h"
#include "UObject/UnrealType.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SDPIScaler.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

/**
 * Automatic touch numeric keypad overlay when a world passwordLock actor has isFocused == true.
 * Routes NumPad 0-9 / Add (+) / Subtract (-) through PlayerController::InputKey so
 * mainPlayer::anyKeyEvent -> passwordLock::playerAnykey executes original sound, VFX, and unlock logic.
 */
class FMobilePinpadOverlay final
{
public:
	FMobilePinpadOverlay()
	{
		const TCHAR* DigitLabels[9] = {
			TEXT("1"), TEXT("2"), TEXT("3"),
			TEXT("4"), TEXT("5"), TEXT("6"),
			TEXT("7"), TEXT("8"), TEXT("9")
		};
		const FKey DigitKeys[9] = {
			EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree,
			EKeys::NumPadFour, EKeys::NumPadFive, EKeys::NumPadSix,
			EKeys::NumPadSeven, EKeys::NumPadEight, EKeys::NumPadNine
		};

		for (int32 i = 0; i < 9; ++i)
		{
			FPinpadButton Btn;
			Btn.Label = DigitLabels[i];
			Btn.Key = DigitKeys[i];
			Btn.Row = i / 3;
			Btn.Col = i % 3;
			Buttons.Add(MoveTemp(Btn));
		}

		// Bottom row: Clear (-), 0, Submit (+)
		{
			FPinpadButton Btn;
			Btn.Label = TEXT("СБР");
			Btn.Key = EKeys::Subtract;
			Btn.Row = 3;
			Btn.Col = 0;
			Btn.bAccent = false;
			Buttons.Add(MoveTemp(Btn));
		}
		{
			FPinpadButton Btn;
			Btn.Label = TEXT("0");
			Btn.Key = EKeys::NumPadZero;
			Btn.Row = 3;
			Btn.Col = 1;
			Buttons.Add(MoveTemp(Btn));
		}
		{
			FPinpadButton Btn;
			Btn.Label = TEXT("ОК");
			Btn.Key = EKeys::Add;
			Btn.Row = 3;
			Btn.Col = 2;
			Btn.bAccent = true;
			Buttons.Add(MoveTemp(Btn));
		}
		{
			FPinpadButton Btn;
			Btn.Label = TEXT("✕");
			Btn.bClose = true;
			Buttons.Add(MoveTemp(Btn));
		}
	}

	~FMobilePinpadOverlay()
	{
		Reset(nullptr);
		RemoveOverlay();
	}

	bool IsActive() const
	{
		return bOverlayVisible && ActiveLock.IsValid();
	}

	void Reset(APlayerController* PC)
	{
		ResetQueuedKeys(PC);
		Pointers.Empty();
		for (int32 i = 0; i < Buttons.Num(); ++i)
		{
			SetButtonVisual(i, false);
		}
	}

	void ResetQueuedKeys(APlayerController* PC)
	{
		if (PressedKey.IsValid() && IsValid(PC))
		{
			PC->InputKey(PressedKey, IE_Released, 0.0f, false);
		}
		PressedKey = FKey();
		QueuedKeys.Empty();
		QueueHead = 0;
	}


	void RemoveOverlay()
	{
		if (Overlay.IsValid() && OverlayViewport.IsValid())
		{
			OverlayViewport->RemoveViewportWidgetContent(Overlay.ToSharedRef());
		}
		Overlay.Reset();
		OverlayViewport.Reset();
		ContainerBorder.Reset();
		DisplayText.Reset();
		for (FPinpadButton& Btn : Buttons)
		{
			Btn.Widget.Reset();
		}
		bOverlayVisible = false;
	}

	void Tick(APlayerController* PC, bool bSuspended, bool bAppActive, bool bEditingLayout, float ButtonScale, float ButtonOpacity)
	{
		CurrentScale = FMath::Clamp(ButtonScale, 0.55f, 1.85f);
		CurrentOpacity = FMath::Clamp(ButtonOpacity, 0.25f, 1.0f);

		// Always release any active pressed key before checking lock/pause changes so keys never stick down.
		const bool bWasHoldingKey = PressedKey.IsValid();
		if (bWasHoldingKey)
		{
			if (IsValid(PC))
			{
				PC->InputKey(PressedKey, IE_Released, 0.0f, false);
			}
			PressedKey = FKey();
		}

		AActor* FocusedLock = (!bSuspended && IsValid(PC)) ? ResolveFocusedLock(PC) : nullptr;
		if (FocusedLock != ActiveLock.Get())
		{
			Reset(PC);
			ActiveLock = FocusedLock;
			if (IsValid(FocusedLock))
			{
				UE_LOG(LogTemp, Display, TEXT("MOBILE_PINPAD: focused lock=%s"), *FocusedLock->GetPathName());
			}
		}

		const bool bCanShow = IsValid(FocusedLock) && !bSuspended && bAppActive && !bEditingLayout && IsValid(PC) && !PC->IsPaused() && !VotVMobileInputGuard::IsCoopPauseMenuOpen();
		if (!bCanShow)
		{
			Reset(PC);
			bOverlayVisible = false;
			if (Overlay.IsValid())
			{
				Overlay->SetVisibility(EVisibility::Collapsed);
			}
			return;
		}

		if (!bWasHoldingKey)
		{
			PumpKeys(PC);
		}

		EnsureOverlay();
		bOverlayVisible = Overlay.IsValid();
		if (Overlay.IsValid())
		{
			Overlay->SetVisibility(EVisibility::SelfHitTestInvisible);
			if (DisplayText.IsValid())
			{
				const FString Entered = ReadInPassword(FocusedLock);
				DisplayText->SetText(FText::FromString(Entered.IsEmpty()
					? FString(VotvMobText(TEXT("КОД: _ _ _ _"), TEXT("PIN: _ _ _ _")))
					: FString::Printf(TEXT("%s %s"), VotvMobText(TEXT("КОД:"), TEXT("PIN:")), *Entered)));
			}
		}
	}

	bool HandleTouchDown(APlayerController* PC, const FPointerEvent& Event)
	{
		if (!Event.IsTouchEvent() || !IsActive() || !Overlay.IsValid()) { return false; }
		const FVector2D ScreenPos = Event.GetScreenSpacePosition();
		for (int32 i = 0; i < Buttons.Num(); ++i)
		{
			const FPinpadButton& Btn = Buttons[i];
			if (!Btn.Widget.IsValid()) { continue; }
			const FGeometry& Geometry = Btn.Widget->GetCachedGeometry();
			const FVector2D Local = Geometry.AbsoluteToLocal(ScreenPos);
			const FVector2D Size = Geometry.GetLocalSize();
			if (Size.X > 0.0f && Size.Y > 0.0f && Local.X >= 0.0f && Local.Y >= 0.0f && Local.X <= Size.X && Local.Y <= Size.Y)
			{
				Pointers.Add(MakePointerId(Event), i);
				SetButtonVisual(i, true);
				if (Btn.bClose)
				{
					UnfocusLock(PC, ActiveLock.Get());
				}
				else if (Btn.Key.IsValid())
				{
					QueuedKeys.Add(Btn.Key);
				}
				return true;
			}
		}
		// Swallow touches inside the pinpad backing border so taps don't accidentally pan camera between keys.
		if (ContainerBorder.IsValid())
		{
			const FGeometry& BgGeom = ContainerBorder->GetCachedGeometry();
			const FVector2D BgLocal = BgGeom.AbsoluteToLocal(ScreenPos);
			const FVector2D BgSize = BgGeom.GetLocalSize();
			if (BgSize.X > 0.0f && BgSize.Y > 0.0f && BgLocal.X >= 0.0f && BgLocal.Y >= 0.0f && BgLocal.X <= BgSize.X && BgLocal.Y <= BgSize.Y)
			{
				Pointers.Add(MakePointerId(Event), INDEX_NONE);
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
		if (Index >= 0 && !Pointers.FindKey(Index))
		{
			SetButtonVisual(Index, false);
		}
		return true;
	}

private:
	struct FPinpadButton
	{
		FString Label;
		FKey Key;
		int32 Row = 0;
		int32 Col = 0;
		bool bAccent = false;
		bool bClose = false;
		bool bDown = false;
		TSharedPtr<SBorder> Widget;
	};

	static uint64 MakePointerId(const FPointerEvent& Event)
	{
		return (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	}

	static bool IsPasswordLockActor(const AActor* Actor)
	{
		return IsValid(Actor) && Actor->GetClass() && Actor->GetClass()->GetName().StartsWith(TEXT("passwordLock"));
	}

	static bool IsActorFocused(const AActor* Actor)
	{
		if (!IsValid(Actor)) { return false; }
		if (const FBoolProperty* FocusProp = FindFProperty<FBoolProperty>(Actor->GetClass(), TEXT("isFocused")))
		{
			return FocusProp->GetPropertyValue_InContainer(Actor);
		}
		return false;
	}

	static FString ReadInPassword(const AActor* Actor)
	{
		if (!IsValid(Actor)) { return FString(); }
		if (const FStrProperty* PassProp = FindFProperty<FStrProperty>(Actor->GetClass(), TEXT("inPassword")))
		{
			return PassProp->GetPropertyValue_InContainer(Actor);
		}
		return FString();
	}

	AActor* ResolveFocusedLock(APlayerController* PC)
	{
		FMobilePerfScope Perf(EMobilePerfScope::PinpadDiscovery);
		AActor* Cached = ActiveLock.Get();
		UWorld* World = PC ? PC->GetWorld() : nullptr;
		if (!World) { return nullptr; }
		if (IsPasswordLockActor(Cached) && Cached->GetWorld() == World && IsActorFocused(Cached))
		{
			return Cached;
		}
		const double Now = FPlatformTime::Seconds();
		if (Now - LastScanTime < 0.20)
		{
			return nullptr;
		}
		LastScanTime = Now;
		for (const TWeakObjectPtr<UClass>& WeakClass : GetMobileRenderCandidates().PinpadActorClasses)
		{
			UClass* Class = WeakClass.Get();
			if (!Class) { continue; }
			// Keep UE's active-level and pending-kill filtering on the typed iterator.
			for (TActorIterator<AActor> It(World, Class); It; ++It)
			{
				AActor* Actor = *It;
				if (IsPasswordLockActor(Actor) && IsActorFocused(Actor)) { return Actor; }
			}
		}
		return nullptr;
	}

	void UnfocusLock(APlayerController* PC, AActor* LockActor)
	{
		Reset(PC);
		if (!IsValid(LockActor)) { return; }
		if (UFunction* UnfocusFn = LockActor->FindFunction(TEXT("unfocus")))
		{
			LockActor->ProcessEvent(UnfocusFn, nullptr);
		}
		else if (FBoolProperty* FocusProp = FindFProperty<FBoolProperty>(LockActor->GetClass(), TEXT("isFocused")))
		{
			FocusProp->SetPropertyValue_InContainer(LockActor, false);
		}
	}

	void PumpKeys(APlayerController* PC)
	{
		if (PressedKey.IsValid())
		{
			if (IsValid(PC))
			{
				PC->InputKey(PressedKey, IE_Released, 0.0f, false);
			}
			PressedKey = FKey();
			return;
		}
		if (QueueHead >= QueuedKeys.Num())
		{
			QueuedKeys.Empty();
			QueueHead = 0;
			return;
		}
		AActor* Lock = ActiveLock.Get();
		if (!IsValid(PC) || !IsPasswordLockActor(Lock) || !IsActorFocused(Lock))
		{
			QueuedKeys.Empty();
			QueueHead = 0;
			return;
		}
		PressedKey = QueuedKeys[QueueHead++];
		PC->InputKey(PressedKey, IE_Pressed, 1.0f, false);
	}

	static FLinearColor RestingBorderColor(const FPinpadButton& Btn)
	{
		if (Btn.bClose) { return FLinearColor(0.95f, 0.32f, 0.24f, 0.95f); }
		if (Btn.bAccent) { return FLinearColor(0.32f, 0.88f, 0.44f, 0.95f); }
		return FLinearColor(0.84f, 0.78f, 0.59f, 0.92f);
	}

	void SetButtonVisual(int32 Index, bool bDown)
	{
		if (!Buttons.IsValidIndex(Index)) { return; }
		Buttons[Index].bDown = bDown;
		if (Buttons[Index].Widget.IsValid())
		{
			Buttons[Index].Widget->SetBorderBackgroundColor(
				bDown ? FLinearColor(1.0f, 0.65f, 0.15f, 1.0f) : RestingBorderColor(Buttons[Index]));
		}
	}

	void EnsureOverlay()
	{
		UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr;
		if (OverlayViewport.Get() != Viewport) { RemoveOverlay(); }
		if (!Viewport || Overlay.IsValid()) { return; }

		UObject* PixelFont = LoadObject<UObject>(nullptr, TEXT("/Game/main/fonts/font_terminal.font_terminal"));
		const FSlateFontInfo HeaderFont = PixelFont ? FSlateFontInfo(PixelFont, 14) : FCoreStyle::GetDefaultFontStyle("Bold", 12);
		const FSlateFontInfo KeyFont = PixelFont ? FSlateFontInfo(PixelFont, 18) : FCoreStyle::GetDefaultFontStyle("Bold", 15);
		const FSlateBrush* White = FCoreStyle::Get().GetBrush("WhiteBrush");

		TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);

		// Header row: display + close button
		FPinpadButton& CloseBtn = Buttons.Last();
		Rows->AddSlot().AutoHeight().Padding(FMargin(0, 0, 0, 6))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(FMargin(2, 0, 6, 0))
			[
				SAssignNew(DisplayText, STextBlock)
				.Text_Lambda([]() { return FText::FromString(VotvMobText(TEXT("КОД: _ _ _ _"), TEXT("PIN: _ _ _ _"))); })
				.Font(HeaderFont)
				.ColorAndOpacity(FLinearColor(0.96f, 0.90f, 0.72f, 1.0f))
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(44.0f).HeightOverride(34.0f)
				[
					SAssignNew(CloseBtn.Widget, SBorder)
					.Visibility(EVisibility::HitTestInvisible)
					.BorderImage(White)
					.BorderBackgroundColor(RestingBorderColor(CloseBtn))
					.Padding(1.0f)
					[
						SNew(SBorder)
						.BorderImage(White)
						.BorderBackgroundColor(FLinearColor(0.14f, 0.04f, 0.04f, 0.92f))
						.HAlign(HAlign_Center).VAlign(VAlign_Center)
						[
							SNew(STextBlock).Text(FText::FromString(CloseBtn.Label)).Font(HeaderFont)
							.ColorAndOpacity(FLinearColor(1.0f, 0.78f, 0.74f, 1.0f))
						]
					]
				]
			]
		];

		// 4 rows x 3 columns
		for (int32 r = 0; r < 4; ++r)
		{
			TSharedRef<SHorizontalBox> RowBox = SNew(SHorizontalBox);
			for (int32 c = 0; c < 3; ++c)
			{
				const int32 BtnIdx = r * 3 + c;
				FPinpadButton& Btn = Buttons[BtnIdx];
				const FSlateFontInfo& UseFont = Btn.Label.Len() > 1 ? HeaderFont : KeyFont;
				RowBox->AddSlot().AutoWidth().Padding(FMargin(c == 0 ? 0.0f : 5.0f, 0.0f, 0.0f, 0.0f))
				[
					SNew(SBox).WidthOverride(64.0f).HeightOverride(52.0f)
					[
						SAssignNew(Btn.Widget, SBorder)
						.Visibility(EVisibility::HitTestInvisible)
						.BorderImage(White)
						.BorderBackgroundColor(RestingBorderColor(Btn))
						.Padding(1.5f)
						[
							SNew(SBorder)
							.BorderImage(White)
							.BorderBackgroundColor(FLinearColor(0.03f, 0.03f, 0.03f, 0.90f))
							.HAlign(HAlign_Center).VAlign(VAlign_Center)
							[
								SNew(STextBlock)
								.Text_Lambda([BtnKey = Btn.Key, BtnLabel = Btn.Label]()
								{
									if (BtnKey == EKeys::Subtract) { return FText::FromString(VotvMobText(TEXT("СБР"), TEXT("CLR"))); }
									if (BtnKey == EKeys::Add) { return FText::FromString(VotvMobText(TEXT("ОК"), TEXT("OK"))); }
									return FText::FromString(BtnLabel);
								})
								.Font(UseFont)
								.ColorAndOpacity(Btn.bAccent
									? FLinearColor(0.55f, 1.0f, 0.65f, 1.0f)
									: FLinearColor(0.95f, 0.89f, 0.72f, 1.0f))
							]
						]
					]
				];
			}
			Rows->AddSlot().AutoHeight().Padding(FMargin(0.0f, r == 0 ? 0.0f : 5.0f, 0.0f, 0.0f))
			[
				RowBox
			];
		}

		SAssignNew(Overlay, SConstraintCanvas).Visibility(EVisibility::Collapsed);
		Overlay->AddSlot()
			.Anchors(FAnchors(0.84f, 0.56f))
			.Alignment(FVector2D(0.5f, 0.5f))
			.AutoSize(true)
			[
				SNew(SDPIScaler)
				.DPIScale_Lambda([this]() { return CurrentScale; })
				[
					SAssignNew(ContainerBorder, SBorder)
					.Visibility(EVisibility::HitTestInvisible)
					.BorderImage(White)
					.BorderBackgroundColor(FLinearColor(0.84f, 0.78f, 0.59f, 0.85f))
					.Padding(2.0f)
					[
						SNew(SBorder)
						.BorderImage(White)
						.BorderBackgroundColor_Lambda([this]() { return FLinearColor(0.02f, 0.02f, 0.02f, FMath::Clamp(CurrentOpacity + 0.10f, 0.55f, 0.95f)); })
						.Padding(FMargin(8.0f))
						[
							Rows
						]
					]
				]
			];

		Viewport->AddViewportWidgetContent(Overlay.ToSharedRef(), 160);
		OverlayViewport = Viewport;
	}

	TArray<FPinpadButton> Buttons;
	TMap<uint64, int32> Pointers;
	TArray<FKey> QueuedKeys;
	int32 QueueHead = 0;
	FKey PressedKey;
	TWeakObjectPtr<AActor> ActiveLock;
	TWeakObjectPtr<UGameViewportClient> OverlayViewport;
	TSharedPtr<SConstraintCanvas> Overlay;
	TSharedPtr<SBorder> ContainerBorder;
	TSharedPtr<STextBlock> DisplayText;
	float CurrentScale = 1.0f;
	float CurrentOpacity = 0.8f;
	double LastScanTime = -10.0;
	bool bOverlayVisible = false;
};
