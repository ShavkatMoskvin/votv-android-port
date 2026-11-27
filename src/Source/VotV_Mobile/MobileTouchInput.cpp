#include "MobileTouchInput.h"
#include "MobileLocalization.h"
#include "MobilePerformanceProbe.h"
#include "VotV_Mobile.h"
#include "MobileTouchIcons.h"
#include "MobileVirtualJoystick.h"
#include "MobileTerminalKeyboard.h"
#include "MobileTelescopeOverlay.h"
#include "MobilePinpadOverlay.h"
#include "MobileSettingsHook.h"

#include "Components/Button.h"
#include "Components/NativeWidgetHost.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/TouchInterface.h"
#include "Input/Events.h"
#include "Misc/CoreDelegates.h"
#include "Misc/App.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SViewport.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SDPIScaler.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Styling/CoreStyle.h"

DEFINE_LOG_CATEGORY_STATIC(LogVotVTouch, Log, All);

FMobileTouchInput::FMobileTouchInput()
{
	auto AddAction = [this](const TCHAR* RuLabel, const TCHAR* EnLabel, const TCHAR* RuKeyLabel, const TCHAR* EnKeyLabel, const FKey& Key, float X, float Y, bool bAllowInUI = false, FVector2D CustomSize = FVector2D(74, 72), bool bExtra = false)
	{
		FActionButton Button;
		Button.Label = RuLabel;
		Button.EnLabel = EnLabel;
		Button.KeyLabel = RuKeyLabel;
		Button.EnKeyLabel = EnKeyLabel;
		Button.Key = Key;
		Button.LayoutName = Key.ToString();
		Button.Anchor = FVector2D(X, Y);
		Button.DefaultAnchor = Button.Anchor;
		Button.Size = CustomSize;
		Button.bAllowInUI = bAllowInUI;
		Button.bExtra = bExtra;
		Button.bWheel = Key == EKeys::MouseScrollUp || Key == EKeys::MouseScrollDown;
		ActionButtons.Add(MoveTemp(Button));
	};
	// Exact original DefaultInput.ini bindings; clean non-overlapping v5 tactile HUD layout.
	// Primary right-hand action cluster
	AddAction(TEXT("ВЗАИМ"), TEXT("USE"), TEXT("E"), TEXT("E"), EKeys::E, 0.935f, 0.56f, false, FVector2D(78, 76));
	AddAction(TEXT("ПРЫЖ"), TEXT("JMP"), TEXT("Spc"), TEXT("Spc"), EKeys::SpaceBar, 0.855f, 0.72f, false, FVector2D(74, 72));
	AddAction(TEXT("ПРИС"), TEXT("CRCH"), TEXT("Ctrl"), TEXT("Ctrl"), EKeys::LeftControl, 0.935f, 0.72f, false, FVector2D(74, 72));
	AddAction(TEXT(""), TEXT(""), TEXT("ЛКМ"), TEXT("LMB"), EKeys::LeftMouseButton, 0.775f, 0.56f, false, FVector2D(74, 72));
	AddAction(TEXT("РУКА"), TEXT("HOLD"), TEXT("R"), TEXT("R"), EKeys::R, 0.775f, 0.72f, false, FVector2D(74, 72));
	AddAction(TEXT(""), TEXT(""), TEXT("ПКМ"), TEXT("RMB"), EKeys::RightMouseButton, 0.855f, 0.56f, false, FVector2D(74, 72));
	AddAction(TEXT(""), TEXT(""), TEXT("+"), TEXT("+"), EKeys::MouseScrollUp, 0.705f, 0.575f, true, FVector2D(54, 54));
	AddAction(TEXT(""), TEXT(""), TEXT("−"), TEXT("−"), EKeys::MouseScrollDown, 0.705f, 0.715f, true, FVector2D(54, 54));
	AddAction(TEXT("БЕГ"), TEXT("RUN"), TEXT("Shift"), TEXT("Shift"), EKeys::LeftShift, 0.895f, 0.875f, false, FVector2D(156, 50));
	ActionButtons.Last().LayoutName = TEXT("ShiftRight");

	// Top-right utility bar (positioned cleanly below top-right FPS readout & hotbar)
	AddAction(TEXT("СОХР"), TEXT("SAVE"), TEXT("F5"), TEXT("F5"), EKeys::F5, 0.635f, 0.135f, false, FVector2D(60, 54));
	AddAction(TEXT("ИНВ"), TEXT("INV"), TEXT("Tab"), TEXT("Tab"), EKeys::Tab, 0.700f, 0.135f, true, FVector2D(60, 54));
	AddAction(TEXT("СВЕТ"), TEXT("LGT"), TEXT("F"), TEXT("F"), EKeys::F, 0.765f, 0.135f, false, FVector2D(60, 54));
	AddAction(TEXT("ЗУМ"), TEXT("ZOOM"), TEXT("X"), TEXT("X"), EKeys::X, 0.830f, 0.135f, false, FVector2D(60, 54));
	AddAction(TEXT("КЛАВ"), TEXT("KBD"), TEXT("ABC"), TEXT("ABC"), EKeys::Virtual_Accept, 0.895f, 0.135f, true, FVector2D(60, 54));
	AddAction(TEXT("МЕНЮ"), TEXT("MENU"), TEXT("Esc"), TEXT("Esc"), EKeys::Escape, 0.958f, 0.135f, true, FVector2D(60, 54));

	// Optional extra bindings row (compact top-center-left strip when enabled)
	AddAction(TEXT(""), TEXT(""), TEXT("Alt"), TEXT("Alt"), EKeys::LeftAlt, 0.31f, 0.135f, false, FVector2D(54, 52), true);
	AddAction(TEXT(""), TEXT(""), TEXT("Q"), TEXT("Q"), EKeys::Q, 0.37f, 0.135f, false, FVector2D(54, 52), true);
	AddAction(TEXT(""), TEXT(""), TEXT("C"), TEXT("C"), EKeys::C, 0.43f, 0.135f, false, FVector2D(54, 52), true);
	AddAction(TEXT(""), TEXT(""), TEXT("СКМ"), TEXT("MMB"), EKeys::MiddleMouseButton, 0.49f, 0.135f, false, FVector2D(54, 52), true);
	AddAction(TEXT(""), TEXT(""), TEXT("Ввод"), TEXT("Ent"), EKeys::Enter, 0.55f, 0.135f, false, FVector2D(56, 52), true);

	DeactivateHandle = FCoreDelegates::ApplicationWillDeactivateDelegate.AddRaw(this, &FMobileTouchInput::Suspend);
	BackgroundHandle = FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddRaw(this, &FMobileTouchInput::Suspend);
	ReactivateHandle = FCoreDelegates::ApplicationHasReactivatedDelegate.AddRaw(this, &FMobileTouchInput::Resume);
	ForegroundHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddRaw(this, &FMobileTouchInput::Resume);
}

FMobileTouchInput::~FMobileTouchInput()
{
	*AliveFlag = false;
	if (!GExitPurge)
	{
		if (HookedApplyButton.IsValid() && GameApplyHook.IsValid())
		{
			HookedApplyButton->OnClicked.RemoveDynamic(GameApplyHook.Get(), &UVotVMobileSettingsHook::HandleClicked);
		}
		if (GameApplyHook.IsValid())
		{
			GameApplyHook->OnClickedCallback = nullptr;
		}
		if (NativeSettingsHost.IsValid())
		{
			NativeSettingsHost->SetContent(SNullWidget::NullWidget);
		}
		if (NativeGraphicsHost.IsValid())
		{
			NativeGraphicsHost->SetContent(SNullWidget::NullWidget);
		}
	}
	HookedApplyButton.Reset();
	NativeSettingsHost.Reset();
	NativeGraphicsHost.Reset();
	NativeSettingsOwner.Reset();
	GameApplyHook.Reset();
	RestoreInterfaceScale();
	if (TerminalKeyboard.IsValid()) { TerminalKeyboard->Close(); }
	if (TelescopeOverlay.IsValid())
	{
		TelescopeOverlay->Reset();
		TelescopeOverlay->RemoveOverlay();
	}
	if (PinpadOverlay.IsValid())
	{
		PinpadOverlay->Reset(Controller.Get());
		PinpadOverlay->RemoveOverlay();
	}
	ResetInput();
	RemoveActionOverlay();
	FCoreDelegates::ApplicationWillDeactivateDelegate.Remove(DeactivateHandle);
	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(BackgroundHandle);
	FCoreDelegates::ApplicationHasReactivatedDelegate.Remove(ReactivateHandle);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(ForegroundHandle);
}

