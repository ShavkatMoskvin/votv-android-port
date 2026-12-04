#include "MobileTouchInput.h"
#include "MobileDeviceDiagnostics.h"
#include "MobileLocalization.h"
#include "VotV_Mobile.h"
#include "MobileSettingsHook.h"
#include "MobileRenderCandidates.h"
#include "MobilePerformanceProbe.h"

#include "Blueprint/UserWidget.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/ExpandableArea.h"
#include "Components/PanelWidget.h"
#include "Components/VerticalBox.h"
#include "Components/NativeWidgetHost.h"
#include "Components/Slider.h"
#include "Components/TextBlock.h"
#include "Components/Button.h"
#include "Blueprint/WidgetTree.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/UserInterfaceSettings.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformFileManager.h"
#include "RHI.h"
#include "Styling/CoreStyle.h"
#include "UnrealClient.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SViewport.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
const TCHAR* SettingsSection = TEXT("VotVMobile.TouchAndHUD");
constexpr int32 CurrentLayoutVersion = 6;
constexpr float DefaultHudScale = 1.15f;
bool GLayoutEditingActive = false;

struct FLegacyAnchorEntry
{
	const TCHAR* LayoutName;
	int32 BeforeVersion;
	FVector2D Anchor;
};

static const FLegacyAnchorEntry GLegacyAnchors[] =
{
	// Version 1 untouched defaults (migrated when LayoutVersion < 2).
	{ TEXT("E"), 2, FVector2D(0.92f, 0.53f) },
	{ TEXT("SpaceBar"), 2, FVector2D(0.92f, 0.70f) },
	{ TEXT("LeftControl"), 2, FVector2D(0.92f, 0.87f) },
	{ TEXT("LeftMouseButton"), 2, FVector2D(0.79f, 0.62f) },
	{ TEXT("R"), 2, FVector2D(0.79f, 0.79f) },
	{ TEXT("F"), 2, FVector2D(0.66f, 0.87f) },
	{ TEXT("LeftShift"), 2, FVector2D(0.40f, 0.79f) },
	{ TEXT("Tab"), 2, FVector2D(0.84f, 0.10f) },
	{ TEXT("Escape"), 2, FVector2D(0.94f, 0.10f) },

	// Version 2 untouched defaults (keyed by LayoutName so F5 at index 7 never shifts Tab..MouseScrollDown;
	// BeforeVersion=4 ensures buggy v3 configs that skipped indices 8..13 still migrate untouched v2 slots).
	{ TEXT("E"), 4, FVector2D(0.93f, 0.59f) },
	{ TEXT("SpaceBar"), 4, FVector2D(0.86f, 0.75f) },
	{ TEXT("LeftControl"), 4, FVector2D(0.93f, 0.75f) },
	{ TEXT("LeftMouseButton"), 4, FVector2D(0.79f, 0.59f) },
	{ TEXT("R"), 4, FVector2D(0.79f, 0.75f) },
	{ TEXT("F"), 4, FVector2D(0.85f, 0.10f) },
	{ TEXT("LeftShift"), 4, FVector2D(0.27f, 0.76f) },
	{ TEXT("Tab"), 4, FVector2D(0.79f, 0.10f) },
	{ TEXT("Escape"), 4, FVector2D(0.97f, 0.10f) },
	{ TEXT("RightMouseButton"), 4, FVector2D(0.86f, 0.59f) },
	{ TEXT("X"), 4, FVector2D(0.91f, 0.10f) },
	{ TEXT("MouseScrollUp"), 4, FVector2D(0.72f, 0.57f) },
	{ TEXT("MouseScrollDown"), 4, FVector2D(0.72f, 0.75f) },

	// Version 3 top-row untouched defaults adjusted for uniform v4 non-overlapping spacing.
	{ TEXT("F"), 4, FVector2D(0.84f, 0.10f) },
	{ TEXT("F5"), 4, FVector2D(0.72f, 0.10f) },
	{ TEXT("Tab"), 4, FVector2D(0.79f, 0.10f) },
	{ TEXT("X"), 4, FVector2D(0.89f, 0.10f) },

	// Version 4 untouched defaults migrated cleanly to v5 compact non-overlapping tactical HUD.
	{ TEXT("E"), 5, FVector2D(0.93f, 0.65f) },
	{ TEXT("SpaceBar"), 5, FVector2D(0.86f, 0.79f) },
	{ TEXT("LeftControl"), 5, FVector2D(0.93f, 0.79f) },
	{ TEXT("LeftMouseButton"), 5, FVector2D(0.79f, 0.65f) },
	{ TEXT("R"), 5, FVector2D(0.79f, 0.79f) },
	{ TEXT("F"), 5, FVector2D(0.82f, 0.10f) },
	{ TEXT("F5"), 5, FVector2D(0.70f, 0.10f) },
	{ TEXT("Tab"), 5, FVector2D(0.76f, 0.10f) },
	{ TEXT("Escape"), 5, FVector2D(0.94f, 0.10f) },
	{ TEXT("RightMouseButton"), 5, FVector2D(0.86f, 0.65f) },
	{ TEXT("X"), 5, FVector2D(0.88f, 0.10f) },
	{ TEXT("MouseScrollUp"), 5, FVector2D(0.73f, 0.63f) },
	{ TEXT("MouseScrollDown"), 5, FVector2D(0.73f, 0.79f) },
	{ TEXT("ShiftRight"), 5, FVector2D(0.865f, 0.91f) },
	{ TEXT("Virtual_Accept"), 5, FVector2D(0.36f, 0.91f) },
	{ TEXT("LeftAlt"), 5, FVector2D(0.40f, 0.10f) },
	{ TEXT("Q"), 5, FVector2D(0.46f, 0.10f) },
	{ TEXT("C"), 5, FVector2D(0.52f, 0.10f) },
	{ TEXT("MiddleMouseButton"), 5, FVector2D(0.58f, 0.10f) },
	{ TEXT("Enter"), 5, FVector2D(0.64f, 0.10f) },
};

static bool MigrateButtonAnchor(const FString& LayoutName, int32 SavedLayoutVersion, const FVector2D& DefaultAnchor, FVector2D& InOutAnchor)
{
	for (const FLegacyAnchorEntry& Entry : GLegacyAnchors)
	{
		if (SavedLayoutVersion < Entry.BeforeVersion
			&& LayoutName.Equals(Entry.LayoutName, ESearchCase::IgnoreCase)
			&& InOutAnchor.Equals(Entry.Anchor, 0.002f))
		{
			InOutAnchor = DefaultAnchor;
			return true;
		}
	}
	return false;
}

static FString GetDedicatedTouchConfigPath()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Config"), TEXT("MobileTouchSettings.cfg"));
}

static bool SaveTouchConfigChecked(const FString& Path, const FString& Contents)
{
	IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
	const FString Directory = FPaths::GetPath(Path);
	const FString Temporary = Path + TEXT(".tmp");
	const FString Backup = Path + TEXT(".previous");
	auto Failed = [&Path](const TCHAR* Stage)
	{
		UE_LOG(LogTemp, Error, TEXT("MOBILE_TOUCH_SETTINGS_SAVE_FAILED: stage=%s path=%s"), Stage, *Path);
		return false;
	};
	if (!Files.DirectoryExists(*Directory) && !Files.CreateDirectoryTree(*Directory))
	{
		return Failed(TEXT("create_directory"));
	}
	if (!FFileHelper::SaveStringToFile(Contents, *Temporary, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return Failed(TEXT("write_temporary"));
	}
	FString ReadBack;
	if (!FFileHelper::LoadFileToString(ReadBack, *Temporary) || ReadBack != Contents)
	{
		return Failed(TEXT("verify_temporary"));
	}
	const bool HadPrevious = Files.FileExists(*Path);
	if (HadPrevious)
	{
		if (Files.FileExists(*Backup) && !Files.DeleteFile(*Backup)) { return Failed(TEXT("prepare_backup")); }
		if (!Files.MoveFile(*Backup, *Path)) { return Failed(TEXT("backup_previous")); }
	}
	if (!Files.MoveFile(*Path, *Temporary))
	{
		if (HadPrevious) { Files.MoveFile(*Path, *Backup); }
		return Failed(TEXT("commit"));
	}
	ReadBack.Reset();
	if (!FFileHelper::LoadFileToString(ReadBack, *Path) || ReadBack != Contents)
	{
		// Keep the last good file for the next load; never report a failed write as saved.
		if (HadPrevious && Files.DeleteFile(*Path)) { Files.MoveFile(*Path, *Backup); }
		return Failed(TEXT("verify_committed"));
	}
	return true;
}

bool ContainsTouch(const TSharedPtr<SWidget>& Widget, const FPointerEvent& Event)
{
	if (!Widget.IsValid() || !Widget->GetVisibility().IsVisible()) { return false; }
	const FGeometry& Geometry = Widget->GetCachedGeometry();
	const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
	const FVector2D Size = Geometry.GetLocalSize();
	return Size.X > 0 && Size.Y > 0 && Local.X >= 0 && Local.Y >= 0 && Local.X <= Size.X && Local.Y <= Size.Y;
}
}

