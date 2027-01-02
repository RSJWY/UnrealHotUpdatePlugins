// Copyright czm. All Rights Reserved.

using UnrealBuildTool;

public class HotUpdateCore : ModuleRules
{
	public HotUpdateCore(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		bLegacyPublicIncludePaths = false;

		PublicDependencyModuleNames.Add("Core");
		// Only the source scanner needs package-name syntax and the runtime Blueprint file utility.
		PrivateDependencyModuleNames.AddRange(new[] { "CoreUObject", "Engine", "HotUpdate" });
	}
}
