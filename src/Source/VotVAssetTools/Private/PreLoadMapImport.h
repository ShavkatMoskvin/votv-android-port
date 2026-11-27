#pragma once

#include "CoreMinimal.h"

class UBlueprint;
class UWorld;

namespace VotVPreLoadMapImport
{
	/** Creates a real /Game/maps/preLoad world package when absent, or loads its existing package. */
	UWorld* CreateOrLoadPreLoadWorld(UBlueprint*& OutLevelScript, FString& OutError);

	/** Preflights source actor/component mappings and external object references. */
	bool ValidatePreLoadActorReport(const FString& ActorReportPath, FString& OutError);

	/** Reconstructs source-listed level actors, components, owned objects and serialized overrides. */
	bool ImportPreLoadActorScene(UWorld* World, const FString& ActorReportPath, FString& OutError);

	/** Confirms the saved map loads with its source-listed actors and embedded LevelScript. */
	bool VerifyPreLoadActorScene(UWorld* World, const FString& ActorReportPath, FString& OutError);

	/** Saves the supplied world to the exact /Game/maps/preLoad package. */
	bool SavePreLoadWorld(UWorld* World, FString& OutError);

	/** Materializes the 6 direct dependencies of preLoad from reports/preload-dependencies-descriptor.json. */
	bool MaterializePreLoadDependencies(const FString& WorkspaceRoot, FString& OutError);
}