void FMobileTouchInput::LoadSettings()
{
	if (bSettingsLoaded) { return; }
	bSettingsLoaded = true;

	if (GConfig && !GGameUserSettingsIni.IsEmpty())
	{
		GConfig->GetFloat(SettingsSection, TEXT("HUDScale"), HudScale, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("ButtonScale"), ButtonScale, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("ButtonOpacity"), ButtonOpacity, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("MovementScale"), MovementScale, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("JoystickDeadZone"), JoystickDeadZone, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("JoystickOpacity"), JoystickOpacity, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("JoystickFloating"), bJoystickFloating, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("JoystickAutoSprint"), bJoystickAutoSprint, GGameUserSettingsIni);
		GConfig->GetVector2D(SettingsSection, TEXT("JoystickAnchor"), JoystickAnchor, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("LookSensitivity"), LookSensitivity, GGameUserSettingsIni);
		GConfig->GetFloat(SettingsSection, TEXT("WheelRate"), WheelRate, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("InvertLookY"), bInvertLookY, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("ShowExtraActions"), bShowExtraActions, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("ToggleCrouch"), bToggleCrouch, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("ToggleZoom"), bToggleZoom, GGameUserSettingsIni);
		GConfig->GetBool(SettingsSection, TEXT("AutoAtvUi"), bAutoAtvUi, GGameUserSettingsIni);

		int32 LayoutVersion = 0;
		GConfig->GetInt(SettingsSection, TEXT("LayoutVersion"), LayoutVersion, GGameUserSettingsIni);
		if (LayoutVersion < 4)
		{
			// v3 stored unused ShowExtraActions=True; start clean with extras hidden unless enabled in v4+.
			bShowExtraActions = false;
		}
		if (LayoutVersion < 6 && FMath::IsNearlyEqual(HudScale, 1.0f, 0.005f))
		{
			HudScale = DefaultHudScale;
		}
		for (FActionButton& Button : ActionButtons)
		{
			if (GConfig->GetVector2D(SettingsSection, *Button.LayoutName, Button.Anchor, GGameUserSettingsIni))
			{
				// Migrate old untouched defaults by LayoutName, retaining positions moved by the player.
				MigrateButtonAnchor(Button.LayoutName, LayoutVersion, Button.DefaultAnchor, Button.Anchor);
			}
			Button.Anchor.X = FMath::Clamp(Button.Anchor.X, 0.04f, 0.96f);
			Button.Anchor.Y = FMath::Clamp(Button.Anchor.Y, 0.06f, 0.94f);
		}
	}

	FString DedicatedPath = GetDedicatedTouchConfigPath();
	if (!FPaths::FileExists(DedicatedPath) && FPaths::FileExists(DedicatedPath + TEXT(".previous")))
	{
		DedicatedPath += TEXT(".previous");
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_TOUCH_SETTINGS_RECOVERY: reading previous committed settings path=%s"), *DedicatedPath);
	}
	if (FPaths::FileExists(DedicatedPath))
	{
		TArray<FString> FileLines;
		if (FFileHelper::LoadFileToStringArray(FileLines, *DedicatedPath))
		{
			int32 CfgLayoutVersion = 0;
			TSet<FString> CfgLoadedButtons;
			for (const FString& RawLine : FileLines)
			{
				FString Line = RawLine;
				Line.TrimStartAndEndInline();
				if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";")) || Line.StartsWith(TEXT("[")))
				{
					continue;
				}
				FString Key, Value;
				if (!Line.Split(TEXT("="), &Key, &Value))
				{
					continue;
				}
				Key.TrimStartAndEndInline();
				Value.TrimStartAndEndInline();

				if (Key.Equals(TEXT("LayoutVersion"), ESearchCase::IgnoreCase))
				{
					CfgLayoutVersion = FCString::Atoi(*Value);
				}
				else if (Key.Equals(TEXT("LookSensitivity"), ESearchCase::IgnoreCase))
				{
					LookSensitivity = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("HudScale"), ESearchCase::IgnoreCase))
				{
					HudScale = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("ButtonScale"), ESearchCase::IgnoreCase))
				{
					ButtonScale = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("ButtonOpacity"), ESearchCase::IgnoreCase))
				{
					ButtonOpacity = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("MovementScale"), ESearchCase::IgnoreCase))
				{
					MovementScale = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("JoystickDeadZone"), ESearchCase::IgnoreCase))
				{
					JoystickDeadZone = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("JoystickOpacity"), ESearchCase::IgnoreCase))
				{
					JoystickOpacity = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("bJoystickFloating"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("JoystickFloating"), ESearchCase::IgnoreCase))
				{
					bJoystickFloating = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("bJoystickAutoSprint"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("JoystickAutoSprint"), ESearchCase::IgnoreCase))
				{
					bJoystickAutoSprint = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("Pos_Joystick"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("JoystickAnchor"), ESearchCase::IgnoreCase))
				{
					FString XStr, YStr;
					if (Value.Split(TEXT(","), &XStr, &YStr))
					{
						JoystickAnchor.X = FCString::Atof(*XStr);
						JoystickAnchor.Y = FCString::Atof(*YStr);
					}
				}
				else if (Key.Equals(TEXT("WheelRate"), ESearchCase::IgnoreCase))
				{
					WheelRate = FCString::Atof(*Value);
				}
				else if (Key.Equals(TEXT("bInvertLookY"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("InvertLookY"), ESearchCase::IgnoreCase))
				{
					bInvertLookY = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("bLeftHanded"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("LeftHanded"), ESearchCase::IgnoreCase))
				{
					// Obsolete legacy key ignored cleanly.
				}
				else if (Key.Equals(TEXT("bShowExtraActions"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("ShowExtraActions"), ESearchCase::IgnoreCase))
				{
					bShowExtraActions = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("bToggleCrouch"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("ToggleCrouch"), ESearchCase::IgnoreCase))
				{
					bToggleCrouch = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("bToggleZoom"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("ToggleZoom"), ESearchCase::IgnoreCase))
				{
					bToggleZoom = Value.ToBool() || Value == TEXT("1");
				}
				else if (Key.Equals(TEXT("bAutoAtvUi"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("AutoAtvUi"), ESearchCase::IgnoreCase))
				{
					bAutoAtvUi = Value.ToBool() || Value == TEXT("1");
				}
				else
				{
					FString ButtonName = Key;
					if (ButtonName.StartsWith(TEXT("Pos_")))
					{
						ButtonName = ButtonName.Mid(4);
					}
					FString XStr, YStr;
					if (Value.Split(TEXT(","), &XStr, &YStr))
					{
						const float X = FCString::Atof(*XStr);
						const float Y = FCString::Atof(*YStr);
						for (FActionButton& Button : ActionButtons)
						{
							if (Button.LayoutName.Equals(ButtonName, ESearchCase::IgnoreCase))
							{
								Button.Anchor.X = FMath::Clamp(X, 0.04f, 0.96f);
								Button.Anchor.Y = FMath::Clamp(Y, 0.06f, 0.94f);
								CfgLoadedButtons.Add(Button.LayoutName);
								break;
							}
						}
					}
				}
			}
			if (CfgLayoutVersion < 4)
			{
				bShowExtraActions = false;
			}
			if (CfgLayoutVersion < 6 && FMath::IsNearlyEqual(HudScale, 1.0f, 0.005f))
			{
				HudScale = DefaultHudScale;
			}
			if (CfgLayoutVersion < CurrentLayoutVersion)
			{
				for (FActionButton& Button : ActionButtons)
				{
					if (CfgLoadedButtons.Contains(Button.LayoutName))
					{
						MigrateButtonAnchor(Button.LayoutName, CfgLayoutVersion, Button.DefaultAnchor, Button.Anchor);
						Button.Anchor.X = FMath::Clamp(Button.Anchor.X, 0.04f, 0.96f);
						Button.Anchor.Y = FMath::Clamp(Button.Anchor.Y, 0.06f, 0.94f);
					}
				}
			}
			UE_LOG(LogTemp, Display, TEXT("MOBILE_TOUCH_SETTINGS_LOADED: path=%s cfgVer=%d buttons=%d scale=%.2f opacity=%.2f sens=%.2f"),
				*DedicatedPath, CfgLayoutVersion, ActionButtons.Num(), HudScale, ButtonOpacity, LookSensitivity);
		}
	}

	HudScale = FMath::Clamp(HudScale, 0.75f, 1.50f);
	ButtonScale = FMath::Clamp(ButtonScale, 0.6f, 1.8f);
	ButtonOpacity = FMath::Clamp(ButtonOpacity, 0.15f, 1.0f);
	MovementScale = FMath::Clamp(MovementScale, 0.6f, 1.8f);
	JoystickDeadZone = FMath::Clamp(JoystickDeadZone, 0.05f, 0.35f);
	JoystickOpacity = FMath::Clamp(JoystickOpacity, 0.15f, 1.0f);
	JoystickAnchor.X = FMath::Clamp(JoystickAnchor.X, 0.08f, 0.92f);
	JoystickAnchor.Y = FMath::Clamp(JoystickAnchor.Y, 0.18f, 0.90f);
	ActiveJoystickAnchor = JoystickAnchor;
	LookSensitivity = FMath::Clamp(LookSensitivity, 0.25f, 2.5f);
	WheelRate = FMath::Clamp(WheelRate, 2.0f, 12.0f);

	ApplyInterfaceScale();
}

