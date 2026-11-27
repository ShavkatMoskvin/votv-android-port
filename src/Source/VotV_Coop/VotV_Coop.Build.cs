using UnrealBuildTool;
using System.IO;

public class VotV_Coop : ModuleRules
{
	public VotV_Coop(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.NoPCHs;
		bUseUnity = false;
		bEnableUndefinedIdentifierWarnings = false;
		CppStandard = CppStandardVersion.Cpp17;

		PublicIncludePaths.Add(Path.Combine(ModuleDirectory, "Public"));
		PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "Private"));
		PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "Private", "coop", "config"));
		PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "Private", "coop", "net"));
		PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "VotV_Mobile"));

		PublicDependencyModuleNames.AddRange(new string[] {
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"Slate",
			"SlateCore",
			"UMG"
		});

		PrivateDependencyModuleNames.AddRange(new string[] {
			"AssetRegistry",
			"Json",
			"VotV_Mobile"
		});

		if (Target.Platform == UnrealTargetPlatform.Android)
		{
			PrivateDependencyModuleNames.AddRange(new string[] {
				"CoopDeps",
				"OpenSSL"
			});
			PublicSystemLibraries.AddRange(new string[] { "dl", "log" });
		}
	}
}
