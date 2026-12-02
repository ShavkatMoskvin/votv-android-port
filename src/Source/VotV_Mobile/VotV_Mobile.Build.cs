using UnrealBuildTool;
using System.IO;

public class VotV_Mobile : ModuleRules
{
    public VotV_Mobile(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        CppStandard = CppStandardVersion.Cpp17;
        PublicDependencyModuleNames.AddRange(new string[] {
            "Core",
            "CoreUObject",
            "Engine",
            "InputCore",
            "Slate",
            "SlateCore",
            "UMG",
            "RenderCore",
            "RHI",
            "ApplicationCore"
        });
        // Runtime mobile settings and scene diagnostics share Engine/UMG; no new runtime module.
        PrivateDependencyModuleNames.Add("Json");
        PrivateDependencyModuleNames.Add("Landscape");
        PrivateDependencyModuleNames.Add("PhysicsCore");
        PrivateDependencyModuleNames.Add("PakFile");
        PrivateDependencyModuleNames.AddRange(new string[] { "AudioAnalyzer", "AudioSynesthesia", "AudioSynesthesiaCore" });
        if (Target.Platform == UnrealTargetPlatform.Android)
        {
            PrivateDependencyModuleNames.AddRange(new string[] { "VulkanRHI", "NavigationSystem" });
            AddEngineThirdPartyPrivateStaticDependencies(Target, "Vulkan");
            AdditionalPropertiesForReceipt.Add("AndroidPlugin", Path.Combine(ModuleDirectory, "MobileTouch_UPL.xml"));
        }
    }
}