void FMobileTouchInput::SaveSettings()
{
	if (GConfig && !GGameUserSettingsIni.IsEmpty())
	{
		GConfig->SetFloat(SettingsSection, TEXT("HUDScale"), HudScale, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("ButtonScale"), ButtonScale, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("ButtonOpacity"), ButtonOpacity, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("MovementScale"), MovementScale, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("JoystickDeadZone"), JoystickDeadZone, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("JoystickOpacity"), JoystickOpacity, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("JoystickFloating"), bJoystickFloating, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("JoystickAutoSprint"), bJoystickAutoSprint, GGameUserSettingsIni);
		GConfig->SetVector2D(SettingsSection, TEXT("JoystickAnchor"), JoystickAnchor, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("LookSensitivity"), LookSensitivity, GGameUserSettingsIni);
		GConfig->SetFloat(SettingsSection, TEXT("WheelRate"), WheelRate, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("InvertLookY"), bInvertLookY, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("ShowExtraActions"), bShowExtraActions, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("ToggleCrouch"), bToggleCrouch, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("ToggleZoom"), bToggleZoom, GGameUserSettingsIni);
		GConfig->SetBool(SettingsSection, TEXT("AutoAtvUi"), bAutoAtvUi, GGameUserSettingsIni);
		GConfig->SetInt(SettingsSection, TEXT("LayoutVersion"), CurrentLayoutVersion, GGameUserSettingsIni);
		for (const FActionButton& Button : ActionButtons)
		{
			GConfig->SetVector2D(SettingsSection, *Button.LayoutName, Button.Anchor, GGameUserSettingsIni);
		}
		GConfig->Flush(false, GGameUserSettingsIni);
	}

	const FString DedicatedPath = GetDedicatedTouchConfigPath();

	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("LayoutVersion=%d"), CurrentLayoutVersion));
	Lines.Add(FString::Printf(TEXT("LookSensitivity=%.4f"), LookSensitivity));
	Lines.Add(FString::Printf(TEXT("HudScale=%.4f"), HudScale));
	Lines.Add(FString::Printf(TEXT("ButtonScale=%.4f"), ButtonScale));
	Lines.Add(FString::Printf(TEXT("ButtonOpacity=%.4f"), ButtonOpacity));
	Lines.Add(FString::Printf(TEXT("MovementScale=%.4f"), MovementScale));
	Lines.Add(FString::Printf(TEXT("JoystickDeadZone=%.4f"), JoystickDeadZone));
	Lines.Add(FString::Printf(TEXT("JoystickOpacity=%.4f"), JoystickOpacity));
	Lines.Add(FString::Printf(TEXT("bJoystickFloating=%d"), bJoystickFloating ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("bJoystickAutoSprint=%d"), bJoystickAutoSprint ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("Pos_Joystick=%.4f,%.4f"), JoystickAnchor.X, JoystickAnchor.Y));
	Lines.Add(FString::Printf(TEXT("WheelRate=%.4f"), WheelRate));
	Lines.Add(FString::Printf(TEXT("bInvertLookY=%d"), bInvertLookY ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("bShowExtraActions=%d"), bShowExtraActions ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("bToggleCrouch=%d"), bToggleCrouch ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("bToggleZoom=%d"), bToggleZoom ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("bAutoAtvUi=%d"), bAutoAtvUi ? 1 : 0));
	for (const FActionButton& Button : ActionButtons)
	{
		Lines.Add(FString::Printf(TEXT("Pos_%s=%.4f,%.4f"), *Button.LayoutName, Button.Anchor.X, Button.Anchor.Y));
	}
	const FString OutText = FString::Join(Lines, TEXT("\n")) + TEXT("\n");
	if (!SaveTouchConfigChecked(DedicatedPath, OutText)) { return; }

	UE_LOG(LogTemp, Display, TEXT("MOBILE_TOUCH_SETTINGS_SAVED: verifiedReadback=1 path=%s buttons=%d scale=%.2f btnScale=%.2f opacity=%.2f joyScale=%.2f joyFloat=%d sens=%.2f"),
		*DedicatedPath, ActionButtons.Num(), HudScale, ButtonScale, ButtonOpacity, MovementScale, bJoystickFloating ? 1 : 0, LookSensitivity);
}

void FMobileTouchInput::ResetSettings()
{
	HudScale = DefaultHudScale;
	ButtonScale = MovementScale = LookSensitivity = 1.0f;
	ButtonOpacity = 0.56f;
	JoystickDeadZone = 0.15f;
	JoystickOpacity = 0.65f;
	bJoystickFloating = true;
	bJoystickAutoSprint = true;
	JoystickAnchor = DefaultJoystickAnchor;
	ActiveJoystickAnchor = JoystickAnchor;
	WheelRate = 5.0f;
	bInvertLookY = false;
	bShowExtraActions = false;
	bToggleCrouch = true;
	bToggleZoom = true;
	bAutoAtvUi = true;
	bCrouchToggled = false;
	bZoomToggled = false;
	for (FActionButton& Button : ActionButtons) { Button.Anchor = Button.DefaultAnchor; }
	ApplyButtonLayout();
	UpdateActionOverlay(Controller.Get());
	ApplyInterfaceScale();
	HudRefreshElapsed = 1.0f;
	SaveSettings();
}

void FMobileTouchInput::FinishLayoutEditing()
{
	ResetInput();
	bEditingLayout = false;
	GLayoutEditingActive = false;
	if (NativeSettingsOwner.IsValid()) { NativeSettingsOwner->SetVisibility(OriginalSettingsVisibility); }
	SaveSettings();
}

void UVotVMobileSettingsHook::HandleClicked()
{
	if (OnClickedCallback)
	{
		OnClickedCallback();
	}
}

