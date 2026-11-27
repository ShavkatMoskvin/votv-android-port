#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/IInputProcessor.h"
#include "InputCoreTypes.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Styling/SlateTypes.h"
#include "Components/SlateWrapperTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "MobileGraphicsBudget.h"
#include "MobileSettingsHook.h"

class APlayerController;
class APawn;
class AActor;
class UButton;
class UGameViewportClient;
class SBorder;
class SButton;
class SConstraintCanvas;
class UWidget;
class UUserWidget;
class UNativeWidgetHost;
class UWorld;
class FMobileTerminalKeyboard;
class FMobileTelescopeOverlay;
class FMobilePinpadOverlay;
class SMobileVirtualJoystick;
class UVotVMobileSettingsHook;

// Input adapter only: original Blueprint actions and mouse axes still execute gameplay.
class FMobileTouchInput final : public IInputProcessor
{
public:
	FMobileTouchInput();
	virtual ~FMobileTouchInput() override;
	virtual void Tick(float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override;
	virtual bool HandleAnalogInputEvent(FSlateApplication& SlateApp, const FAnalogInputEvent& Event) override;
	virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& Event) override;
	virtual bool HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& Event) override;
	virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& Event) override;
	virtual const TCHAR* GetDebugName() const override { return TEXT("VotV swipe camera / original input"); }

