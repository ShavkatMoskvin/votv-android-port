#pragma once

#include "MobileLocalization.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Framework/Application/SlateApplication.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Misc/ScopeLock.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/IVirtualKeyboardEntry.h"

// Text-input adapter: all editing, command parsing and execution stay in the
// original focused Blueprint widget. Android's IME supplies the missing keys.
class FMobileTerminalKeyboard final : public IVirtualKeyboardEntry, public TSharedFromThis<FMobileTerminalKeyboard>
{
public:
	bool Show(APlayerController* PC)
	{
		if (!IsValid(PC) || !PC->IsLocalController() || !FSlateApplication::IsInitialized())
		{
			return false;
		}
		UObject* OriginalTarget = OriginalInputTarget(PC);
		TArray<UUserWidget*> Widgets;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(PC, Widgets, UUserWidget::StaticClass(), false);
		UUserWidget* Active = nullptr;
		for (UUserWidget* Widget : Widgets)
		{
			if (!IsValid(Widget) || !Widget->IsVisible()) { continue; }
			const FString Path = Widget->GetClass()->GetPathName();
			if (Path != TEXT("/Game/umg/ui_console.ui_console_C")
				&& Path != TEXT("/Game/umg/interfaces/ui_laptop.ui_laptop_C")) { continue; }
			if (Widget->HasUserFocus(PC) || Widget->HasUserFocusedDescendants(PC)) { Active = Widget; break; }
			if (Widget->IsInViewport()) { Active = Widget; }
		}
		if (!Active && !OriginalTarget)
		{
			UE_LOG(LogTemp, Warning, TEXT("MOBILE_TERMINAL_IME: no active original console widget; enter terminal first"));
			return false;
		}
		const bool bSameInputTarget = Player.Get() == PC && InputTarget.IsValid() && InputTarget.Get() == OriginalTarget;
		if (!bSameInputTarget)
		{
			ResetPlayerQueue(Player.Get());
		}
		Target = Active;
		Player = PC;
		InputTarget = OriginalTarget;
		bRouteThroughPlayer = IsValid(OriginalTarget);
		if (Active && !bRouteThroughPlayer && !Active->HasUserFocus(PC) && !Active->HasUserFocusedDescendants(PC))
		{
			Active->SetKeyboardFocus();
		}
		{
			FScopeLock Lock(&Mutex);
			bImeOpen = true;
			PendingText.Empty(); LastSent.Empty(); bPending = false; bSubmitPending = false;
		}
		FSlateApplication::Get().ShowVirtualKeyboard(true, 0, AsShared());
		UE_LOG(LogTemp, Display, TEXT("MOBILE_TERMINAL_IME: opened route=%s target=%s"),
			bRouteThroughPlayer ? TEXT("original mainPlayer.AnyKey -> intComs_anyKey") : TEXT("original focused widget"),
			*GetPathNameSafe(bRouteThroughPlayer ? OriginalTarget : Active));
		return true;
	}

	void Close()
	{
		bool bHideKeyboard;
		{
			FScopeLock Lock(&Mutex);
			bHideKeyboard = bImeOpen;
			bImeOpen = false;
			bPending = false;
			bSubmitPending = false;
			PendingText.Reset();
		}
		ResetPlayerQueue(Player.Get());
		LastSent.Reset();
		Target.Reset();
		InputTarget.Reset();
		Player.Reset();
		bRouteThroughPlayer = false;
		if (bHideKeyboard && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().ShowVirtualKeyboard(false, 0);
		}
	}

	void Tick()
	{
		if (bRouteThroughPlayer ? !InputTarget.IsValid() : (Target.IsStale() || (Target.IsValid() && !Target->IsVisible())))
		{
			Close();
			return;
		}
		PumpPlayerKeys();
		FString Text;
		bool bSubmit;
		{
			FScopeLock Lock(&Mutex);
			if (!bPending) { return; }
			Text = PendingText; bSubmit = bSubmitPending; bPending = false; bSubmitPending = false;
		}
		if ((!Target.IsValid() && !InputTarget.IsValid()) || !FSlateApplication::IsInitialized()) { return; }
		int32 Common = 0;
		while (Common < LastSent.Len() && Common < Text.Len() && LastSent[Common] == Text[Common]) { ++Common; }
		for (int32 Index = LastSent.Len(); Index > Common; --Index) { SendKey(EKeys::BackSpace); }
		const bool bPasswordLock = IsPasswordLockTarget(InputTarget.Get());
		for (int32 Index = Common; Index < Text.Len(); ++Index)
		{
			const TCHAR Character = Text[Index];
			if (Character == '\n' || Character == '\r')
			{
				SendKey(bPasswordLock ? EKeys::Add : EKeys::Enter);
				continue;
			}
			FKey Key;
			bool bNeedsShift = false;
			MapCharToKey(Character, bPasswordLock, Key, bNeedsShift);
			const bool bHandled = Key.IsValid() && SendKey(Key, Character, bNeedsShift);
			if (!bHandled && !bRouteThroughPlayer)
			{
				FSlateApplication::Get().ProcessKeyCharEvent(FCharacterEvent(Character, MakeModifiers(bNeedsShift), 0, false));
			}
		}
		LastSent = Text;
		if (bSubmit)
		{
			SendKey(bPasswordLock ? EKeys::Add : EKeys::Enter);
			LastSent.Empty();
			{
				FScopeLock Lock(&Mutex);
				if (!bPending)
				{
					PendingText.Empty();
				}
			}
			UE_LOG(LogTemp, Display, TEXT("MOBILE_TERMINAL_IME: submitted %d characters to original widget"), Text.Len());
		}
	}