void FMobileTouchInput::BuildSettingsPanel(UUserWidget* Owner)
{
	if (!Owner || !Owner->WidgetTree) { return; }
	// Always resync PendingGraphics when the settings UI opens so reopening without prior Apply never shows stale state.
	*PendingGraphics = GetMobileGraphicsSettings();

	// Restore visibility of built-in FPS and Screen Resolution (r.setRes now maps cleanly to r.ScreenPercentage).
	for (const FName Name : {FName(TEXT("setting_FPS")), FName(TEXT("setting_Screenresolution"))})
	{
		if (UWidget* Row = Owner->GetWidgetFromName(Name)) { Row->SetVisibility(ESlateVisibility::Visible); }
	}
	// Hide PC-only desktop stubs that cannot function on Android so players never hit dead controls.
	for (const FName DesktopStub : {
		FName(TEXT("setting_toggleFullscreen")),
		FName(TEXT("setting_rhi")),
		FName(TEXT("setting_rhiTest")),
		FName(TEXT("setting_HDRen")),
		FName(TEXT("setting_HDRgam")),
		FName(TEXT("setting_HDRnits")),
		FName(TEXT("setting_HDRoutput")),
		FName(TEXT("setting_VSync")),
		FName(TEXT("setting_openAssetsFolder")),
		FName(TEXT("setting_setCustomAssetsFolder")),
		FName(TEXT("setting_superscreenshotRes"))
	})
	{
		if (UWidget* Row = Owner->GetWidgetFromName(DesktopStub)) { Row->SetVisibility(ESlateVisibility::Collapsed); }
	}

	const TSharedRef<bool> Alive = AliveFlag;
	const TSharedRef<FMobileGraphicsSettings> Gfx = PendingGraphics;

	if (NativeSettingsOwner.Get() != Owner)
	{
		if (HookedApplyButton.IsValid() && GameApplyHook.IsValid())
		{
			HookedApplyButton->OnClicked.RemoveDynamic(GameApplyHook.Get(), &UVotVMobileSettingsHook::HandleClicked);
		}
		HookedApplyButton.Reset();
		if (NativeSettingsHost.IsValid())
		{
			NativeSettingsHost->SetContent(SNullWidget::NullWidget);
			NativeSettingsHost.Reset();
		}
		if (NativeGraphicsHost.IsValid())
		{
			NativeGraphicsHost->SetContent(SNullWidget::NullWidget);
			NativeGraphicsHost.Reset();
		}
	}

	if (UButton* GameApplyButton = Cast<UButton>(Owner->GetWidgetFromName(TEXT("button_apply"))))
	{
		if (HookedApplyButton.Get() != GameApplyButton)
		{
			if (HookedApplyButton.IsValid() && GameApplyHook.IsValid())
			{
				HookedApplyButton->OnClicked.RemoveDynamic(GameApplyHook.Get(), &UVotVMobileSettingsHook::HandleClicked);
			}
			if (!GameApplyHook.IsValid())
			{
				GameApplyHook.Reset(NewObject<UVotVMobileSettingsHook>(GetTransientPackage()));
			}
			GameApplyHook->OnClickedCallback = [this, Alive, Gfx]()
			{
				if (!*Alive) { return; }
				NotifyGameGraphicsApplied();
				*Gfx = GetMobileGraphicsSettings();
			};
			GameApplyButton->OnClicked.RemoveDynamic(GameApplyHook.Get(), &UVotVMobileSettingsHook::HandleClicked);
			GameApplyButton->OnClicked.AddDynamic(GameApplyHook.Get(), &UVotVMobileSettingsHook::HandleClicked);
			HookedApplyButton = GameApplyButton;
		}
	}

	const bool bCurrentRussian = IsVotvRussianLanguage();
	const bool bLangChanged = (bSettingsPanelRussian != bCurrentRussian);
	const bool bUiBuilt = !bLangChanged && NativeSettingsHost.IsValid() && NativeSettingsOwner.Get() == Owner && NativeSettingsHost->GetParent();
	const bool bGfxBuilt = !bLangChanged && NativeGraphicsHost.IsValid() && NativeSettingsOwner.Get() == Owner && NativeGraphicsHost->GetParent();
	if (!bUiBuilt && NativeSettingsHost.IsValid())
	{
		if (UPanelWidget* Parent = NativeSettingsHost->GetParent()) { Parent->RemoveChild(NativeSettingsHost.Get()); }
		NativeSettingsHost->SetContent(SNullWidget::NullWidget);
		NativeSettingsHost.Reset();
	}
	if (!bGfxBuilt && NativeGraphicsHost.IsValid())
	{
		if (UPanelWidget* Parent = NativeGraphicsHost->GetParent()) { Parent->RemoveChild(NativeGraphicsHost.Get()); }
		NativeGraphicsHost->SetContent(SNullWidget::NullWidget);
		NativeGraphicsHost.Reset();
	}
	if (bUiBuilt && bGfxBuilt) { return; }

	UVerticalBox* Container = Cast<UVerticalBox>(Owner->GetWidgetFromName(TEXT("VerticalBox_3")));
	UExpandableArea* EaGraphics = Cast<UExpandableArea>(Owner->GetWidgetFromName(TEXT("EA_graphics")));
	UVerticalBox* GraphicsContainer = EaGraphics ? Cast<UVerticalBox>(EaGraphics->GetContentForSlot(TEXT("BodyContent"))) : nullptr;
	if (!GraphicsContainer) { GraphicsContainer = Cast<UVerticalBox>(Owner->GetWidgetFromName(TEXT("VerticalBox"))); }
	if (!GraphicsContainer) { GraphicsContainer = Container; }
	if (!Container && !GraphicsContainer) { return; }

	// Reuse the actual game's font, slider brushes and button style. The additional
	// rows live inside Game -> UI settings; no separate window or Blueprint replacement.
	bool bFoundStyle = false;
	for (const TWeakObjectPtr<UUserWidget>& WeakRow : GetMobileRenderCandidates().SettingsRows)
	{
		UUserWidget* Row = WeakRow.Get();
		if (!Row || Row->GetWorld() != Owner->GetWorld()) { continue; }
		USlider* Slider = Cast<USlider>(Row->GetWidgetFromName(TEXT("slider_v_flo")));
		UTextBlock* Label = Cast<UTextBlock>(Row->GetWidgetFromName(TEXT("textv")));
		if (!Slider || !Label) { continue; }
		*SettingsSliderStyle = Slider->WidgetStyle;
		SettingsBarColor = Slider->SliderBarColor;
		SettingsThumbColor = Slider->SliderHandleColor;
		SettingsFont = Label->Font;
		if (SettingsFont.Size <= 0) { SettingsFont.Size = 16; }
		SettingsTextColor = Label->ColorAndOpacity;

		// Prefer the framed Button_button (not transparent Button_hover) to match VotV rows/apply buttons.
		UButton* StyledButton = Cast<UButton>(Row->GetWidgetFromName(TEXT("Button_button")));
		if (!StyledButton)
		{
			StyledButton = Cast<UButton>(Owner->GetWidgetFromName(TEXT("button_apply")));
		}
		if (!StyledButton)
		{
			TArray<UWidget*> RowWidgets;
			if (Row->WidgetTree) { Row->WidgetTree->GetAllWidgets(RowWidgets); }
			for (UWidget* Widget : RowWidgets)
			{
				if (UButton* Button = Cast<UButton>(Widget))
				{
					if (Button->GetFName() != TEXT("Button_hover")) { StyledButton = Button; break; }
				}
			}
		}
		if (StyledButton) { *SettingsButtonStyle = StyledButton->WidgetStyle; }

		if (UTextBlock* ButtonTextWidget = Cast<UTextBlock>(Row->GetWidgetFromName(TEXT("text_button"))))
		{
			SettingsButtonFont = ButtonTextWidget->Font;
			SettingsButtonTextColor = ButtonTextWidget->ColorAndOpacity;
		}
		else
		{
			SettingsButtonFont = SettingsFont;
			SettingsButtonTextColor = FLinearColor(1.0f, 0.22f, 0.0f, 1.0f);
		}
		SettingsButtonFont.Size = FMath::Clamp(SettingsButtonFont.Size > 0 ? SettingsButtonFont.Size : 12, 12, 14);
		SettingsSectionColor = FLinearColor(1.0f, 0.40f, 0.0f, 1.0f);

		bFoundStyle = true;
		break;
	}
	if (!bFoundStyle) { return; }

	const TSharedRef<FSliderStyle> PanelSliderStyle = MakeShared<FSliderStyle>(*SettingsSliderStyle);
	const TSharedRef<FButtonStyle> PanelButtonStyle = MakeShared<FButtonStyle>(*SettingsButtonStyle);

	FSlateFontInfo ValueFont = SettingsFont;
	ValueFont.Size = FMath::Max(13, SettingsFont.Size - 1);
	FSlateFontInfo HeaderFont = SettingsFont;
	HeaderFont.Size = FMath::Max(18, SettingsFont.Size + 2);
	FSlateFontInfo SectionFont = SettingsFont;
	SectionFont.Size = FMath::Max(16, SettingsFont.Size + 1);
	FSlateFontInfo HintFont = SettingsFont;
	HintFont.Size = FMath::Max(11, SettingsFont.Size - 4);
	const FSlateColor HintTextColor(FLinearColor(0.76f, 0.76f, 0.76f, 0.90f));
	const FLinearColor DividerColor(1.0f, 1.0f, 1.0f, 0.08f);

	const TFunction<void()> ApplyAndSyncGraphics = [Alive, Gfx]()
	{
		if (!*Alive) { return; }
		ApplyMobileGraphicsSettings(*Gfx);
		*Gfx = GetMobileGraphicsSettings();
	};

	auto AddSectionTitle = [SectionFont, this](TSharedRef<SVerticalBox> TargetRows, const TCHAR* Title, float TopPadding)
	{
		TargetRows->AddSlot().AutoHeight().Padding(FMargin(16, TopPadding, 16, 6))
		[
			SNew(STextBlock).Text(FText::FromString(Title))
			.Font(SectionFont).ColorAndOpacity(SettingsSectionColor)
		];
	};

	auto AddSettingRow = [this, DividerColor](TSharedRef<SVerticalBox> TargetRows, const TCHAR* LabelText, TSharedRef<SWidget> RightControl)
	{
		TargetRows->AddSlot().AutoHeight().Padding(FMargin(24, 0, 16, 0))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(0, 5))
			[
				SNew(SBox).MinDesiredHeight(34.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(0.54f).VAlign(VAlign_Center).Padding(0, 0, 12, 0)
					[
						SNew(STextBlock).Text(FText::FromString(LabelText))
						.Font(SettingsFont).ColorAndOpacity(SettingsTextColor).AutoWrapText(true)
					]
					+ SHorizontalBox::Slot().FillWidth(0.46f).VAlign(VAlign_Center)
					[
						RightControl
					]
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).HeightOverride(1.0f)
				[
					SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor(DividerColor).Padding(FMargin(0.0f))
				]
			]
		];
	};

	auto AddSliderRow = [this, Alive, PanelSliderStyle, ValueFont, AddSettingRow](
		TSharedRef<SVerticalBox> TargetRows,
		const TCHAR* LabelText,
		TFunction<float()> GetVal,
		TFunction<void(float)> SetVal,
		float Min,
		float Max,
		bool bPercent = true,
		bool bLive = true,
		TFunction<void()> OnStepChanged = nullptr,
		TFunction<FString(float)> CustomFormat = nullptr)
	{
	TSharedRef<float> LastSaved = MakeShared<float>(GetVal());
	const float ValueColWidth = CustomFormat ? 188.0f : 72.0f;
	TSharedRef<SWidget> SliderControl = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0, 0, 10, 0)
			[
				SNew(SSlider).Style(&(*PanelSliderStyle)).SliderBarColor(SettingsBarColor).SliderHandleColor(SettingsThumbColor)
				.Value_Lambda([Alive, GetVal, Min, Max]()
				{
					if (!*Alive) { return 0.0f; }
					return FMath::Clamp((GetVal() - Min) / (Max - Min), 0.0f, 1.0f);
				})
				.OnValueChanged_Lambda([this, Alive, PanelSliderStyle, GetVal, SetVal, Min, Max, bLive, LastSaved, OnStepChanged](float Position)
				{
					if (!*Alive) { return; }
					const float Raw = FMath::Lerp(Min, Max, Position);
					if (bLive)
					{
						SetVal(Raw);
						ApplyInterfaceScale();
						ApplyButtonLayout();
						HudRefreshElapsed = 1.0f;
						if (FMath::Abs(Raw - *LastSaved) >= 0.02f)
						{
							*LastSaved = Raw;
							SaveSettings();
						}
					}
					else
					{
						const float Before = GetVal();
						const float Stepped = (Max - Min) >= 20.0f
							? FMath::Clamp(FMath::RoundToFloat(Raw / 5.0f) * 5.0f, Min, Max)
							: FMath::Clamp(FMath::RoundToFloat(Raw * 20.0f) / 20.0f, Min, Max);
						SetVal(Stepped);
						if (OnStepChanged && !FMath::IsNearlyEqual(Stepped, Before, 0.001f))
						{
							*LastSaved = Stepped;
							OnStepChanged();
						}
					}
				})
				.OnMouseCaptureEnd_Lambda([this, Alive, bLive, GetVal, LastSaved]()
				{
					if (!*Alive) { return; }
					*LastSaved = GetVal();
					if (bLive) { SaveSettings(); }
				})
				.OnControllerCaptureEnd_Lambda([this, Alive, bLive, GetVal, LastSaved]()
				{
					if (!*Alive) { return; }
					*LastSaved = GetVal();
					if (bLive) { SaveSettings(); }
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(ValueColWidth).HAlign(HAlign_Right).VAlign(VAlign_Center)
				[
					SNew(STextBlock).Font(ValueFont).ColorAndOpacity(SettingsTextColor)
					.Justification(ETextJustify::Right)
					.Text_Lambda([Alive, GetVal, bPercent, CustomFormat]()
					{
						if (!*Alive) { return FText::GetEmpty(); }
						const float Cur = GetVal();
						if (CustomFormat)
						{
							return FText::FromString(CustomFormat(Cur));
						}
						return FText::FromString(bPercent
							? FString::Printf(TEXT("%d%%"), FMath::RoundToInt(Cur * 100))
							: (IsVotvRussianLanguage()
								? FString::Printf(TEXT("%d/с"), FMath::RoundToInt(Cur))
								: FString::Printf(TEXT("%d/s"), FMath::RoundToInt(Cur))));
					})
				]
			];
		AddSettingRow(TargetRows, LabelText, SliderControl);
	};

	auto AddTouchSlider = [this, Alive, AddSliderRow](
		TSharedRef<SVerticalBox> TargetRows,
		const TCHAR* LabelText,
		float FMobileTouchInput::*Member,
		float Min,
		float Max,
		bool bPercent = true)
	{
		AddSliderRow(
			TargetRows,
			LabelText,
			[this, Alive, Member]() { return *Alive ? (this->*Member) : 0.0f; },
			[this, Alive, Member](float V) { if (*Alive) { this->*Member = V; } },
			Min,
			Max,
			bPercent);
	};

	auto AddGraphicsSlider = [Alive, Gfx, AddSliderRow](
		TSharedRef<SVerticalBox> TargetRows,
		const TCHAR* LabelText,
		float FMobileGraphicsSettings::*Member,
		float Min,
		float Max,
		TFunction<void()> OnStepChanged,
		TFunction<FString(float)> CustomFormat = nullptr)
	{
		AddSliderRow(
			TargetRows,
			LabelText,
			[Alive, Member]() { return *Alive ? (GetMobileGraphicsSettings().*Member) : 0.0f; },
			[Alive, Gfx, Member](float V) { if (*Alive) { *Gfx = GetMobileGraphicsSettings(); (*Gfx).*Member = V; } },
			Min,
			Max,
			true,
			false,
			OnStepChanged,
			CustomFormat);
	};

	auto AddOptionRow = [this, Alive, PanelButtonStyle, AddSettingRow](
		TSharedRef<SVerticalBox> TargetRows,
		const TCHAR* LabelText,
		TFunction<FString()> GetText,
		TFunction<void()> OnClick)
	{
		TSharedRef<SWidget> ButtonControl = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).MinDesiredWidth(232.0f).HeightOverride(34.0f)
				[
					SNew(SButton).ButtonStyle(&(*PanelButtonStyle)).IsFocusable(false)
					.ContentPadding(FMargin(12, 2))
					.HAlign(HAlign_Center).VAlign(VAlign_Center)
					.OnClicked_Lambda([Alive, PanelButtonStyle, OnClick]()
					{
						if (*Alive) { OnClick(); }
						return FReply::Handled();
					})
					[
						SNew(STextBlock).Font(SettingsButtonFont).ColorAndOpacity(SettingsButtonTextColor)
						.Justification(ETextJustify::Center)
						.Text_Lambda([Alive, GetText]()
						{
							return *Alive ? FText::FromString(GetText()) : FText::GetEmpty();
						})
					]
				]
			];
		AddSettingRow(TargetRows, LabelText, ButtonControl);
	};

	auto MakeActionButton = [this, Alive, PanelButtonStyle](const TCHAR* LabelText, float MinWidth, TFunction<void()> OnClick) -> TSharedRef<SWidget>
	{
		return SNew(SBox).MinDesiredWidth(MinWidth).HeightOverride(36.0f)
		[
			SNew(SButton).ButtonStyle(&(*PanelButtonStyle)).IsFocusable(false)
			.ContentPadding(FMargin(14, 4))
			.HAlign(HAlign_Center).VAlign(VAlign_Center)
			.OnClicked_Lambda([Alive, PanelButtonStyle, OnClick]()
			{
				if (*Alive) { OnClick(); }
				return FReply::Handled();
			})
			[
				SNew(STextBlock).Text(FText::FromString(LabelText))
				.Font(SettingsButtonFont).ColorAndOpacity(SettingsButtonTextColor)
				.Justification(ETextJustify::Center)
			]
		];
	};

	if (!bUiBuilt && Container)
	{
		UNativeWidgetHost* Host = NewObject<UNativeWidgetHost>(Owner->WidgetTree,
			MakeUniqueObjectName(Owner->WidgetTree, UNativeWidgetHost::StaticClass(), TEXT("VotVMobileSettings")));
		TSharedRef<SVerticalBox> UiRows = SNew(SVerticalBox);

		AddSectionTitle(UiRows, VotvMobText(TEXT("ДЖОЙСТИК ДВИЖЕНИЯ"), TEXT("MOVEMENT JOYSTICK")), 12.0f);
		AddOptionRow(UiRows, VotvMobText(TEXT("Режим джойстика"), TEXT("Joystick Mode")),
			[this, Alive]() { return (*Alive && bJoystickFloating) ? FString(VotvMobText(TEXT("Плавающий"), TEXT("Floating"))) : FString(VotvMobText(TEXT("Фиксированный"), TEXT("Fixed"))); },
			[this, Alive]()
			{
				if (!*Alive) { return; }
				bJoystickFloating = !bJoystickFloating;
				ActiveJoystickAnchor = JoystickAnchor;
				UpdateJoystickVisualSlot();
				SaveSettings();
			});
		AddTouchSlider(UiRows, VotvMobText(TEXT("Размер джойстика"), TEXT("Joystick Size")), &FMobileTouchInput::MovementScale, 0.6f, 1.8f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Мёртвая зона джойстика"), TEXT("Joystick Deadzone")), &FMobileTouchInput::JoystickDeadZone, 0.05f, 0.35f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Непрозрачность джойстика"), TEXT("Joystick Opacity")), &FMobileTouchInput::JoystickOpacity, 0.15f, 1.0f);
		AddOptionRow(UiRows, VotvMobText(TEXT("Авто-бег вперёд на джойстике"), TEXT("Joystick Forward Auto-Sprint")),
			[this, Alive]() { return (*Alive && bJoystickAutoSprint) ? FString(VotvMobText(TEXT("Вкл"), TEXT("On"))) : FString(VotvMobText(TEXT("Выкл"), TEXT("Off"))); },
			[this, Alive]()
			{
				if (!*Alive) { return; }
				bJoystickAutoSprint = !bJoystickAutoSprint;
				if (!bJoystickAutoSprint) { bJoystickSprinting = false; }
				SaveSettings();
			});

		AddSectionTitle(UiRows, VotvMobText(TEXT("ИНТЕРФЕЙС, КНОПКИ И КАМЕРА"), TEXT("INTERFACE, BUTTONS & CAMERA")), 14.0f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Размер интерфейса и HUD"), TEXT("UI & HUD Scale")), &FMobileTouchInput::HudScale, 0.75f, 1.50f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Размер кнопок"), TEXT("Button Size")), &FMobileTouchInput::ButtonScale, 0.6f, 1.8f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Непрозрачность кнопок"), TEXT("Button Opacity")), &FMobileTouchInput::ButtonOpacity, 0.15f, 1.0f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Чувствительность камеры"), TEXT("Camera Sensitivity")), &FMobileTouchInput::LookSensitivity, 0.25f, 2.5f);
		AddTouchSlider(UiRows, VotvMobText(TEXT("Скорость колёсика при удержании"), TEXT("Hold Scroll Wheel Speed")), &FMobileTouchInput::WheelRate, 2.0f, 12.0f, false);
		AddOptionRow(UiRows, VotvMobText(TEXT("Инверсия камеры Y"), TEXT("Invert Camera Y")),
			[this, Alive]() { return (*Alive && bInvertLookY) ? FString(VotvMobText(TEXT("Вкл"), TEXT("On"))) : FString(VotvMobText(TEXT("Выкл"), TEXT("Off"))); },
			[this, Alive]() { if (!*Alive) { return; } bInvertLookY = !bInvertLookY; SaveSettings(); });
		AddOptionRow(UiRows, VotvMobText(TEXT("Режим приседа (Ctrl)"), TEXT("Crouch Mode (Ctrl)")),
			[this, Alive]() { return (*Alive && bToggleCrouch) ? FString(VotvMobText(TEXT("Тумблер"), TEXT("Toggle"))) : FString(VotvMobText(TEXT("Удержание"), TEXT("Hold"))); },
			[this, Alive]()
			{
				if (!*Alive) { return; }
				bToggleCrouch = !bToggleCrouch;
				if (!bToggleCrouch && bCrouchToggled)
				{
					bCrouchToggled = false;
					SetKey(Controller.Get(), EKeys::LeftControl, false, bCrouchKeyDown);
				}
				SaveSettings();
			});
		AddOptionRow(UiRows, VotvMobText(TEXT("Режим зума (X)"), TEXT("Zoom Mode (X)")),
			[this, Alive]() { return (*Alive && bToggleZoom) ? FString(VotvMobText(TEXT("Тумблер"), TEXT("Toggle"))) : FString(VotvMobText(TEXT("Удержание"), TEXT("Hold"))); },
			[this, Alive]()
			{
				if (!*Alive) { return; }
				bToggleZoom = !bToggleZoom;
				if (!bToggleZoom && bZoomToggled)
				{
					bZoomToggled = false;
					SetKey(Controller.Get(), EKeys::X, false, bZoomKeyDown);
				}
				SaveSettings();
			});
		AddOptionRow(UiRows, VotvMobText(TEXT("Авто-интерфейс ATV (квадроцикл)"), TEXT("Auto ATV Driving UI")),
			[this, Alive]() { return (*Alive && bAutoAtvUi) ? FString(VotvMobText(TEXT("Вкл"), TEXT("On"))) : FString(VotvMobText(TEXT("Выкл"), TEXT("Off"))); },
			[this, Alive]() { if (!*Alive) { return; } bAutoAtvUi = !bAutoAtvUi; SaveSettings(); });
		AddOptionRow(UiRows, VotvMobText(TEXT("Доп. кнопки (Alt / Q / C / СКМ / Ввод)"), TEXT("Extra Buttons (Alt / Q / C / MMB / Enter)")),
			[this, Alive]() { return (*Alive && bShowExtraActions) ? FString(VotvMobText(TEXT("Вкл"), TEXT("On"))) : FString(VotvMobText(TEXT("Выкл"), TEXT("Off"))); },
			[this, Alive]()
			{
				if (!*Alive) { return; }
				bShowExtraActions = !bShowExtraActions;
				UpdateActionOverlay(Controller.IsValid() ? Controller.Get() : (NativeSettingsOwner.IsValid() ? NativeSettingsOwner->GetOwningPlayer() : nullptr));
				SaveSettings();
			});

		UiRows->AddSlot().AutoHeight().Padding(FMargin(24, 8, 16, 4))
		[
			SNew(STextBlock).Text(FText::FromString(VotvMobText(
				TEXT("В редакторе раскладки можно перетаскивать и кнопки, и сам джойстик. В плавающем режиме джойстик появляется под пальцем в левой половине экрана; при упоре вперёд включается авто-бег."),
				TEXT("In Layout Editor you can drag both buttons and the joystick. In Floating mode the joystick appears under your finger on the left half of the screen; pushing fully forward triggers auto-sprint."))))
			.Font(HintFont).ColorAndOpacity(HintTextColor).AutoWrapText(true)
		];
		UiRows->AddSlot().AutoHeight().Padding(FMargin(24, 6, 16, 10))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 10, 0)
			[
				MakeActionButton(VotvMobText(TEXT("Переместить кнопки и джойстик"), TEXT("Move Buttons & Joystick")), 250.0f, [this, Alive]()
				{
					if (*Alive && NativeSettingsOwner.IsValid())
					{
						ResetInput();
						OriginalSettingsVisibility = NativeSettingsOwner->GetVisibility();
						NativeSettingsOwner->SetVisibility(ESlateVisibility::Collapsed);
						bEditingLayout = true;
						GLayoutEditingActive = true;
						SaveSettings();
					}
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 10, 0)
			[
				MakeActionButton(VotvMobText(TEXT("Сбросить HUD"), TEXT("Reset HUD")), 160.0f, [this, Alive]() { if (*Alive) { ResetSettings(); } })
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				MakeActionButton(VotvMobText(TEXT("Сохранить"), TEXT("Save")), 150.0f, [this, Alive]() { if (*Alive) { SaveSettings(); } })
			]
		];

		Host->SetContent(SNew(SExpandableArea).InitiallyCollapsed(false).Padding(FMargin(8, 6))
			.BorderImage(FCoreStyle::Get().GetBrush("NoBrush"))
			.BodyBorderBackgroundColor(FLinearColor::Transparent)
			.HeaderContent()
			[
				SNew(STextBlock).Text(FText::FromString(VotvMobText(TEXT("НАСТРОЙКИ УСТРОЙСТВА — ИНТЕРФЕЙС"), TEXT("DEVICE SETTINGS — INTERFACE"))))
				.Font(HeaderFont).ColorAndOpacity(SettingsSectionColor)
			]
			.BodyContent()[UiRows]);
		if (Container->AddChild(Host))
		{
			NativeSettingsHost = Host;
		}
	}

	if (!bGfxBuilt && GraphicsContainer)
	{
		UNativeWidgetHost* GfxHost = NewObject<UNativeWidgetHost>(Owner->WidgetTree,
			MakeUniqueObjectName(Owner->WidgetTree, UNativeWidgetHost::StaticClass(), TEXT("VotVMobileGraphicsSettings")));
		TSharedRef<SVerticalBox> GfxRows = SNew(SVerticalBox);

		AddSectionTitle(GfxRows, VotvMobText(TEXT("ЭКРАН И ГРАФИКА"), TEXT("DISPLAY & GRAPHICS")), 10.0f);
		GfxRows->AddSlot().AutoHeight().Padding(FMargin(24, 0, 16, 4))
		[
			SNew(STextBlock)
			.Text_Lambda([Alive]()
			{
				return *Alive ? FText::FromString(GetMobileDeviceShortLabel()) : FText::GetEmpty();
			})
			.Font(HintFont).ColorAndOpacity(HintTextColor).AutoWrapText(true)
		];
		const FString PrevCrashNotice = GetMobilePreviousCrashShortNotice();
		if (!PrevCrashNotice.IsEmpty())
		{
			GfxRows->AddSlot().AutoHeight().Padding(FMargin(24, 0, 16, 6))
			[
				SNew(STextBlock)
				.Text(FText::FromString(PrevCrashNotice))
				.Font(HintFont).ColorAndOpacity(FSlateColor(FLinearColor(1.0f, 0.72f, 0.22f, 0.96f))).AutoWrapText(true)
			];
		}
		const TFunction<void()> ApplyCustomGraphics = [Alive, Gfx, ApplyAndSyncGraphics]()
		{
			if (!*Alive) { return; }
			Gfx->QualityPreset = 4;
			ApplyAndSyncGraphics();
		};
		AddOptionRow(GfxRows, VotvMobText(TEXT("Разрешение экрана"), TEXT("Display Resolution")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				const int32 Mode = GetMobileGraphicsSettings().DisplayScaleMode;
				const FIntPoint Native = GetMobileNativeViewportSize();
				const TCHAR* ModeLabel = nullptr;
				switch (Mode)
				{
				case 1: ModeLabel = TEXT("1080p"); break;
				case 2: ModeLabel = TEXT("1440p"); break;
				case 3: ModeLabel = VotvMobText(TEXT("Макс."), TEXT("Native")); break;
				default: ModeLabel = TEXT("720p"); break;
				}
				return FString::Printf(TEXT("%s (%dx%d)"), ModeLabel, Native.X, Native.Y);
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->DisplayScaleMode = (Gfx->DisplayScaleMode + 1) % 4;
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Полосы у выреза и краёв"), TEXT("Cutout & Screen Edges")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				return GetMobileGraphicsSettings().bExpandCutout
					? FString(VotvMobText(TEXT("Весь экран (Без полос)"), TEXT("Full Screen (No Bars)")))
					: FString(VotvMobText(TEXT("С рамкой у выреза"), TEXT("Notch Safe Margin")));
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->bExpandCutout = !Gfx->bExpandCutout;
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Чёрные рамки (Меню и камеры)"), TEXT("Black Bars (Menu & Cams)")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				return GetMobileGraphicsSettings().bUnlockAspectRatio
					? FString(VotvMobText(TEXT("Убраны (Весь экран)"), TEXT("Removed (Full Screen)")))
					: FString(VotvMobText(TEXT("Как в оригинале"), TEXT("Original Bars")));
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->bUnlockAspectRatio = !Gfx->bUnlockAspectRatio;
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Профиль графики"), TEXT("Graphics Preset")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().QualityPreset)
				{
				case 0: return FString(VotvMobText(TEXT("Минимум (FPS)"), TEXT("Minimum (FPS)")));
				case 2: return FString(VotvMobText(TEXT("Оригинал"), TEXT("Original")));
				case 3: return FString(VotvMobText(TEXT("Из настроек игры"), TEXT("From Game Settings")));
				case 4: return FString(VotvMobText(TEXT("Свои"), TEXT("Custom")));
				default: return FString(VotvMobText(TEXT("Баланс (рек.)"), TEXT("Balanced (Rec.)")));
				}
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->QualityPreset = Gfx->QualityPreset >= 3 ? 0 : Gfx->QualityPreset + 1;
				if (Gfx->QualityPreset <= 2)
				{
					ApplyQualityPresetToSettings(Gfx->QualityPreset, *Gfx);
				}
				ApplyAndSyncGraphics();
			});
		AddGraphicsSlider(GfxRows, VotvMobText(TEXT("Разрешение 3D"), TEXT("3D Resolution")), &FMobileGraphicsSettings::RenderScale, 0.45f, 1.00f, ApplyCustomGraphics,
			[](float Scale)
			{
				const FIntPoint Native = GetMobileNativeViewportSize();
				const int32 W = FMath::Max(160, FMath::RoundToInt(Native.X * Scale));
				const int32 H = FMath::Max(90, FMath::RoundToInt(Native.Y * Scale));
				return FString::Printf(TEXT("%d%% (%dx%d)"), FMath::RoundToInt(Scale * 100.0f), W, H);
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Тени"), TEXT("Shadows")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().ShadowLevel)
				{
				case 0: return FString(VotvMobText(TEXT("Откл"), TEXT("Off")));
				case 2: return FString(VotvMobText(TEXT("Средние"), TEXT("Medium")));
				case 3: return FString(VotvMobText(TEXT("Высокие"), TEXT("High")));
				default: return FString(VotvMobText(TEXT("Низкие"), TEXT("Low")));
				}
			},
			[Alive, Gfx, ApplyCustomGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->ShadowLevel = (Gfx->ShadowLevel + 1) % 4;
				ApplyCustomGraphics();
			});
		AddGraphicsSlider(GfxRows, VotvMobText(TEXT("Дальность отрисовки"), TEXT("View Distance")), &FMobileGraphicsSettings::ViewDistanceScale, 0.25f, 1.00f, ApplyCustomGraphics,
			[](float Scale)
			{
				const int32 Pct = FMath::RoundToInt(Scale * 100.0f);
				if (Scale >= 0.99f)
				{
					return IsVotvRussianLanguage()
						? FString::Printf(TEXT("%d%% (ПК)"), Pct)
						: FString::Printf(TEXT("%d%% (PC)"), Pct);
				}
				const float T = FMath::Clamp((Scale - 0.25f) / 0.75f, 0.0f, 1.0f);
				const int32 Meters = FMath::RoundToInt(FMath::Lerp(90.0f, 650.0f, FMath::Pow(T, 1.35f)));
				return IsVotvRussianLanguage()
					? FString::Printf(TEXT("%d%% (~%d м)"), Pct, Meters)
					: FString::Printf(TEXT("%d%% (~%d m)"), Pct, Meters);
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Счётчик FPS и ОЗУ"), TEXT("FPS & RAM Overlay")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().PerfOverlayMode)
				{
				case 1: return FString(VotvMobText(TEXT("Только ОЗУ"), TEXT("RAM Only")));
				case 2: return FString(VotvMobText(TEXT("FPS + ОЗУ"), TEXT("FPS + RAM")));
				default: return FString(VotvMobText(TEXT("Выкл (нативный FPS)"), TEXT("Off (Native FPS)")));
				}
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->PerfOverlayMode = (Gfx->PerfOverlayMode + 1) % 3;
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Трава и листва"), TEXT("Grass & Foliage")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().FoliageLevel)
				{
				case 0: return FString(VotvMobText(TEXT("Откл"), TEXT("Off")));
				case 1: return FString(VotvMobText(TEXT("Минимум"), TEXT("Minimum")));
				case 3: return FString(VotvMobText(TEXT("Полная"), TEXT("Full")));
				default: return FString(VotvMobText(TEXT("Средне"), TEXT("Medium")));
				}
			},
			[Alive, Gfx, ApplyCustomGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->FoliageLevel = (Gfx->FoliageLevel + 1) % 4;
				ApplyCustomGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Эффекты и свет"), TEXT("Effects & Lighting")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().EffectsLevel)
				{
				case 0: return FString(VotvMobText(TEXT("Минимум"), TEXT("Minimum")));
				case 2: return FString(VotvMobText(TEXT("Максимум"), TEXT("Maximum")));
				default: return FString(VotvMobText(TEXT("Баланс"), TEXT("Balanced")));
				}
			},
			[Alive, Gfx, ApplyCustomGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->EffectsLevel = (Gfx->EffectsLevel + 1) % 3;
				ApplyCustomGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Детализация сцены"), TEXT("Scene Detail")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				switch (GetMobileGraphicsSettings().DetailLevel)
				{
				case 0: return FString(VotvMobText(TEXT("Эконом"), TEXT("Low")));
				case 2: return FString(VotvMobText(TEXT("Высокая"), TEXT("High")));
				default: return FString(VotvMobText(TEXT("Средняя"), TEXT("Medium")));
				}
			},
			[Alive, Gfx, ApplyCustomGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->DetailLevel = (Gfx->DetailLevel + 1) % 3;
				ApplyCustomGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Сглаживание"), TEXT("Anti-Aliasing")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				const FMobileGraphicsSettings Live = GetMobileGraphicsSettings();
				if (GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5)
				{
					switch (Live.AAMode)
					{
					case 1: return FString(TEXT("FXAA"));
					case 4: return FString(TEXT("TAA"));
					default: return FString(VotvMobText(TEXT("Выкл (быстрее)"), TEXT("Off (Faster)")));
					}
				}
				const int32 Cur = (Live.AAMode == 4) ? 1 : FMath::Clamp(Live.AAMode, 0, 3);
				switch (Cur)
				{
				case 1: return FString(TEXT("FXAA"));
				case 2: return FString(TEXT("2x MSAA"));
				case 3: return FString(TEXT("4x MSAA"));
				default: return FString(VotvMobText(TEXT("Выкл (быстрее)"), TEXT("Off (Faster)")));
				}
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				if (GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5)
				{
					const int32 Cur = (Gfx->AAMode == 1 || Gfx->AAMode == 4) ? Gfx->AAMode : 0;
					Gfx->AAMode = (Cur == 0) ? 1 : ((Cur == 1) ? 4 : 0);
					Gfx->MobileMSAA = 1;
				}
				else
				{
					const int32 Cur = (Gfx->AAMode == 4) ? 1 : FMath::Clamp(Gfx->AAMode, 0, 3);
					Gfx->AAMode = (Cur + 1) % 4;
					Gfx->MobileMSAA = Gfx->AAMode == 3 ? 4 : (Gfx->AAMode == 2 ? 2 : 1);
				}
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Ограничение частоты"), TEXT("Frame Rate Limit")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				const int32 Requested = GetMobileGraphicsSettings().TargetFPS;
				const int32 Pace = GetMobileGraphicsFramePace();
				return Pace > 0 && Pace < Requested
					? (IsVotvRussianLanguage()
						? FString::Printf(TEXT("%d FPS (экран %d)"), Requested, Pace)
						: FString::Printf(TEXT("%d FPS (Screen %d)"), Requested, Pace))
					: FString::Printf(TEXT("%d FPS"), Requested);
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				if (Gfx->TargetFPS < 30) { Gfx->TargetFPS = 30; }
				else if (Gfx->TargetFPS < 45) { Gfx->TargetFPS = 45; }
				else if (Gfx->TargetFPS < 60) { Gfx->TargetFPS = 60; }
				else if (Gfx->TargetFPS < 90) { Gfx->TargetFPS = 90; }
				else if (Gfx->TargetFPS < 120) { Gfx->TargetFPS = 120; }
				else { Gfx->TargetFPS = 24; }
				ApplyAndSyncGraphics();
			});
		AddOptionRow(GfxRows, VotvMobText(TEXT("Автоэкспозиция (свет как на ПК)"), TEXT("Auto Exposure (PC-Like Lighting)")),
			[Alive]()
			{
				if (!*Alive) { return FString(); }
				return GetMobileGraphicsSettings().bAutoExposure
					? FString(VotvMobText(TEXT("Вкл (как на ПК)"), TEXT("On (PC-Like)")))
					: FString(VotvMobText(TEXT("Выкл (быстрее)"), TEXT("Off (Faster)")));
			},
			[Alive, Gfx, ApplyAndSyncGraphics]()
			{
				if (!*Alive) { return; }
				*Gfx = GetMobileGraphicsSettings();
				Gfx->bAutoExposure = !Gfx->bAutoExposure;
				ApplyAndSyncGraphics();
			});
		AddGraphicsSlider(GfxRows, VotvMobText(TEXT("Разрешение порталов"), TEXT("Portal Resolution")), &FMobileGraphicsSettings::PortalScale, 0.25f, 0.75f, ApplyAndSyncGraphics);
		AddGraphicsSlider(GfxRows, VotvMobText(TEXT("Яркость (гамма)"), TEXT("Brightness (Gamma)")), &FMobileGraphicsSettings::Brightness, 0.50f, 2.00f, ApplyAndSyncGraphics);
		GfxRows->AddSlot().AutoHeight().Padding(FMargin(24, 8, 16, 4))
		[
			SNew(STextBlock).Text(FText::FromString(VotvMobText(
				TEXT("Изменения применяются сразу: «Разрешение экрана» меняет чёткость интерфейса и буфера (720p..родное), а «Разрешение 3D» — масштаб самой 3D-сцены в пикселях."),
				TEXT("Changes apply immediately: \"Display Resolution\" sets UI/buffer sharpness (720p..native), while \"3D Resolution\" controls 3D scene pixel scale."))))
			.Font(HintFont).ColorAndOpacity(HintTextColor).AutoWrapText(true)
		];
		const TSharedRef<double> LogSharedUntilSec = MakeShared<double>(-1.0);
		GfxRows->AddSlot().AutoHeight().Padding(FMargin(24, 6, 16, 12))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 10, 0)
			[
				SNew(SBox).MinDesiredWidth(190.0f).HeightOverride(36.0f)
				[
					SNew(SButton).ButtonStyle(&(*PanelButtonStyle)).IsFocusable(false)
					.ContentPadding(FMargin(14, 4))
					.HAlign(HAlign_Center).VAlign(VAlign_Center)
					.OnClicked_Lambda([Alive, LogSharedUntilSec]()
					{
						if (*Alive)
						{
							ExportAndShareMobileDiagnosticsReport();
							*LogSharedUntilSec = FPlatformTime::Seconds() + 3.0;
						}
						return FReply::Handled();
					})
					[
						SNew(STextBlock)
						.Font(SettingsButtonFont).ColorAndOpacity(SettingsButtonTextColor)
						.Justification(ETextJustify::Center)
						.Text_Lambda([Alive, LogSharedUntilSec]()
						{
							if (!*Alive) { return FText::GetEmpty(); }
							if (FPlatformTime::Seconds() < *LogSharedUntilSec)
							{
								return FText::FromString(VotvMobText(TEXT("Лог скопирован!"), TEXT("Log Copied!")));
							}
							return FText::FromString(VotvMobText(TEXT("Отправить лог"), TEXT("Share Log")));
						})
					]
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 10, 0)
			[
				MakeActionButton(VotvMobText(TEXT("Сброс (Авто)"), TEXT("Reset (Auto)")), 160.0f, [Alive, Gfx, ApplyAndSyncGraphics]()
				{
					if (!*Alive) { return; }
					ApplyAutoHardwareGraphicsDefaults(*Gfx);
					ApplyAndSyncGraphics();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				MakeActionButton(VotvMobText(TEXT("Применить сейчас"), TEXT("Apply Now")), 180.0f, ApplyAndSyncGraphics)
			]
		];

		GfxHost->SetContent(SNew(SExpandableArea).InitiallyCollapsed(false).Padding(FMargin(8, 6))
			.BorderImage(FCoreStyle::Get().GetBrush("NoBrush"))
			.BodyBorderBackgroundColor(FLinearColor::Transparent)
			.HeaderContent()
			[
				SNew(STextBlock).Text(FText::FromString(VotvMobText(TEXT("НАСТРОЙКИ УСТРОЙСТВА — ЭКРАН И ГРАФИКА"), TEXT("DEVICE SETTINGS — DISPLAY & GRAPHICS"))))
				.Font(HeaderFont).ColorAndOpacity(SettingsSectionColor)
			]
			.BodyContent()[GfxRows]);
		if (GraphicsContainer->AddChild(GfxHost))
		{
			NativeGraphicsHost = GfxHost;
		}
	}

	bSettingsPanelRussian = bCurrentRussian;
	NativeSettingsOwner = Owner;
	UE_LOG(LogTemp, Display, TEXT("MOBILE_NATIVE_SETTINGS_ATTACHED: ui=%d gfx=%d owner=%s"),
		NativeSettingsHost.IsValid() ? 1 : 0, NativeGraphicsHost.IsValid() ? 1 : 0, *Owner->GetPathName());
}