APlayerController* FMobileTouchInput::FindController() const
{
	if (GEngine)
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (World && World->IsGameWorld())
			{
				APlayerController* PC = World->GetFirstPlayerController();
				if (IsValid(PC) && PC->IsLocalController())
				{
					return PC;
				}
			}
		}
	}
	return nullptr;
}

bool FMobileTouchInput::IsGameplayPawn(const APlayerController* PC, const APawn* CurrentPawn) const
{
	// Vehicles/special gameplay pawns (ATV_C, playerSleepingPawn_C, kerfusPawn_C, minigame pawns)
	// inherit from APawn rather than ACharacter; only menu/preload SpectatorPawn (ADefaultPawn) is non-gameplay.
	if (!IsValid(PC) || !IsValid(CurrentPawn) || CurrentPawn->IsA<ADefaultPawn>())
	{
		return false;
	}
	const UWorld* World = PC->GetWorld();
	if (!World || !World->IsGameWorld())
	{
		return false;
	}
	const FString WorldName = World->GetOutermost()->GetName();
	return !WorldName.Equals(TEXT("/Game/menu"), ESearchCase::IgnoreCase)
		&& !WorldName.Equals(TEXT("/Game/maps/preLoad"), ESearchCase::IgnoreCase);
}

bool FMobileTouchInput::CanControl(APlayerController* PC) const
{
	return !bSuspended && IsValid(PC) && !PC->IsPaused() && !PC->bShowMouseCursor
		&& !bEditingLayout
		&& !VotVMobileInputGuard::IsCoopOverlayOpen()
		&& !VotVMobileInputGuard::IsCoopPauseMenuOpen()
		&& IsGameplayPawn(PC, PC->GetPawn());
}

void FMobileTouchInput::SetKey(APlayerController* PC, const FKey& Key, bool bDown, bool& bPrevious)
{
	if (bDown != bPrevious)
	{
		if (IsValid(PC))
		{
			VotVMobileInputGuard::SanitizeControllerInput(PC);
			PC->InputKey(Key, bDown ? IE_Pressed : IE_Released, bDown ? 1.0f : 0.0f, false);
		}
		bPrevious = bDown;
	}
}

void FMobileTouchInput::SyncSprintKey(APlayerController* PC)
{
	const bool bButtonSprint = ActionButtons.ContainsByPredicate([](const FActionButton& B)
	{
		return B.Key == EKeys::LeftShift && B.bDown;
	});
	SetKey(PC, EKeys::LeftShift, bButtonSprint || bJoystickSprinting, bSprintKeyDown);
}

void FMobileTouchInput::ResetInput(bool bKeepInterface)
{
	if (!bKeepInterface) { CancelInterfaceTouch(); }
	APlayerController* PC = Controller.Get();
	for (int32 Index = 0; Index < ActionButtons.Num(); ++Index)
	{
		if (!bKeepInterface || !ActionButtons[Index].bAllowInUI) { SetActionKey(PC, Index, false); }
	}
	for (auto It = ActionPointers.CreateIterator(); It; ++It)
	{
		if (!bKeepInterface || !ActionButtons[It.Value()].bAllowInUI) { It.RemoveCurrent(); }
	}
	if (IsValid(PC))
	{
		for (const auto& Pair : HotbarPointers) { PC->InputKey(Pair.Value, IE_Released, 0.0f, false); }
	}
	HotbarPointers.Empty();
	SetKey(PC, EKeys::W, false, bForward);
	SetKey(PC, EKeys::S, false, bBack);
	SetKey(PC, EKeys::A, false, bLeft);
	SetKey(PC, EKeys::D, false, bRight);
	bJoystickSprinting = false;
	SyncSprintKey(PC);
	MoveAxes = FVector2D::ZeroVector;
	PendingLook = FVector2D::ZeroVector;
	LookPointer = INDEX_NONE;
	LookUser = INDEX_NONE;
	MovePointer = INDEX_NONE;
	MoveUser = INDEX_NONE;
	bDraggingJoystick = false;
	JoystickDragPointer = INDEX_NONE;
	JoystickDragUser = INDEX_NONE;
	ActiveJoystickAnchor = JoystickAnchor;
	UpdateJoystickVisualSlot();
}

void FMobileTouchInput::Suspend()
{
	SaveSettings();
	bSuspended = true;
	if (TerminalKeyboard.IsValid()) { TerminalKeyboard->Close(); }
	if (TelescopeOverlay.IsValid()) { TelescopeOverlay->Reset(); }
	if (PinpadOverlay.IsValid()) { PinpadOverlay->Reset(Controller.Get()); }
	ResetInput();
}

void FMobileTouchInput::Resume()
{
	if (TelescopeOverlay.IsValid()) { TelescopeOverlay->Reset(); }
	if (PinpadOverlay.IsValid()) { PinpadOverlay->Reset(Controller.Get()); }
	ResetInput();
	bSuspended = false;
}

void FMobileTouchInput::RemoveActionOverlay()
{
	if (ActionOverlay.IsValid() && ActionViewport.IsValid())
	{
		ActionViewport->RemoveViewportWidgetContent(ActionOverlay.ToSharedRef());
	}
	if (TelescopeOverlay.IsValid()) { TelescopeOverlay->RemoveOverlay(); }
	if (PinpadOverlay.IsValid()) { PinpadOverlay->RemoveOverlay(); }
	ActionOverlay.Reset();
	ActionViewport.Reset();
	JoystickWidget.Reset();
	JoystickSlot = nullptr;
	LayoutBannerWidget.Reset();
	LayoutDoneButton.Reset();
	LayoutResetButton.Reset();
	for (FActionButton& Button : ActionButtons) { Button.Widget.Reset(); Button.Slot = nullptr; }
}

float FMobileTouchInput::GetJoystickDiameter() const
{
	return FMath::Clamp(172.0f * MovementScale * GetEffectiveTouchButtonScale(), 92.0f, 320.0f);
}

void FMobileTouchInput::UpdateJoystickVisualSlot()
{
	if (!JoystickSlot) { return; }
	const FVector2D DrawAnchor = (bJoystickFloating && MovePointer != INDEX_NONE && !bEditingLayout)
		? ActiveJoystickAnchor
		: JoystickAnchor;
	const float Diameter = GetJoystickDiameter();
	JoystickSlot->Anchors(FAnchors(DrawAnchor.X, DrawAnchor.Y));
	JoystickSlot->Offset(FMargin(0.0f, 0.0f, Diameter, Diameter));
	if (JoystickWidget.IsValid())
	{
		JoystickWidget->Invalidate(EInvalidateWidgetReason::Layout);
	}
}

FLinearColor FMobileTouchInput::GetActionBorderColor(const FActionButton& Button) const
{
	if (Button.bDown)
	{
		return FLinearColor(1.0f, 0.65f, 0.15f, 1.0f);
	}
	const float BorderAlpha = FMath::Max(0.3f, ButtonOpacity);
	return Button.Key == EKeys::E
		? FLinearColor(1.0f, 0.64f, 0.08f, BorderAlpha)
		: FLinearColor(0.84f, 0.78f, 0.59f, BorderAlpha);
}