	virtual void SetTextFromVirtualKeyboard(const FText& Text, ETextEntryType Type) override
	{
		FScopeLock Lock(&Mutex);
		if (!bImeOpen) { return; }
		PendingText = Text.ToString();
		bPending = true;
		bSubmitPending |= Type == ETextEntryType::TextEntryAccepted;
		bImeOpen = Type == ETextEntryType::TextEntryUpdated;
	}
	virtual void SetSelectionFromVirtualKeyboard(int, int) override {}
	virtual FText GetText() const override { FScopeLock Lock(&Mutex); return FText::FromString(PendingText); }
	virtual bool GetSelection(int&, int&) override { return false; }
	virtual FText GetHintText() const override
	{
		return IsPasswordLockTarget(InputTarget.Get())
			? FText::FromString(VotvMobText(TEXT("Пин-код"), TEXT("PIN code")))
			: FText::FromString(VotvMobText(TEXT("Команда терминала"), TEXT("Terminal command")));
	}
	virtual EKeyboardType GetVirtualKeyboardType() const override
	{
		return IsPasswordLockTarget(InputTarget.Get()) ? Keyboard_Number : Keyboard_AlphaNumeric;
	}
	virtual FVirtualKeyboardOptions GetVirtualKeyboardOptions() const override { return FVirtualKeyboardOptions(); }
	virtual bool IsMultilineEntry() const override { return false; }

private:
	struct FQueuedKey
	{
		FKey Key;
		bool bShift = false;
	};

	static void MapCharToKey(TCHAR Character, bool bPasswordLock, FKey& OutKey, bool& bOutShift)
	{
		OutKey = FKey();
		bOutShift = false;
		if (Character >= 'A' && Character <= 'Z')
		{
			OutKey = FKey(FName(*FString::Chr(Character)));
			bOutShift = true;
			return;
		}
		if (Character >= 'a' && Character <= 'z')
		{
			OutKey = FKey(FName(*FString::Chr(FChar::ToUpper(Character))));
			return;
		}
		if (Character >= '0' && Character <= '9')
		{
			static const FKey Digits[] = {EKeys::Zero, EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine};
			static const FKey NumPadDigits[] = {EKeys::NumPadZero, EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour, EKeys::NumPadFive, EKeys::NumPadSix, EKeys::NumPadSeven, EKeys::NumPadEight, EKeys::NumPadNine};
			OutKey = bPasswordLock ? NumPadDigits[Character - '0'] : Digits[Character - '0'];
			return;
		}
		switch (Character)
		{
		case TEXT(' '): OutKey = EKeys::SpaceBar; break;
		case TEXT('.'): OutKey = EKeys::Period; break;
		case TEXT(','): OutKey = EKeys::Comma; break;
		case TEXT('_'): OutKey = EKeys::Underscore; break;
		case TEXT(':'): OutKey = EKeys::Colon; break;
		case TEXT(';'): OutKey = EKeys::Semicolon; break;
		case TEXT('='): OutKey = EKeys::Equals; break;
		case TEXT('\''): OutKey = EKeys::Apostrophe; break;
		case TEXT('"'): OutKey = EKeys::Quote; break;
		case TEXT('('): OutKey = EKeys::LeftParantheses; break;
		case TEXT(')'): OutKey = EKeys::RightParantheses; break;
		case TEXT('!'): OutKey = EKeys::Exclamation; break;
		case TEXT('*'): OutKey = EKeys::Asterix; break;
		case TEXT('$'): OutKey = EKeys::Dollar; break;
		case TEXT('&'): OutKey = EKeys::Ampersand; break;
		case TEXT('^'): OutKey = EKeys::Caret; break;
		case TEXT('['): OutKey = EKeys::LeftBracket; break;
		case TEXT(']'): OutKey = EKeys::RightBracket; break;
		case TEXT('\\'): OutKey = EKeys::Backslash; break;
		case TEXT('`'): OutKey = EKeys::Tilde; break;
		case TEXT('/'): OutKey = EKeys::Slash; break;
		case TEXT('-'): OutKey = bPasswordLock ? EKeys::Subtract : EKeys::Hyphen; break;
		case TEXT('+'):
			if (bPasswordLock) { OutKey = EKeys::Add; }
			else { OutKey = EKeys::Equals; bOutShift = true; }
			break;
		case TEXT('?'): OutKey = EKeys::Slash; bOutShift = true; break;
		case TEXT('@'): OutKey = EKeys::Two; bOutShift = true; break;
		case TEXT('#'): OutKey = EKeys::Three; bOutShift = true; break;
		case TEXT('%'): OutKey = EKeys::Five; bOutShift = true; break;
		case TEXT('<'): OutKey = EKeys::Comma; bOutShift = true; break;
		case TEXT('>'): OutKey = EKeys::Period; bOutShift = true; break;
		case TEXT('{'): OutKey = EKeys::LeftBracket; bOutShift = true; break;
		case TEXT('}'): OutKey = EKeys::RightBracket; bOutShift = true; break;
		case TEXT('|'): OutKey = EKeys::Backslash; bOutShift = true; break;
		case TEXT('~'): OutKey = EKeys::Tilde; bOutShift = true; break;
		default: break;
		}
	}

