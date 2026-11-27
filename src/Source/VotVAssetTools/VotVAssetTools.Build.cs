using UnrealBuildTool;

// Editor import tooling only. No runtime replacements for /Game assets.
public class VotVAssetTools : ModuleRules
{
    public VotVAssetTools(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        CppStandard = CppStandardVersion.Cpp17;
        PrivateDependencyModuleNames.AddRange(new string[] {
            "Core", "CoreUObject", "Engine", "UnrealEd", "Kismet",
            "KismetCompiler", "BlueprintGraph", "AssetRegistry", "Json", "JsonUtilities",
            "InputCore", "UMG", "UMGEditor", "AudioEditor", "SlateCore"
        });
    }
}