void FMobileTouchInput::UpdateActionOverlay(APlayerController* PC)
{
	LoadSettings();
	UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr;
	if (ActionViewport.Get() != Viewport) { RemoveActionOverlay(); }
	if (!ActionOverlay.IsValid() && Viewport)
	{
		UObject* PixelFont = LoadObject<UObject>(nullptr, TEXT("/Game/main/fonts/font_terminal.font_terminal"));
		const FSlateFontInfo KeyFont = PixelFont ? FSlateFontInfo(PixelFont, 11) : FCoreStyle::GetDefaultFontStyle("Bold", 10);
		const FSlateFontInfo ActionFont = PixelFont ? FSlateFontInfo(PixelFont, 10) : FCoreStyle::GetDefaultFontStyle("Bold", 9);
		const FSlateFontInfo JoyFont = PixelFont ? FSlateFontInfo(PixelFont, 11) : FCoreStyle::GetDefaultFontStyle("Bold", 10);
		SAssignNew(ActionOverlay, SConstraintCanvas).Visibility(EVisibility::SelfHitTestInvisible);
		const float EffectiveButtonScale = GetEffectiveTouchButtonScale();
		const TSharedRef<FButtonStyle> DoneBtnStyle = SettingsButtonStyle;
		const TSharedRef<bool> Alive = AliveFlag;

		// Native customizable VotV virtual thumbstick (replaces UE4 DefaultVirtualJoysticks).
		{
			const float JoyDiam = GetJoystickDiameter();
			SConstraintCanvas::FSlot& JSlot = ActionOverlay->AddSlot()
				.Anchors(FAnchors(JoystickAnchor.X, JoystickAnchor.Y))
				.Alignment(FVector2D(0.5f, 0.5f))
				.Offset(FMargin(0.0f, 0.0f, JoyDiam, JoyDiam))
				[
					SAssignNew(JoystickWidget, SMobileVirtualJoystick)
					.ThumbOffset_Lambda([this, Alive]() { return *Alive ? MoveAxes : FVector2D::ZeroVector; })
					.IsActive_Lambda([this, Alive]() { return *Alive && MovePointer != INDEX_NONE; })
					.IsSprinting_Lambda([this, Alive]() { return *Alive && bJoystickSprinting; })
					.AutoSprintEnabled_Lambda([this, Alive]() { return *Alive && bJoystickAutoSprint; })
					.IsFloating_Lambda([this, Alive]() { return *Alive && bJoystickFloating; })
					.IsEditing_Lambda([this, Alive]() { return *Alive && bEditingLayout; })
					.Opacity_Lambda([this, Alive]() { return *Alive ? JoystickOpacity : 0.65f; })
					.Font(JoyFont)
				];
			JoystickSlot = &JSlot;
		}

		for (FActionButton& Button : ActionButtons)
		{
			const bool bHasLabel = !Button.Label.IsEmpty() || !Button.EnLabel.IsEmpty();
			const bool bWideBar = Button.Size.X > Button.Size.Y * 1.5f;
			const FString RuLabel = Button.Label;
			const FString EnLabel = Button.EnLabel;
			const FString RuKeyLabel = Button.KeyLabel;
			const FString EnKeyLabel = Button.EnKeyLabel;
			TSharedRef<SWidget> InnerContent = bWideBar
				? StaticCastSharedRef<SWidget>(
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
					[
						SNew(SBox).WidthOverride(28).HeightOverride(26)[SNew(SMobileTouchIcon).Key(Button.Key)]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 5, 0)
					[
						SNew(STextBlock)
						.Text_Lambda([Alive, RuLabel, EnLabel]() { return *Alive ? FText::FromString(VotvMobText(*RuLabel, *EnLabel)) : FText::GetEmpty(); })
						.Font(ActionFont)
						.ColorAndOpacity(FLinearColor(0.88f, 0.82f, 0.63f))
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.84f, 0.78f, 0.59f, 0.85f)).Padding(1)
						[
							SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.03f, 0.03f, 0.025f)).Padding(FMargin(4, 1))
							[
								SNew(STextBlock)
								.Text_Lambda([Alive, RuKeyLabel, EnKeyLabel]() { return *Alive ? FText::FromString(VotvMobText(*RuKeyLabel, *EnKeyLabel)) : FText::GetEmpty(); })
								.Font(KeyFont)
								.ColorAndOpacity(FLinearColor(0.95f, 0.89f, 0.72f))
							]
						]
					])
				: StaticCastSharedRef<SWidget>(
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().FillHeight(1.0f).HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(0, 1, 0, 1)
					[
						SNew(SMobileTouchIcon).Key(Button.Key)
					]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 1)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, bHasLabel ? 3 : 0, 0)
						[
							SNew(STextBlock)
							.Text_Lambda([Alive, RuLabel, EnLabel]() { return *Alive ? FText::FromString(VotvMobText(*RuLabel, *EnLabel)) : FText::GetEmpty(); })
							.Font(ActionFont)
							.Visibility(bHasLabel ? EVisibility::HitTestInvisible : EVisibility::Collapsed)
							.ColorAndOpacity(Button.Key == EKeys::E ? FLinearColor(1.0f, 0.65f, 0.08f) : FLinearColor(0.84f, 0.78f, 0.59f))
						]
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
						[
							SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.84f, 0.78f, 0.59f, 0.78f)).Padding(1)
							[
								SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.025f, 0.025f, 0.02f)).Padding(FMargin(3, 0))
								[
									SNew(STextBlock)
									.Text_Lambda([Alive, RuKeyLabel, EnKeyLabel]() { return *Alive ? FText::FromString(VotvMobText(*RuKeyLabel, *EnKeyLabel)) : FText::GetEmpty(); })
									.Font(KeyFont)
									.ColorAndOpacity(FLinearColor(0.95f, 0.88f, 0.70f))
								]
							]
						]
					]);

			SConstraintCanvas::FSlot& Slot = ActionOverlay->AddSlot()
				.Anchors(FAnchors(Button.Anchor.X, Button.Anchor.Y))
				.Alignment(FVector2D(0.5f, 0.5f)).Offset(FMargin(0, 0, Button.Size.X * EffectiveButtonScale, Button.Size.Y * EffectiveButtonScale))
				[
					SAssignNew(Button.Widget, SBorder)
						.Clipping(EWidgetClipping::ClipToBounds)
						.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
						.BorderBackgroundColor(GetActionBorderColor(Button)).Padding(1.5f)
					.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
					[
						SNew(SDPIScaler)
						.DPIScale_Lambda([this, Alive]() { return *Alive ? FMath::Clamp(GetEffectiveTouchButtonScale(), 0.4f, 2.5f) : 1.0f; })
						[
							SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
							.BorderBackgroundColor_Lambda([this, Alive]() { return FLinearColor(0.02f, 0.022f, 0.02f, *Alive ? ButtonOpacity : 0.56f); })
							.Padding(FMargin(3, 2)).HAlign(HAlign_Center).VAlign(VAlign_Center)
							[
								InnerContent
							]
						]
					]
				];
			Button.Slot = &Slot;
		}
		ActionOverlay->AddSlot().Anchors(FAnchors(0.5f, 0.075f)).Alignment(FVector2D(0.5f, 0.5f)).AutoSize(true)
		[
			SAssignNew(LayoutBannerWidget, SBorder)
			.Visibility(EVisibility::Collapsed)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(1.0f, 0.52f, 0.06f, 0.95f))
			.Padding(2.0f)
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor(FLinearColor(0.06f, 0.06f, 0.06f, 0.94f))
				.Padding(FMargin(14.0f, 7.0f))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 14, 0)
					[
						SNew(STextBlock)
						.Text_Lambda([Alive]() { return *Alive ? FText::FromString(VotvMobText(TEXT("Перетащите кнопки или джойстик"), TEXT("Drag buttons or joystick"))) : FText::GetEmpty(); })
						.Font_Lambda([this, Alive]() { return *Alive ? SettingsFont : FCoreStyle::GetDefaultFontStyle("Bold", 12); })
						.ColorAndOpacity(FLinearColor(0.95f, 0.88f, 0.70f, 1.0f))
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
					[
						SAssignNew(LayoutResetButton, SButton).IsFocusable(false).ButtonStyle(&(*DoneBtnStyle))
						.ContentPadding(FMargin(12, 4))
						.OnClicked_Lambda([this, Alive, DoneBtnStyle]() { if (*Alive) { ResetSettings(); } return FReply::Handled(); })
						[
							SNew(STextBlock).Text_Lambda([Alive]() { return *Alive ? FText::FromString(VotvMobText(TEXT("Сброс"), TEXT("Reset"))) : FText::GetEmpty(); })
							.Font_Lambda([this, Alive]() { return *Alive ? SettingsButtonFont : FCoreStyle::GetDefaultFontStyle("Bold", 12); })
							.ColorAndOpacity_Lambda([this, Alive]() { return *Alive ? SettingsButtonTextColor : FSlateColor(FLinearColor::White); })
						]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SAssignNew(LayoutDoneButton, SButton).IsFocusable(false).ButtonStyle(&(*DoneBtnStyle))
						.ContentPadding(FMargin(16, 4))
						.OnClicked_Lambda([this, Alive, DoneBtnStyle]() { if (*Alive) { FinishLayoutEditing(); } return FReply::Handled(); })
						[
							SNew(STextBlock).Text_Lambda([Alive]() { return *Alive ? FText::FromString(VotvMobText(TEXT("Готово"), TEXT("Done"))) : FText::GetEmpty(); })
							.Font_Lambda([this, Alive]() { return *Alive ? SettingsButtonFont : FCoreStyle::GetDefaultFontStyle("Bold", 12); })
							.ColorAndOpacity_Lambda([this, Alive]() { return *Alive ? SettingsButtonTextColor : FSlateColor(FLinearColor::White); })
						]
					]
				]
			]
		];
		ApplyButtonLayout();
		Viewport->AddViewportWidgetContent(ActionOverlay.ToSharedRef(), 150);
		ActionViewport = Viewport;
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_ACTION_OVERLAY: %d original-key buttons + custom VotV joystick installed"), ActionButtons.Num());
	}
	const bool bTelescopeActive = TelescopeOverlay.IsValid() && TelescopeOverlay->IsActive();
	const bool bPinpadActive = PinpadOverlay.IsValid() && PinpadOverlay->IsActive();
	bool bSettingsVisible = IsMobileSettingsPanelVisible();
	if (UUserWidget* SettingsOwner = NativeSettingsOwner.Get())
	{
		if (SettingsOwner->IsVisible() && (SettingsOwner->IsInViewport() || SettingsOwner->GetParent()) &&
			SettingsOwner->GetCachedGeometry().GetLocalSize().X > 10.0f)
		{
			bSettingsVisible = true;
		}
	}
	const bool bHideNonEscInUI = bSettingsVisible
		|| VotVMobileInputGuard::IsCoopPauseMenuOpen()
		|| VotVMobileInputGuard::IsCoopOverlayOpen()
		|| (IsValid(PC) && PC->IsPaused());
	const bool bGamePawn = !bSuspended && FSlateApplication::Get().IsActive()
		&& IsGameplayPawn(PC, IsValid(PC) ? PC->GetPawn() : nullptr);
	const bool bCanControl = CanControl(PC);
	const bool bCanUseWheel = bCanControl || IsInterfaceTouchMode(PC);
	if (LayoutBannerWidget.IsValid()) { LayoutBannerWidget->SetVisibility(bEditingLayout ? EVisibility::Visible : EVisibility::Collapsed); }
	if (JoystickWidget.IsValid())
	{
		const bool bShowJoystick = (!bTelescopeActive || bEditingLayout)
			&& (!bPinpadActive || bEditingLayout)
			&& (bGamePawn || bEditingLayout)
			&& (bCanControl || bEditingLayout);
		JoystickWidget->SetVisibility(bShowJoystick ? EVisibility::HitTestInvisible : EVisibility::Collapsed);
		if (MovePointer == INDEX_NONE && !bDraggingJoystick)
		{
			ActiveJoystickAnchor = JoystickAnchor;
		}
		UpdateJoystickVisualSlot();
	}
	for (FActionButton& Button : ActionButtons)
	{
		if (Button.Widget.IsValid())
		{
			const bool bAllowedExtra = (!Button.bExtra || bShowExtraActions) &&
				(!Button.bWheel || bCanUseWheel);
			const bool bHiddenByPinpad = bPinpadActive && (Button.Key == EKeys::Virtual_Accept || (!Button.bAllowInUI && Button.Anchor.X >= 0.65f));
			const bool bAllowThisInUI = Button.bAllowInUI && (!bHideNonEscInUI || Button.Key == EKeys::Escape);
			Button.Widget->SetVisibility(bAllowedExtra && (!bTelescopeActive || bEditingLayout) && (!bHiddenByPinpad || bEditingLayout) && (bGamePawn || bEditingLayout) && (bCanControl || bEditingLayout || bAllowThisInUI)
				? EVisibility::HitTestInvisible : EVisibility::Collapsed);
		}
	}
}

