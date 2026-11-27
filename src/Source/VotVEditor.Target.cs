using UnrealBuildTool;

public class VotVEditorTarget : TargetRules
{
    public VotVEditorTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Editor;
        DefaultBuildSettings = BuildSettingsVersion.V2;
        ExtraModuleNames.Add("VotV_Mobile");
        ExtraModuleNames.Add("MSC_Record");
    }
}