	static bool IsPasswordLockTarget(const UObject* Obj)
	{
		if (!IsValid(Obj) || !Obj->GetClass()) { return false; }
		return Obj->GetClass()->GetName().StartsWith(TEXT("passwordLock"));
	}

	static UObject* OriginalInputTarget(APlayerController* PC)
	{
		APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		if (!Pawn || Pawn->GetClass()->GetPathName() != TEXT("/Game/main/mainPlayer.mainPlayer_C")) { return nullptr; }
		// These are the exact objects used by mainPlayer's original AnyKey graph.
		// Skip world passwordLock actors because FMobilePinpadOverlay owns pinpad input.
		for (const TCHAR* Name : {TEXT("controlObject"), TEXT("activeInterface")})
		{
			if (const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Pawn->GetClass(), Name))
			{
				UObject* Object = Property->GetObjectPropertyValue_InContainer(Pawn);
				if (IsValid(Object) && !IsPasswordLockTarget(Object)) { return Object; }
			}
		}
		return nullptr;
	}

	void ResetPlayerQueue(APlayerController* PC)
	{
		if (IsValid(PC))
		{
			if (PressedKey.IsValid()) { PC->InputKey(PressedKey, IE_Released, 0.0f, false); }
			if (bPressedShift) { PC->InputKey(EKeys::LeftShift, IE_Released, 0.0f, false); }
		}
		PressedKey = FKey();
		bPressedShift = false;
		PlayerKeys.Empty();
		QueueHead = 0;
		TargetMismatchFrames = 0;
	}

	void PumpPlayerKeys()
	{
		APlayerController* PC = Player.Get();
		if (PressedKey.IsValid())
		{
			if (IsValid(PC))
			{
				PC->InputKey(PressedKey, IE_Released, 0.0f, false);
				if (bPressedShift) { PC->InputKey(EKeys::LeftShift, IE_Released, 0.0f, false); }
			}
			PressedKey = FKey();
			bPressedShift = false;
			return;
		}
		if (QueueHead >= PlayerKeys.Num())
		{
			PlayerKeys.Empty();
			QueueHead = 0;
			TargetMismatchFrames = 0;
			return;
		}
		if (!IsValid(PC))
		{
			ResetPlayerQueue(nullptr);
			return;
		}
		UObject* CurrentTarget = OriginalInputTarget(PC);
		if (CurrentTarget != InputTarget.Get())
		{
			if (!InputTarget.IsValid() || (CurrentTarget != nullptr && CurrentTarget != InputTarget.Get()) || ++TargetMismatchFrames > 5)
			{
				ResetPlayerQueue(PC);
			}
			return;
		}
		TargetMismatchFrames = 0;
		const FQueuedKey Next = PlayerKeys[QueueHead++];
		if (Next.bShift && !PC->IsInputKeyDown(EKeys::LeftShift))
		{
			PC->InputKey(EKeys::LeftShift, IE_Pressed, 1.0f, false);
			bPressedShift = true;
		}
		PressedKey = Next.Key;
		PC->InputKey(PressedKey, IE_Pressed, 1.0f, false);
	}
	static FModifierKeysState MakeModifiers(bool bShift)
	{
		return FModifierKeysState(bShift, false, false, false, false, false, false, false, false);
	}

	bool SendKey(const FKey& Key, TCHAR Character = 0, bool bShift = false)
	{
		if (bRouteThroughPlayer)
		{
			// Preserve input order and repeated letters: PlayerInput aggregates key
			// events per frame, so a pasted command cannot be sent in one burst.
			PlayerKeys.Add({Key, bShift});
			return true;
		}
		FSlateApplication& Slate = FSlateApplication::Get();
		const FKeyEvent Event(Key, MakeModifiers(bShift), 0, false, Character, 0);
		const bool bHandled = Slate.ProcessKeyDownEvent(Event);
		Slate.ProcessKeyUpEvent(Event);
		return bHandled;
	}
	mutable FCriticalSection Mutex;
	TWeakObjectPtr<UUserWidget> Target;
	TWeakObjectPtr<APlayerController> Player;
	TWeakObjectPtr<UObject> InputTarget;
	TArray<FQueuedKey> PlayerKeys;
	int32 QueueHead = 0;
	int32 TargetMismatchFrames = 0;
	FKey PressedKey;
	bool bPressedShift = false;
	bool bRouteThroughPlayer = false;
	FString PendingText;
	FString LastSent;
	bool bPending = false;
	bool bSubmitPending = false;
	bool bImeOpen = false;
};