void FMobileTouchInput::SetActionKey(APlayerController* PC, int32 Index, bool bDown)
{
	FActionButton& Button = ActionButtons[Index];
	const bool bChanged = Button.bDown != bDown;
	if (Button.bWheel)
	{
		Button.bDown = bDown;
		if (bChanged && bDown) { PulseWheel(PC, Button.Key); Button.RepeatRemaining = 0.35f; }
	}
	else if (Button.Key == EKeys::Virtual_Accept)
	{
		Button.bDown = bDown;
		if (bChanged && bDown)
		{
			if (!TerminalKeyboard.IsValid()) { TerminalKeyboard = MakeShared<FMobileTerminalKeyboard>(); }
			TerminalKeyboard->Show(PC);
		}
	}
	else if (Button.Key == EKeys::LeftShift)
	{
		Button.bDown = bDown;
		SyncSprintKey(PC);
	}
	else if (Button.Key == EKeys::Escape)
	{
		if (bChanged && bDown)
		{
			if (IsValid(PC) && !PC->IsPaused() && VotVMobileInputGuard::IsCoopPauseMenuOpen() &&
				VotVMobileInputGuard::TryCloseCoopPauseMenu())
			{
				bEscClosedCoopPause = true;
				Button.bDown = true;
			}
			else
			{
				bEscClosedCoopPause = false;
				SetKey(PC, Button.Key, true, Button.bDown);
			}
		}
		else if (bChanged && !bDown)
		{
			if (bEscClosedCoopPause)
			{
				bEscClosedCoopPause = false;
				Button.bDown = false;
			}
			else
			{
				SetKey(PC, Button.Key, false, Button.bDown);
			}
		}
	}
	else { SetKey(PC, Button.Key, bDown, Button.bDown); }
	if (bChanged && Button.Widget.IsValid())
	{
		Button.Widget->SetBorderBackgroundColor(GetActionBorderColor(Button));
	}
	if (bChanged && bDown)
	{
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_ACTION_FORWARDED: key=%s pawn=%s"),
			*Button.Key.ToString(), *GetPathNameSafe(PC ? PC->GetPawn() : nullptr));
	}
}

