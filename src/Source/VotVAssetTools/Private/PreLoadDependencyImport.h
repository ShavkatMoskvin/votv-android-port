#pragma once

#include "CoreMinimal.h"

class UBlueprint;
class FJsonObject;

namespace VotVPreLoadDependencyImport
{
	/** Fail closed on source AST unsupported entries, then trim the duplicate AST mirror from an ephemeral dependency record. */
	bool ValidateAndPruneDependencyAstMirror(const TSharedPtr<FJsonObject>& Record, FString& OutError);

	/**
	 * Materializes the reviewed dependency set for /Game/maps/preLoad (6 direct assets plus 2 enum dependencies):
	 * SoundClass support dependencies are imported first from exact serialized source fields:
	 * /Game/audio/classes/cl_master, cl_effects, cl_effects_nopause, cl_music, and cl_ui.
	 * 1. /Game/audio/ui/deadTone (SoundWave from dumps/preload_audio/deadTone.ogg)
	 * 2. /Game/main/enums/enum_controllerType (UserDefinedEnum)
	 * 3. /Game/main/enums/enum_crosshairType (UserDefinedEnum)
	 * 4. /Game/main/structs/struct_settings1 (UserDefinedStruct with 156 fields)
	 * 5. /Game/main/interfaces/int_coms (BlueprintInterface with 17 declarations)
	 * 6. /Game/objects/dreams/dreamBase (ActorBlueprint)
	 * 7. /Game/umg/interfaces/ui_disclaimer (WidgetBlueprint)
	 * 8. /Game/umg/windows/ui_texturePicker (WidgetBlueprint)
	 * Some supporting assets are intentionally marked partial until their source graphs/data are reconstructed.
	 */
	bool MaterializeAll(const FString& WorkspaceRoot, FString& OutError);
	bool MaterializeAll(const FString& WorkspaceRoot,
		const TFunction<bool(TMap<FString, UBlueprint*>&, FString&)>& BeforeDependencyBodies, FString& OutError);
}