float FMobileTouchInput::GetEffectiveTouchButtonScale() const
{
	return ButtonScale / FMath::Clamp(HudScale, 0.75f, 1.50f);
}

void FMobileTouchInput::ApplyButtonLayout()
{
	const float EffectiveScale = GetEffectiveTouchButtonScale();
	for (FActionButton& Button : ActionButtons)
	{
		if (Button.Slot)
		{
			Button.Slot->Anchors(FAnchors(Button.Anchor.X, Button.Anchor.Y));
			Button.Slot->Offset(FMargin(0, 0, Button.Size.X * EffectiveScale, Button.Size.Y * EffectiveScale));
		}
		if (Button.Widget.IsValid())
		{
			Button.Widget->SetBorderBackgroundColor(GetActionBorderColor(Button));
			Button.Widget->Invalidate(EInvalidateWidgetReason::Layout);
		}
	}
	if (ActionOverlay.IsValid())
	{
		ActionOverlay->Invalidate(EInvalidateWidgetReason::Layout);
	}
	UpdateJoystickVisualSlot();
}

namespace
{
	bool (*GCoopOverlayHitTestFn)(float ScreenX, float ScreenY) = nullptr;
	bool (*GCoopOverlayOpenFn)() = nullptr;
	bool (*GCoopPauseMenuOpenFn)() = nullptr;
	bool (*GCoopPauseMenuCloseFn)() = nullptr;
	bool (*GCoopSessionRunningFn)() = nullptr;
	bool (*GCoopChatOpenFn)() = nullptr;
}