bool FMobileTouchInput::IsInterfaceTouchMode(APlayerController* PC) const
{
	if (UUserWidget* SettingsOwner = NativeSettingsOwner.Get())
	{
		if (SettingsOwner->IsVisible() && (SettingsOwner->IsInViewport() || SettingsOwner->GetParent()) &&
			SettingsOwner->GetCachedGeometry().GetLocalSize().X > 10) { return false; }
	}
	return !bSuspended && !bEditingLayout && IsValid(PC) && !PC->IsPaused() && PC->bShowMouseCursor
		&& !VotVMobileInputGuard::IsCoopOverlayOpen()
		&& !VotVMobileInputGuard::IsCoopPauseMenuOpen()
		&& IsGameplayPawn(PC, PC->GetPawn()) && !IsMobileSettingsPanelVisible()
		&& !(TelescopeOverlay.IsValid() && TelescopeOverlay->IsActive())
		&& !(PinpadOverlay.IsValid() && PinpadOverlay->IsActive());
}

bool FMobileTouchInput::HandleInterfaceTouchDown(APlayerController* PC, const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent() || !IsInterfaceTouchMode(PC)) { return false; }
	if (InterfacePointer != INDEX_NONE)
	{
		SuppressedInterfacePointers.Add((uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex()));
		return true;
	}
	InterfacePointer = Event.GetPointerIndex(); InterfaceUser = Event.GetUserIndex();
	InterfaceOwner = PC; InterfaceViewTarget = PC->GetViewTarget();
	// A click-enabled alternate view target is a world panel. Its original PC
	// bindings/component click trace own the gesture. Other UI uses Slate only.
	bInterfaceWorldRoute = PC->bEnableClickEvents && PC->GetViewTarget() && PC->GetViewTarget() != PC->GetPawn();
	LastInterfaceCursor = Event.GetScreenSpacePosition();
	InterfaceEvents.Add({EInterfaceEvent::Down, LastInterfaceCursor, PC, bInterfaceWorldRoute, 0});
	return true;
}

bool FMobileTouchInput::HandleInterfaceTouchMove(const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent()) { return false; }
	const uint64 Id = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	if (SuppressedInterfacePointers.Contains(Id)) { return true; }
	if (Event.GetPointerIndex() != InterfacePointer || Event.GetUserIndex() != InterfaceUser) { return false; }
	LastInterfaceCursor = Event.GetScreenSpacePosition();
	if (InterfaceEvents.Num() && InterfaceEvents.Last().Type == EInterfaceEvent::Move)
	{
		InterfaceEvents.Last().Position = LastInterfaceCursor;
	}
	else { InterfaceEvents.Add({EInterfaceEvent::Move, LastInterfaceCursor, InterfaceOwner, bInterfaceWorldRoute, 0}); }
	return true;
}

bool FMobileTouchInput::HandleInterfaceTouchUp(const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent()) { return false; }
	const uint64 Id = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	if (SuppressedInterfacePointers.Remove(Id)) { return true; }
	if (Event.GetPointerIndex() != InterfacePointer || Event.GetUserIndex() != InterfaceUser) { return false; }
	LastInterfaceCursor = Event.GetScreenSpacePosition();
	InterfaceEvents.Add({EInterfaceEvent::Up, LastInterfaceCursor, InterfaceOwner, bInterfaceWorldRoute, 0});
	InterfacePointer = InterfaceUser = INDEX_NONE;
	return true;
}

void FMobileTouchInput::CancelInterfaceTouch()
{
	InterfaceEvents.Reset();
	SuppressedInterfacePointers.Reset();
	InterfacePointer = InterfaceUser = INDEX_NONE;
	if (bInterfaceButtonDown)
	{
		InterfaceEvents.Add({EInterfaceEvent::Cancel, DispatchedInterfaceCursor, DispatchedInterfaceOwner, bDispatchedWorldRoute, 0});
	}
}

void FMobileTouchInput::FlushInterfaceEvents(FSlateApplication& SlateApp)
{
	// Called from preprocessor Tick, outside a pointer dispatch. Never route a
	// nested pointer-up from HandleMouseButtonUpEvent (FEventRouter path lifetime).
	TArray<FInterfaceEvent> Events;
	Swap(Events, InterfaceEvents);
	TGuardValue<bool> Guard(bDispatchingInterfaceEvent, true);
	for (const FInterfaceEvent& Event : Events)
	{
		APlayerController* PC = Event.Owner.Get();
		const bool bUp = Event.Type == EInterfaceEvent::Up || Event.Type == EInterfaceEvent::Cancel;
		if (Event.Type == EInterfaceEvent::Down)
		{
			bInterfaceButtonDown = true;
			bDispatchedWorldRoute = Event.bWorld; DispatchedInterfaceOwner = PC;
		}
		if (Event.bWorld && Event.Type != EInterfaceEvent::Wheel)
		{
			if (IsValid(PC))
			{
				UpdateUICursorPosition(PC, Event.Position);
				if (Event.Type == EInterfaceEvent::Down || bUp)
				{
					PC->InputKey(EKeys::LeftMouseButton, bUp ? IE_Released : IE_Pressed, bUp ? 0.f : 1.f, false);
				}
			}
		}
		else
		{
			const FVector2D Position = Event.Type == EInterfaceEvent::Cancel ? FVector2D(-10000, -10000) : Event.Position;
			if (IsValid(PC)) { UpdateUICursorPosition(PC, Position); }
			// FPointerEvent retains a pointer to this set; a BP can copy the event.
			// Keep the set alive with the input adapter rather than on this stack.
			InterfacePressedButtons.Reset();
			if (bInterfaceButtonDown && !bUp) { InterfacePressedButtons.Add(EKeys::LeftMouseButton); }
			const FPointerEvent Mouse(FSlateApplication::CursorPointerIndex, Position, DispatchedInterfaceCursor,
				InterfacePressedButtons, Event.Type == EInterfaceEvent::Move || Event.Type == EInterfaceEvent::Wheel ? EKeys::Invalid : EKeys::LeftMouseButton,
				Event.WheelDelta, FModifierKeysState());
			SlateApp.SetCursorPos(Position);
			if (Event.Type == EInterfaceEvent::Down) { SlateApp.ProcessMouseButtonDownEvent(nullptr, Mouse); }
			else if (bUp) { SlateApp.ProcessMouseButtonUpEvent(Mouse); }
			else if (Event.Type == EInterfaceEvent::Move) { SlateApp.ProcessMouseMoveEvent(Mouse, true); }
			else { SlateApp.ProcessMouseWheelOrGestureEvent(Mouse, nullptr); }
		}
		DispatchedInterfaceCursor = Event.Position;
		if (bUp) { bInterfaceButtonDown = false; DispatchedInterfaceOwner.Reset(); }
	}
}

void FMobileTouchInput::PulseWheel(APlayerController* PC, const FKey& Key)
{
	if (!IsValid(PC)) { return; }
	if (IsInterfaceTouchMode(PC))
	{
		// Exactly one Slate route. Even an Unhandled BP reply may already have
		// called a delegate: do not issue a second PC wheel as a fallback.
		InterfaceEvents.Add({EInterfaceEvent::Wheel, LastInterfaceCursor, PC, false, Key == EKeys::MouseScrollUp ? 1.f : -1.f});
		return;
	}
	// Match FSceneViewport::OnMouseWheel: a discrete press/release plus wheel axis.
	PC->InputKey(Key, IE_Pressed, 1.0f, false);
	PC->InputKey(Key, IE_Released, 1.0f, false);
	PC->InputAxis(EKeys::MouseWheelAxis, Key == EKeys::MouseScrollUp ? 1.0f : -1.0f, FApp::GetDeltaTime(), 1, false);
}

bool FMobileTouchInput::HandleActionTouchDown(APlayerController* PC, const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent() || bSuspended || !IsValid(PC)) { return false; }
	for (int32 Index = 0; Index < ActionButtons.Num(); ++Index)
	{
		FActionButton& Button = ActionButtons[Index];
		if (!Button.Widget.IsValid() || Button.Widget->GetVisibility() == EVisibility::Collapsed) { continue; }
		const FGeometry& Geometry = Button.Widget->GetCachedGeometry();
		const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
		const FVector2D Size = Geometry.GetLocalSize();
		if (Size.X > 0 && Size.Y > 0 && Local.X >= 0 && Local.Y >= 0 && Local.X <= Size.X && Local.Y <= Size.Y)
		{
			const uint64 Pointer = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
			ActionPointers.Add(Pointer, Index);
			if (!bEditingLayout) { SetActionKey(PC, Index, true); }
			return true;
		}
	}
	return false;
}

