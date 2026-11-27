using UnrealBuildTool;
using System.IO;

public class CoopDeps : ModuleRules
{
	public CoopDeps(ReadOnlyTargetRules Target) : base(Target)
	{
		Type = ModuleType.External;

		if (Target.Platform == UnrealTargetPlatform.Android)
		{
			string IncludeDir = Path.Combine(ModuleDirectory, "include");
			string LibDir = Path.Combine(ModuleDirectory, "lib", "Android", "ARM64");

			PublicSystemIncludePaths.Add(IncludeDir);
			PublicDefinitions.Add("STEAMNETWORKINGSOCKETS_STATIC_LINK=1");
			PublicDefinitions.Add("GOOGLE_PROTOBUF_NO_RTTI=1");

			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libGameNetworkingSockets_s.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libsteamwebrtc.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libwebrtc-lite.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_strings.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_strings_internal.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_bad_optional_access.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_throw_delegate.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_base.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_spinlock_wait.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_raw_logging_internal.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_log_severity.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libabsl_int128.a"));
			PublicAdditionalLibraries.Add(Path.Combine(LibDir, "libprotobuf.a"));

			PublicDependencyModuleNames.Add("OpenSSL");
		}
	}
}