void VotVMobileInputGuard::SetCoopOverlayHitTest(bool (*HitTestFn)(float ScreenX, float ScreenY))
{
	GCoopOverlayHitTestFn = HitTestFn;
}

void VotVMobileInputGuard::SetCoopOverlayOpenFn(bool (*IsOpenFn)())
{
	GCoopOverlayOpenFn = IsOpenFn;
}

bool VotVMobileInputGuard::IsCoopOverlayOpen()
{
	return GCoopOverlayOpenFn && GCoopOverlayOpenFn();
}

void VotVMobileInputGuard::SetCoopPauseMenuOpenFn(bool (*IsOpenFn)())
{
	GCoopPauseMenuOpenFn = IsOpenFn;
}

bool VotVMobileInputGuard::IsCoopPauseMenuOpen()
{
	return GCoopPauseMenuOpenFn && GCoopPauseMenuOpenFn();
}

void VotVMobileInputGuard::SetCoopPauseMenuCloseFn(bool (*TryCloseFn)())
{
	GCoopPauseMenuCloseFn = TryCloseFn;
}

bool VotVMobileInputGuard::TryCloseCoopPauseMenu()
{
	return GCoopPauseMenuCloseFn && GCoopPauseMenuCloseFn();
}

void VotVMobileInputGuard::SetCoopSessionRunningFn(bool (*IsRunningFn)())
{
	GCoopSessionRunningFn = IsRunningFn;
}