bool FMobileTouchInput::HandleActionTouchUp(APlayerController* PC, const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent()) { return false; }
	const uint64 Pointer = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	int32 Index = INDEX_NONE;
	if (!ActionPointers.RemoveAndCopyValue(Pointer, Index)) { return false; }
	if (bEditingLayout) { SaveSettings(); return true; }
	if (!ActionPointers.FindKey(Index)) { SetActionKey(PC, Index, false); }
	return true;
}

void FMobileTouchInput::ConfigureLeftJoystick(APlayerController* PC)
{
	if (!IsValid(PC) || ConfiguredController.Get() == PC)
	{
		return;
	}
	ConfiguredController = PC;
	// Disable UE4's stock DefaultVirtualJoysticks completely across menus, loading screens, and gameplay;
	// movement is rendered and driven by our customizable SMobileVirtualJoystick inside ActionOverlay.
	PC->ActivateTouchInterface(nullptr);
	UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_CONFIGURED: custom VotV virtual joystick active (floating=%d deadzone=%.2f autoSprint=%d); stock UE4 joystick disabled"),
		bJoystickFloating ? 1 : 0, JoystickDeadZone, bJoystickAutoSprint ? 1 : 0);
}

bool FMobileTouchInput::HandleJoystickEditDown(const FPointerEvent& Event)
{
	if (!bEditingLayout || !Event.IsTouchEvent() || !JoystickWidget.IsValid()) { return false; }
	const FGeometry& Geometry = JoystickWidget->GetCachedGeometry();
	const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
	const FVector2D Size = Geometry.GetLocalSize();
	if (Size.X > 0.0f && Size.Y > 0.0f && Local.X >= -12.0f && Local.Y >= -12.0f && Local.X <= Size.X + 12.0f && Local.Y <= Size.Y + 12.0f)
	{
		bDraggingJoystick = true;
		JoystickDragPointer = Event.GetPointerIndex();
		JoystickDragUser = Event.GetUserIndex();
		return true;
	}
	return false;
}

bool FMobileTouchInput::HandleJoystickEditMove(const FPointerEvent& Event)
{
	if (!bDraggingJoystick || !Event.IsTouchEvent() || !ActionOverlay.IsValid()) { return false; }
	if (Event.GetPointerIndex() != JoystickDragPointer || Event.GetUserIndex() != JoystickDragUser) { return false; }
	const FGeometry& Geometry = ActionOverlay->GetCachedGeometry();
	const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
	const FVector2D Size = Geometry.GetLocalSize();
	if (Size.X > 0.0f && Size.Y > 0.0f)
	{
		const float HalfNormX = FMath::Min(0.40f, GetJoystickDiameter() * 0.45f / Size.X + 0.01f);
		const float HalfNormY = FMath::Min(0.40f, GetJoystickDiameter() * 0.45f / Size.Y + 0.01f);
		JoystickAnchor = FVector2D(
			FMath::Clamp(Local.X / Size.X, HalfNormX, 1.0f - HalfNormX),
			FMath::Clamp(Local.Y / Size.Y, HalfNormY, 1.0f - HalfNormY));
		ActiveJoystickAnchor = JoystickAnchor;
		UpdateJoystickVisualSlot();
	}
	return true;
}

bool FMobileTouchInput::HandleJoystickEditUp(const FPointerEvent& Event)
{
	if (!bDraggingJoystick || !Event.IsTouchEvent()) { return false; }
	if (Event.GetPointerIndex() != JoystickDragPointer || Event.GetUserIndex() != JoystickDragUser) { return false; }
	bDraggingJoystick = false;
	JoystickDragPointer = INDEX_NONE;
	JoystickDragUser = INDEX_NONE;
	SaveSettings();
	return true;
}

void FMobileTouchInput::Tick(float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor)
{
	FMobilePerfScope Perf(EMobilePerfScope::TouchAdapter);
	APlayerController* PC = FindController();
	APawn* CurrentPawn = PC ? PC->GetPawn() : nullptr;
	if (PC != Controller.Get() || CurrentPawn != Pawn.Get())
	{
		if (TerminalKeyboard.IsValid()) { TerminalKeyboard->Close(); }
		if (TelescopeOverlay.IsValid()) { TelescopeOverlay->Reset(); }
		if (PinpadOverlay.IsValid()) { PinpadOverlay->Reset(Controller.Get()); }
		ResetInput();
		Controller = PC;
		Pawn = CurrentPawn;
		VotVMobileInputGuard::SanitizeControllerInput(PC);
		bLoggedMovement = false;
		bLoggedLook = false;
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_CONTEXT: world=%s controller=%s pawn=%s"),
			PC ? *PC->GetWorld()->GetPathName() : TEXT("none"), *GetPathNameSafe(PC), *GetPathNameSafe(CurrentPawn));
	}
	AActor* ViewTarget = PC ? PC->GetViewTarget() : nullptr;
	if (ViewTarget != LastViewTarget.Get())
	{
		CancelInterfaceTouch();
		LastViewTarget = ViewTarget;
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_VIEW_TARGET: %s"), *GetPathNameSafe(ViewTarget));
	}
	const bool bControllable = SlateApp.IsActive() && CanControl(PC);
	LoadSettings();
	if (IsValid(PC))
	{
		ConfigureLeftJoystick(PC);
	}
	if (!TelescopeOverlay.IsValid()) { TelescopeOverlay = MakeShared<FMobileTelescopeOverlay>(); }
	TelescopeOverlay->Tick(PC, bSuspended, SlateApp.IsActive(), bEditingLayout, GetEffectiveTouchButtonScale(), ButtonOpacity);
	if (!PinpadOverlay.IsValid()) { PinpadOverlay = MakeShared<FMobilePinpadOverlay>(); }
	PinpadOverlay->Tick(PC, bSuspended, SlateApp.IsActive(), bEditingLayout, GetEffectiveTouchButtonScale(), ButtonOpacity);
	UpdateActionOverlay(PC);
	RefreshHud(DeltaTime);
	if (TerminalKeyboard.IsValid()) { TerminalKeyboard->Tick(); }
	RefreshSceneAudit(DeltaTime);
	if (!IsInterfaceTouchMode(PC) && (InterfacePointer != INDEX_NONE || bInterfaceButtonDown || InterfaceEvents.Num()))
	{
		CancelInterfaceTouch();
	}
	FlushInterfaceEvents(SlateApp);
	if (VotVMobileInputGuard::IsCoopOverlayOpen() &&
		(LookPointer != INDEX_NONE || MovePointer != INDEX_NONE || ActionPointers.Num() > 0 ||
			HotbarPointers.Num() > 0 || InterfacePointer != INDEX_NONE || bForward || bBack || bLeft || bRight))
	{
		ResetInput(false);
	}
	if (bControllable != bWasControllable)
	{
		if (!bControllable) { ResetInput(true); }
		bWasControllable = bControllable;
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_GATE: active=%d cursor=%d moveIgnored=%d lookIgnored=%d"),
			bControllable, PC ? int32(PC->bShowMouseCursor) : -1,
			PC ? int32(PC->IsMoveInputIgnored()) : -1, PC ? int32(PC->IsLookInputIgnored()) : -1);
	}
	for (FActionButton& Button : ActionButtons)
	{
		if (!Button.bWheel || !Button.bDown) { continue; }
		Button.RepeatRemaining -= DeltaTime;
		if (Button.RepeatRemaining <= 0)
		{
			PulseWheel(PC, Button.Key);
			Button.RepeatRemaining = 1.0f / WheelRate;
		}
	}
	if (!bControllable) { return; }
	const bool bMove = !PC->IsMoveInputIgnored();
	const float DeadZone = FMath::Clamp(JoystickDeadZone, 0.05f, 0.35f);
	const float Mag = MoveAxes.Size();
	bool bWantW = false;
	bool bWantS = false;
	bool bWantA = false;
	bool bWantD = false;
	if (bMove && Mag > DeadZone)
	{
		const FVector2D Dir = MoveAxes / Mag;
		// sin(22.5 deg) = 0.38268 -> balanced 45-degree cardinal and diagonal movement sectors.
		constexpr float DirThreshold = 0.38268f;
		bWantW = Dir.Y > DirThreshold;
		bWantS = Dir.Y < -DirThreshold;
		bWantA = Dir.X < -DirThreshold;
		bWantD = Dir.X > DirThreshold;
		bJoystickSprinting = bJoystickAutoSprint && bWantW && !bWantS && Mag >= 0.88f && FMath::Abs(Dir.X) < 0.65f;
	}
	else
	{
		bJoystickSprinting = false;
	}
	SetKey(PC, EKeys::W, bWantW, bForward);
	SetKey(PC, EKeys::S, bWantS, bBack);
	SetKey(PC, EKeys::A, bWantA, bLeft);
	SetKey(PC, EKeys::D, bWantD, bRight);
	SyncSprintKey(PC);
	if (!bLoggedMovement && (bForward || bBack || bLeft || bRight))
	{
		bLoggedMovement = true;
		UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_MOVEMENT_FORWARDED: original WASD actions, pawn=%s"), *GetPathNameSafe(CurrentPawn));
	}
	if (!PC->IsLookInputIgnored() && !PendingLook.IsNearlyZero())
	{
		// Match FSceneViewport's mouse delta convention: screen Y increases downwards.
		PC->InputAxis(EKeys::MouseX, PendingLook.X * LookSensitivity, DeltaTime, 1, false);
		PC->InputAxis(EKeys::MouseY, PendingLook.Y * (bInvertLookY ? 1.0f : -1.0f) * LookSensitivity, DeltaTime, 1, false);
		if (!bLoggedLook)
		{
			bLoggedLook = true;
			UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_LOOK_FORWARDED: pointer=%d original mouse axes"), LookPointer);
		}
	}
	PendingLook = FVector2D::ZeroVector;
}

