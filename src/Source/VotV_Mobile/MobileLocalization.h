#pragma once

#include "CoreMinimal.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"

FORCEINLINE bool IsVotvRussianLanguage()
{
	if (!FInternationalization::IsAvailable())
	{
		return true;
	}
	const FCulturePtr Lang = FInternationalization::Get().GetCurrentLanguage();
	return !Lang.IsValid() || Lang->GetName().StartsWith(TEXT("ru"));
}

FORCEINLINE const TCHAR* VotvMobText(const TCHAR* Ru, const TCHAR* En)
{
	return IsVotvRussianLanguage() ? Ru : En;
}