bool VotVMobileInputGuard::IsCoopSessionRunning()
{
	return GCoopSessionRunningFn && GCoopSessionRunningFn();
}

void VotVMobileInputGuard::SetCoopChatOpenFn(bool (*TryOpenFn)())
{
	GCoopChatOpenFn = TryOpenFn;
}

bool VotVMobileInputGuard::TryOpenCoopChat()
{
	return GCoopChatOpenFn && GCoopChatOpenFn();
}

bool VotVMobileInputGuard::IsSettingsOrLayoutUiOpen()
{
	return IsMobileSettingsPanelVisible() || GLayoutEditingActive;
}

int32 VotVMobileInputGuard::GetPerfOverlayMode()
{
	return GetMobileGraphicsSettings().PerfOverlayMode;
}

bool FMobileTouchInput::IsOverSettingsUI(const FPointerEvent& Event) const
{
	if (GCoopOverlayHitTestFn)
	{
		const FVector2D ScreenPos = Event.GetScreenSpacePosition();
		if (GCoopOverlayHitTestFn(ScreenPos.X, ScreenPos.Y))
		{
			return true;
		}
	}
	return ContainsTouch(LayoutBannerWidget, Event)
		|| ContainsTouch(LayoutDoneButton, Event)
		|| ContainsTouch(LayoutResetButton, Event);
}