bool FMobileTouchInput::HandleAnalogInputEvent(FSlateApplication& SlateApp, const FAnalogInputEvent& Event)
{
	if (CanControl(Controller.Get()) && MovePointer == INDEX_NONE)
	{
		if (Event.GetKey() == MoveXKey) { MoveAxes.X = Event.GetAnalogValue(); }
		if (Event.GetKey() == MoveYKey) { MoveAxes.Y = Event.GetAnalogValue(); }
	}
	return false;
}

bool FMobileTouchInput::IsRightViewportTouch(const FPointerEvent& Event) const
{
	if (!Event.IsTouchEvent() || !GEngine || !GEngine->GameViewport) { return false; }
	TSharedPtr<SViewport> Viewport = GEngine->GameViewport->GetGameViewportWidget();
	if (!Viewport.IsValid()) { return false; }
	const FGeometry& Geometry = Viewport->GetCachedGeometry();
	const FVector2D Size = Geometry.GetLocalSize();
	const FVector2D Position = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
	return Size.X > 0.0f && Size.Y > 0.0f && Position.X >= Size.X * 0.5f
		&& Position.X <= Size.X && Position.Y >= 0.0f && Position.Y <= Size.Y;
}

bool FMobileTouchInput::HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& Event)
{
	if (bDispatchingInterfaceEvent) { return false; }
	if (!bEditingLayout && VotVMobileInputGuard::IsCoopOverlayOpen()) { return false; }
	APlayerController* PC = Controller.Get();
	if (IsOverSettingsUI(Event)) { return false; }
	if (!bEditingLayout && TelescopeOverlay.IsValid() && TelescopeOverlay->HandleTouchDown(Event)) { return true; }
	if (!bEditingLayout && PinpadOverlay.IsValid() && PinpadOverlay->HandleTouchDown(PC, Event)) { return true; }
	if (HandleActionTouchDown(PC, Event)) { return true; }
	if (bEditingLayout)
	{
		HandleJoystickEditDown(Event);
		return true;
	}
	if (HandleHotbarTouch(PC, Event)) { return true; }
	UpdateUICursor(PC, Event);
	if (HandleInterfaceTouchDown(PC, Event)) { return true; }
	if (CanControl(PC) && !PC->IsMoveInputIgnored() && MovePointer == INDEX_NONE)
	{
		float ResolvedRadius = MoveRadius;
		FVector2D CenterScreen = Event.GetScreenSpacePosition();
		FVector2D LocalNorm = JoystickAnchor;
		if (IsMovementViewportTouch(Event, ResolvedRadius, CenterScreen, LocalNorm))
		{
			MovePointer = Event.GetPointerIndex();
			MoveUser = Event.GetUserIndex();
			MoveRadius = ResolvedRadius;
			MoveAnchor = CenterScreen;
			if (bJoystickFloating)
			{
				ActiveJoystickAnchor = LocalNorm;
				MoveAxes = FVector2D::ZeroVector;
				UpdateJoystickVisualSlot();
			}
			else
			{
				const FVector2D Delta = (Event.GetScreenSpacePosition() - MoveAnchor) / FMath::Max(MoveRadius, 24.0f);
				const float Len = Delta.Size();
				const FVector2D Clamped = Len > 1.0f ? (Delta / Len) : Delta;
				MoveAxes = FVector2D(Clamped.X, -Clamped.Y);
			}
			UE_LOG(LogVotVTouch, Display, TEXT("TOUCH_MOVE_POINTER: index=%d floating=%d radius=%.1f"),
				MovePointer, bJoystickFloating ? 1 : 0, MoveRadius);
			return true;
		}
	}
	if (CanControl(PC) && !PC->IsLookInputIgnored() && LookPointer == INDEX_NONE && IsRightViewportTouch(Event))
	{
		LookPointer = Event.GetPointerIndex();
		LookUser = Event.GetUserIndex();
		LastTouch = Event.GetScreenSpacePosition();
		PendingLook = FVector2D::ZeroVector;
		return true;
	}
	return false;
}

bool FMobileTouchInput::IsMovementViewportTouch(const FPointerEvent& Event, float& OutRadius, FVector2D& OutCenterScreen, FVector2D& OutLocalNorm) const
{
	if (!Event.IsTouchEvent() || !GEngine || !GEngine->GameViewport) { return false; }
	TSharedPtr<SViewport> Viewport = GEngine->GameViewport->GetGameViewportWidget();
	if (!Viewport.IsValid()) { return false; }
	const FGeometry& Geometry = Viewport->GetCachedGeometry();
	const FVector2D Size = Geometry.GetLocalSize();
	if (Size.X <= 0.0f || Size.Y <= 0.0f) { return false; }
	const FVector2D ScreenPos = Event.GetScreenSpacePosition();
	const FVector2D Position = Geometry.AbsoluteToLocal(ScreenPos);
	const FVector2D ScreenSize = Geometry.LocalToAbsolute(Size) - Geometry.LocalToAbsolute(FVector2D::ZeroVector);
	const float PixelPerLocal = (ScreenSize.X > 0.0f) ? (ScreenSize.X / Size.X) : 1.0f;
	OutRadius = FMath::Max(36.0f, GetJoystickDiameter() * 0.44f * PixelPerLocal);

	if (bJoystickFloating)
	{
		if (Position.X >= 0.0f && Position.X < Size.X * 0.48f && Position.Y >= Size.Y * 0.15f && Position.Y <= Size.Y)
		{
			OutCenterScreen = ScreenPos;
			OutLocalNorm = FVector2D(
				FMath::Clamp(Position.X / Size.X, 0.07f, 0.44f),
				FMath::Clamp(Position.Y / Size.Y, 0.22f, 0.90f));
			return true;
		}
		return false;
	}

	// Fixed mode: use exact on-screen joystick geometry center + generous hit radius.
	FVector2D CenterScreen = Geometry.LocalToAbsolute(FVector2D(JoystickAnchor.X * Size.X, JoystickAnchor.Y * Size.Y));
	if (JoystickWidget.IsValid())
	{
		const FGeometry& JGeom = JoystickWidget->GetCachedGeometry();
		const FVector2D JLocal = JGeom.GetLocalSize();
		if (JLocal.X > 8.0f && JLocal.Y > 8.0f)
		{
			CenterScreen = JGeom.LocalToAbsolute(JLocal * 0.5f);
			const FVector2D JAbsSize = JGeom.LocalToAbsolute(JLocal) - JGeom.LocalToAbsolute(FVector2D::ZeroVector);
			OutRadius = FMath::Max(36.0f, JAbsSize.X * 0.44f);
		}
	}
	const float Dist = (ScreenPos - CenterScreen).Size();
	if (Dist <= OutRadius * 1.65f)
	{
		OutCenterScreen = CenterScreen;
		OutLocalNorm = JoystickAnchor;
		return true;
	}
	return false;
}

