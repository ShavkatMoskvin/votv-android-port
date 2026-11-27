using UnrealBuildTool;

public class VotVTarget : TargetRules
{
    public VotVTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        bUsePDBFiles = false;
        DefaultBuildSettings = BuildSettingsVersion.V2;
        ExtraModuleNames.Add("VotV_Mobile");
        ExtraModuleNames.Add("VotV_Coop");
        ExtraModuleNames.Add("MSC_Record");
        ExtraModuleNames.Add("NativeFunctionLibrary");
        ExtraModuleNames.Add("RyRuntime");
        if (Target.Platform == UnrealTargetPlatform.Android)
        {
            bOverrideBuildEnvironment = true;
            AdditionalLinkerArguments = " -Wl,--no-threads";
        }
    }
}