void FMobileTouchInput::UpdateUICursor(APlayerController* PC, const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent() || !IsValid(PC) || (!PC->bShowMouseCursor && !bEditingLayout)) { return; }
	UpdateUICursorPosition(PC, Event.GetScreenSpacePosition());
}

void FMobileTouchInput::UpdateUICursorPosition(APlayerController* PC, FVector2D Position)
{
	if (!IsValid(PC)) { return; }
	UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr;
	if (!Viewport || !Viewport->Viewport) { return; }
	TSharedPtr<SViewport> Widget = Viewport->GetGameViewportWidget();
	if (!Widget.IsValid()) { return; }
	const FGeometry& Geometry = Widget->GetCachedGeometry();
	const FVector2D Size = Geometry.GetLocalSize();
	if (Size.X <= 0 || Size.Y <= 0) { return; }
	const FVector2D Local = Geometry.AbsoluteToLocal(Position);
	const FIntPoint Pixels = Viewport->Viewport->GetSizeXY();
	// Both GetMousePosition and GetMousePositionOnViewport now see the touch location.
	// Use the actual viewport geometry: the Android surface may be letterboxed.
	PC->SetMouseLocation(FMath::RoundToInt(Local.X * Pixels.X / Size.X), FMath::RoundToInt(Local.Y * Pixels.Y / Size.Y));
}

void FMobileTouchInput::ApplyInterfaceScale()
{
	UUserInterfaceSettings* UI = GetMutableDefault<UUserInterfaceSettings>();
	if (OriginalApplicationScale < 0.0f) { OriginalApplicationScale = UI->ApplicationScale; }
	const float ClampedHudScale = FMath::Clamp(HudScale, 0.75f, 1.50f);
	const float TargetApplicationScale = OriginalApplicationScale * ClampedHudScale;
	// Scale all UMG menus and gameplay HUD uniformly via ApplicationScale;
	// native touch overlays compensate in GetEffectiveTouchButtonScale().
	if (!FMath::IsNearlyEqual(UI->ApplicationScale, TargetApplicationScale, 0.001f))
	{
		UI->ApplicationScale = TargetApplicationScale;
		ApplyButtonLayout();
	}

	if (!FMath::IsNearlyEqual(LastLoggedHudScale, ClampedHudScale, 0.001f))
	{
		LastLoggedHudScale = ClampedHudScale;
		UE_LOG(LogTemp, Display, TEXT("MOBILE_UI_SCALE: hud=%d%% applicationScale=%g hudRoots=%d"),
			FMath::RoundToInt(ClampedHudScale * 100), UI->ApplicationScale, HudRoots.Num());
	}
}

void FMobileTouchInput::RestoreInterfaceScale()
{
	if (OriginalApplicationScale >= 0.0f)
	{
		GetMutableDefault<UUserInterfaceSettings>()->ApplicationScale = OriginalApplicationScale;
	}
	LastLoggedHudScale = -1.0f;
}

void FMobileTouchInput::RefreshHud(float DeltaTime)
{
	HudRefreshElapsed += DeltaTime;
	APlayerController* PC = Controller.Get();
	if (HudRefreshElapsed < 0.4f || !IsValid(PC)) { return; }
	FMobilePerfScope Perf(EMobilePerfScope::HudRefresh);
	HudRefreshElapsed = 0;
	HudRoots.Empty();
	bool bSettingsVisible = false;
	// Copy the small weak lists: building settings can create new UObject entries
	// and refresh the registry; it must not invalidate an active list iteration.
	const auto Settings = GetMobileRenderCandidates().SettingsWidgets;
	const auto Hud = GetMobileRenderCandidates().HudWidgets;
	for (const TWeakObjectPtr<UUserWidget>& WeakRoot : Settings)
	{
		UUserWidget* Root = WeakRoot.Get();
		if (!IsValid(Root) || Root->GetWorld() != PC->GetWorld()) { continue; }
		const bool bAttached = Root->IsVisible() && (Root->IsInViewport() || Root->GetParent());
		if (bAttached) { BuildSettingsPanel(Root); }
		const FVector2D CachedSize = Root->GetCachedGeometry().GetLocalSize();
		if (bAttached && CachedSize.X > 10.0f && CachedSize.Y > 10.0f)
		{
			bSettingsVisible = true;
		}
	}
	for (const TWeakObjectPtr<UUserWidget>& WeakRoot : Hud)
	{
		UUserWidget* Root = WeakRoot.Get();
		if (IsValid(Root) && Root->GetWorld() == PC->GetWorld()) { HudRoots.Add(Root); }
	}
	SetMobileSettingsPanelVisible(bSettingsVisible);
	ApplyInterfaceScale();
}

bool FMobileTouchInput::HandleHotbarTouch(APlayerController* PC, const FPointerEvent& Event)
{
	if (!Event.IsTouchEvent() || !CanControl(PC)) { return false; }
	const FKey Keys[] = {EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine, EKeys::Zero};
	for (const TWeakObjectPtr<UUserWidget>& WeakRoot : HudRoots)
	{
		UUserWidget* Root = WeakRoot.Get();
		if (!Root || !Root->IsVisible()) { continue; }
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Keys); ++Index)
		{
			UWidget* Slot = Root->GetWidgetFromName(FName(*FString::Printf(TEXT("img_slot_%d"), Index)));
			if (!Slot) { continue; }
			const FGeometry& Geometry = Slot->GetCachedGeometry();
			const FVector2D Size = Geometry.GetLocalSize();
			if (Size.X <= 0 || Size.Y <= 0) { continue; }
			FVector2D Min = Geometry.LocalToAbsolute(FVector2D::ZeroVector);
			FVector2D Max = Geometry.LocalToAbsolute(Size);
			// Original number labels live in a separate HorizontalBox above the icons.
			const FString NumberName = Index == 0 ? TEXT("TextBlock_113") : (Index == 1 ? TEXT("TextBlock") : FString::Printf(TEXT("TextBlock_%d"), Index - 1));
			if (UWidget* Number = Root->GetWidgetFromName(FName(*NumberName)))
			{
				const FGeometry& NumberGeometry = Number->GetCachedGeometry();
				const FVector2D NumberSize = NumberGeometry.GetLocalSize();
				if (Number->IsVisible() && NumberSize.X > 0 && NumberSize.Y > 0)
				{
					const FVector2D NumberMin = NumberGeometry.LocalToAbsolute(FVector2D::ZeroVector);
					const FVector2D NumberMax = NumberGeometry.LocalToAbsolute(NumberSize);
					Min.X = FMath::Min(Min.X, NumberMin.X); Min.Y = FMath::Min(Min.Y, NumberMin.Y);
					Max.X = FMath::Max(Max.X, NumberMax.X); Max.Y = FMath::Max(Max.Y, NumberMax.Y);
				}
			}
			const FVector2D Point = Event.GetScreenSpacePosition();
			if (Point.X < Min.X || Point.Y < Min.Y || Point.X > Max.X || Point.Y > Max.Y) { continue; }
			const uint64 Pointer = (uint64(uint32(Event.GetUserIndex())) << 32) | uint32(Event.GetPointerIndex());
			HotbarPointers.Add(Pointer, Keys[Index]);
			PC->InputKey(Keys[Index], IE_Pressed, 1.0f, false);
			UE_LOG(LogTemp, Display, TEXT("TOUCH_HOTBAR_FORWARDED: slot=%d key=%s"), Index, *Keys[Index].ToString());
			return true;
		}
	}
	return false;
}