bool FMobileTouchInput::HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& Event)
{
	if (bDispatchingInterfaceEvent) { return false; }
	if (!bEditingLayout && VotVMobileInputGuard::IsCoopOverlayOpen()) { return false; }
	if (HandleInterfaceTouchMove(Event)) { return true; }
	if (TelescopeOverlay.IsValid() && TelescopeOverlay->HandleTouchMove(Event)) { return true; }
	if (PinpadOverlay.IsValid() && PinpadOverlay->HandleTouchMove(Event)) { return true; }
	if (HandleJoystickEditMove(Event)) { return true; }
	const uint64 ActionPointer = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	if (Event.IsTouchEvent() && ActionPointers.Contains(ActionPointer))
	{
		if (bEditingLayout && ActionOverlay.IsValid())
		{
			FActionButton& Button = ActionButtons[ActionPointers[ActionPointer]];
			const FGeometry& Geometry = ActionOverlay->GetCachedGeometry();
			const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
			const FVector2D Size = Geometry.GetLocalSize();
			if (Size.X > 0 && Size.Y > 0)
			{
				const float EffectiveScale = GetEffectiveTouchButtonScale();
				const float MarginX = FMath::Min(0.45f, Button.Size.X * 0.5f * EffectiveScale / Size.X + 0.01f);
				const float MarginY = FMath::Min(0.45f, Button.Size.Y * 0.5f * EffectiveScale / Size.Y + 0.01f);
				Button.Anchor = FVector2D(FMath::Clamp(Local.X / Size.X, MarginX, 1 - MarginX), FMath::Clamp(Local.Y / Size.Y, MarginY, 1 - MarginY));
				ApplyButtonLayout();
			}
		}
		return true;
	}
	if (Event.IsTouchEvent() && HotbarPointers.Contains(ActionPointer)) { return true; }
	if (!IsOverSettingsUI(Event))
	{
		UpdateUICursor(Controller.Get(), Event);
	}
	if (Event.IsTouchEvent() && Event.GetPointerIndex() == MovePointer && Event.GetUserIndex() == MoveUser)
	{
		APlayerController* PC = Controller.Get();
		if (CanControl(PC) && !PC->IsMoveInputIgnored())
		{
			const FVector2D ScreenPos = Event.GetScreenSpacePosition();
			FVector2D OffsetPx = ScreenPos - MoveAnchor;
			const float SafeRadius = FMath::Max(MoveRadius, 24.0f);
			// In floating mode, gently pull anchor when thumb travels beyond 1.35x radius for instant reversals.
			if (bJoystickFloating && OffsetPx.Size() > SafeRadius * 1.35f && ActionOverlay.IsValid())
			{
				const FVector2D Dir = OffsetPx.GetSafeNormal();
				MoveAnchor = ScreenPos - Dir * (SafeRadius * 1.35f);
				OffsetPx = ScreenPos - MoveAnchor;
				const FGeometry& OverlayGeom = ActionOverlay->GetCachedGeometry();
				const FVector2D OverlaySize = OverlayGeom.GetLocalSize();
				if (OverlaySize.X > 0.0f && OverlaySize.Y > 0.0f)
				{
					const FVector2D AnchorLocal = OverlayGeom.AbsoluteToLocal(MoveAnchor);
					ActiveJoystickAnchor = FVector2D(
						FMath::Clamp(AnchorLocal.X / OverlaySize.X, 0.07f, 0.44f),
						FMath::Clamp(AnchorLocal.Y / OverlaySize.Y, 0.22f, 0.90f));
					UpdateJoystickVisualSlot();
				}
			}
			const FVector2D Norm = OffsetPx / SafeRadius;
			const float Len = Norm.Size();
			const FVector2D Clamped = Len > 1.0f ? (Norm / Len) : Norm;
			MoveAxes = FVector2D(Clamped.X, -Clamped.Y);
		}
		else
		{
			MoveAxes = FVector2D::ZeroVector;
		}
		return true;
	}
	if (!Event.IsTouchEvent() || Event.GetPointerIndex() != LookPointer || Event.GetUserIndex() != LookUser) { return false; }
	const FVector2D Position = Event.GetScreenSpacePosition();
	APlayerController* PC = Controller.Get();
	if (CanControl(PC) && !PC->IsLookInputIgnored()) { PendingLook += Position - LastTouch; }
	LastTouch = Position;
	return true;
}

bool FMobileTouchInput::HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& Event)
{
	if (bDispatchingInterfaceEvent) { return false; }
	if (!bEditingLayout && VotVMobileInputGuard::IsCoopOverlayOpen()) { return false; }
	if (HandleInterfaceTouchUp(Event)) { return true; }
	// Let Slate process the release normally. Routing a nested pointer-up from an
	// input preprocessor can invalidate its widget path and crash FEventRouter.
	if (TelescopeOverlay.IsValid() && TelescopeOverlay->HandleTouchUp(Event)) { return false; }
	if (PinpadOverlay.IsValid() && PinpadOverlay->HandleTouchUp(Event)) { return false; }
	if (HandleJoystickEditUp(Event)) { return false; }
	APlayerController* PC = Controller.Get();
	if (HandleActionTouchUp(PC, Event)) { return false; }
	const uint64 Pointer = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
	FKey HotbarKey;
	if (Event.IsTouchEvent() && HotbarPointers.RemoveAndCopyValue(Pointer, HotbarKey))
	{
		if (IsValid(PC) && !HotbarPointers.FindKey(HotbarKey)) { PC->InputKey(HotbarKey, IE_Released, 0.0f, false); }
		return false;
	}
	if (!IsOverSettingsUI(Event))
	{
		UpdateUICursor(PC, Event);
	}
	if (Event.IsTouchEvent() && Event.GetPointerIndex() == MovePointer && Event.GetUserIndex() == MoveUser)
	{
		MovePointer = INDEX_NONE;
		MoveUser = INDEX_NONE;
		MoveAxes = FVector2D::ZeroVector;
		bJoystickSprinting = false;
		SyncSprintKey(PC);
		ActiveJoystickAnchor = JoystickAnchor;
		UpdateJoystickVisualSlot();
		return false;
	}
	if (!Event.IsTouchEvent() || Event.GetPointerIndex() != LookPointer || Event.GetUserIndex() != LookUser) { return false; }
	// A fast drag may end between two ticks: preserve its final accumulated delta.
	LookPointer = INDEX_NONE;
	LookUser = INDEX_NONE;
	return false;
}