private:
	APlayerController* FindController() const;
	bool IsGameplayPawn(const APlayerController* PC, const APawn* CurrentPawn) const;
	bool CanControl(APlayerController* PC) const;
	bool IsRightViewportTouch(const FPointerEvent& Event) const;
	bool IsMovementViewportTouch(const FPointerEvent& Event, float& OutRadius, FVector2D& OutCenterScreen, FVector2D& OutLocalNorm) const;
	void ConfigureLeftJoystick(APlayerController* PC);
	void UpdateJoystickVisualSlot();
	float GetJoystickDiameter() const;
	void SyncSprintKey(APlayerController* PC);
	bool HandleJoystickEditDown(const FPointerEvent& Event);
	bool HandleJoystickEditMove(const FPointerEvent& Event);
	bool HandleJoystickEditUp(const FPointerEvent& Event);
	void UpdateActionOverlay(APlayerController* PC);
	void RemoveActionOverlay();
	bool HandleActionTouchDown(APlayerController* PC, const FPointerEvent& Event);
	bool HandleActionTouchUp(APlayerController* PC, const FPointerEvent& Event);
	void SetActionKey(APlayerController* PC, int32 Index, bool bDown);
	void PulseWheel(APlayerController* PC, const FKey& Key);
	void SetKey(APlayerController* PC, const FKey& Key, bool bDown, bool& bPrevious);
	void ResetInput(bool bKeepInterface = false);
	void LoadSettings();
	void SaveSettings();
	void ResetSettings();
	void BuildSettingsPanel(UUserWidget* Owner);
	void FinishLayoutEditing();
	void ApplyButtonLayout();
	float GetEffectiveTouchButtonScale() const;
	void RefreshHud(float DeltaTime);
	void ApplyInterfaceScale();
	void RestoreInterfaceScale();
	void RefreshSceneAudit(float DeltaTime);
	bool IsOverSettingsUI(const FPointerEvent& Event) const;
	void UpdateUICursor(APlayerController* PC, const FPointerEvent& Event);
	void UpdateUICursorPosition(APlayerController* PC, FVector2D Position);
	bool IsInterfaceTouchMode(APlayerController* PC) const;
	bool HandleInterfaceTouchDown(APlayerController* PC, const FPointerEvent& Event);
	bool HandleInterfaceTouchMove(const FPointerEvent& Event);
	bool HandleInterfaceTouchUp(const FPointerEvent& Event);
	void CancelInterfaceTouch();
	void FlushInterfaceEvents(FSlateApplication& SlateApp);
	bool HandleHotbarTouch(APlayerController* PC, const FPointerEvent& Event);
	void Suspend();
	void Resume();

	TWeakObjectPtr<APlayerController> Controller;
	TWeakObjectPtr<APlayerController> ConfiguredController;
	TWeakObjectPtr<APawn> Pawn;
	TWeakObjectPtr<AActor> LastViewTarget;
	FKey MoveXKey = EKeys::Gamepad_LeftX;
	FKey MoveYKey = EKeys::Gamepad_LeftY;
	FVector2D MoveAxes = FVector2D::ZeroVector;
	FVector2D PendingLook = FVector2D::ZeroVector;
	FVector2D LastTouch = FVector2D::ZeroVector;
	int32 LookPointer = INDEX_NONE;
	int32 LookUser = INDEX_NONE;
	int32 MovePointer = INDEX_NONE;
	int32 MoveUser = INDEX_NONE;
	FVector2D MoveAnchor = FVector2D::ZeroVector;
	float MoveRadius = 96.0f;
	bool bForward = false;
	bool bBack = false;
	bool bLeft = false;
	bool bRight = false;
	bool bJoystickSprinting = false;
	bool bSprintKeyDown = false;
	bool bDraggingJoystick = false;
	int32 JoystickDragPointer = INDEX_NONE;
	int32 JoystickDragUser = INDEX_NONE;
	bool bSuspended = false;
	bool bWasControllable = false;
	bool bLoggedMovement = false;
	bool bLoggedLook = false;
	bool bEscClosedCoopPause = false;
	enum class EInterfaceEvent : uint8 { Down, Move, Up, Wheel, Cancel };
	struct FInterfaceEvent
	{
		EInterfaceEvent Type;
		FVector2D Position;
		TWeakObjectPtr<APlayerController> Owner;
		bool bWorld = false;
		float WheelDelta = 0;
	};
	TArray<FInterfaceEvent> InterfaceEvents;
	TSet<FKey> InterfacePressedButtons;
	TSet<uint64> SuppressedInterfacePointers;
	int32 InterfacePointer = INDEX_NONE;
	int32 InterfaceUser = INDEX_NONE;
	TWeakObjectPtr<APlayerController> InterfaceOwner;
	TWeakObjectPtr<AActor> InterfaceViewTarget;
	bool bInterfaceWorldRoute = false;
	bool bInterfaceButtonDown = false;
	bool bDispatchedWorldRoute = false;
	bool bDispatchingInterfaceEvent = false;
	TWeakObjectPtr<APlayerController> DispatchedInterfaceOwner;
	FVector2D LastInterfaceCursor = FVector2D::ZeroVector;
	FVector2D DispatchedInterfaceCursor = FVector2D::ZeroVector;
	FDelegateHandle DeactivateHandle;
	FDelegateHandle BackgroundHandle;
	FDelegateHandle ReactivateHandle;
	FDelegateHandle ForegroundHandle;
	struct FActionButton
	{
		FString Label;
		FString EnLabel;
		FString KeyLabel;
		FString EnKeyLabel;
		FString LayoutName;
		FKey Key;
		FVector2D Anchor;
		FVector2D DefaultAnchor;
		FVector2D Size = FVector2D(78, 78);
		float RepeatRemaining = 0;
		bool bWheel = false;
		SConstraintCanvas::FSlot* Slot = nullptr;
		bool bAllowInUI = false;
		bool bExtra = false;
		bool bDown = false;
		TSharedPtr<SBorder> Widget;
	};
	FLinearColor GetActionBorderColor(const FActionButton& Button) const;
	TArray<FActionButton> ActionButtons;
	TSharedPtr<FMobileTerminalKeyboard> TerminalKeyboard;
	TSharedPtr<FMobileTelescopeOverlay> TelescopeOverlay;
	TSharedPtr<FMobilePinpadOverlay> PinpadOverlay;
	TMap<uint64, int32> ActionPointers;
	TMap<uint64, FKey> HotbarPointers;
	TSharedPtr<SConstraintCanvas> ActionOverlay;
	TWeakObjectPtr<UGameViewportClient> ActionViewport;
	TSharedPtr<SMobileVirtualJoystick> JoystickWidget;
	SConstraintCanvas::FSlot* JoystickSlot = nullptr;
	TSharedPtr<SBorder> LayoutBannerWidget;
	TSharedPtr<SButton> LayoutDoneButton;
	TSharedPtr<SButton> LayoutResetButton;
	TWeakObjectPtr<UUserWidget> NativeSettingsOwner;
	TWeakObjectPtr<UNativeWidgetHost> NativeSettingsHost;
	TWeakObjectPtr<UNativeWidgetHost> NativeGraphicsHost;
	TWeakObjectPtr<UButton> HookedApplyButton;
	TStrongObjectPtr<UVotVMobileSettingsHook> GameApplyHook;
	FSlateFontInfo SettingsFont;
	FSlateFontInfo SettingsButtonFont;
	FSlateColor SettingsTextColor;
	FSlateColor SettingsButtonTextColor = FLinearColor(1.0f, 0.22f, 0.0f, 1.0f);
	FSlateColor SettingsSectionColor = FLinearColor(1.0f, 0.40f, 0.0f, 1.0f);
	TSharedRef<FSliderStyle> SettingsSliderStyle = MakeShared<FSliderStyle>();
	TSharedRef<FButtonStyle> SettingsButtonStyle = MakeShared<FButtonStyle>();
	FLinearColor SettingsBarColor = FLinearColor::White;
	FLinearColor SettingsThumbColor = FLinearColor::White;
	ESlateVisibility OriginalSettingsVisibility = ESlateVisibility::Visible;
	bool bSettingsLoaded = false;
	bool bSettingsPanelRussian = true;
	bool bEditingLayout = false;
	float HudScale = 1.0f;
	float OriginalApplicationScale = -1.0f;
	float LastLoggedHudScale = -1.0f;
	float ButtonScale = 1.0f;
	float ButtonOpacity = 0.56f;
	float MovementScale = 1.0f;
	float JoystickDeadZone = 0.15f;
	float JoystickOpacity = 0.65f;
	FVector2D JoystickAnchor = FVector2D(0.145f, 0.75f);
	FVector2D DefaultJoystickAnchor = FVector2D(0.145f, 0.75f);
	FVector2D ActiveJoystickAnchor = FVector2D(0.145f, 0.75f);
	bool bJoystickFloating = true;
	bool bJoystickAutoSprint = true;
	float LookSensitivity = 1.0f;
	float WheelRate = 5.0f;
	bool bInvertLookY = false;
	bool bShowExtraActions = false;
	TSharedRef<FMobileGraphicsSettings> PendingGraphics = MakeShared<FMobileGraphicsSettings>();
	TSharedRef<bool> AliveFlag = MakeShared<bool>(true);
	float HudRefreshElapsed = 1.0f;
	TArray<TWeakObjectPtr<UUserWidget>> HudRoots;
	TWeakObjectPtr<UWorld> LastAuditWorld;
	float SceneAuditDelay = 4.0f;
	bool bSceneAuditLogged = false;
};
