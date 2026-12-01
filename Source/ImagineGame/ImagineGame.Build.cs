

using UnrealBuildTool;

public class ImagineGame : ModuleRules
{
	public ImagineGame(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicIncludePaths.AddRange(
			new string[] {
				"ImagineGame"
			}
		);

		PrivateIncludePaths.AddRange(
			new string[] {
			}
		);

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreOnline",
			"NetworkReplayStreaming",
			"GameplayMessageRuntime",
			"CommonUser",
			"CommonGame",
			"CoreUObject",
			"DeveloperSettings",
			"ApplicationCore",
			"Engine",
			"AnimGraphRuntime",
			"PhysicsCore",
			"GameplayTags",
			"GameplayTasks",
			"GameplayAbilities",
			"MotionWarping",
			"AIModule",
			"ModularGameplay",
			"ModularGameplayActors",
			"DataRegistry",
			"ReplicationGraph",
			"GameFeatures",
			"SignificanceManager",
			"Hotfix",
			"CommonLoadingScreen",
			"Niagara",
			"ControlFlows",
			"AsyncMixin",
			"PropertyPath",
			"UIExtension",
			"EnhancedInput",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"AnimationCore",
			"PBIK",
			"Chaos",
			"PhysicsControl",
			"InputCore",
			"Slate",
			"SlateCore",
			"RenderCore",
			"NetCore",
			"IrisCore",
			"RHI",
			"Projects",
			"Gauntlet",
			"UMG",
			"CommonUI",
			"CommonInput",
			"GameSettings",
			"GameSubtitles",
			"AudioMixer",
			"ClientPilot",
			"AudioModulation",
			"EngineSettings",
			"DTLSHandlerComponent",
			"Json",
			"AnimationWarpingRuntime",

			"PlatformDLC",
		});

		DynamicallyLoadedModuleNames.AddRange(
			new string[] {
			}
		);

		// Generate compile errors if using DrawDebug functions in test/shipping builds.
		PublicDefinitions.Add("SHIPPING_DRAW_DEBUG_ERROR=1");

		// Basic setup for External RPC Framework.
		// Functionality within framework will be stripped in shipping to remove vulnerabilities.
		PrivateDependencyModuleNames.Add("ExternalRpcRegistry");
		PrivateDependencyModuleNames.Add("HTTPServer"); // Dependency for ExternalRpcRegistry
		if (Target.Configuration == UnrealTargetConfiguration.Shipping)
		{
			PublicDefinitions.Add("WITH_RPC_REGISTRY=0");
			PublicDefinitions.Add("WITH_HTTPSERVER_LISTENERS=0");
			PublicDefinitions.Add("WITH_AUTOMATION_DRIVER=0");
		}
		else
		{
			if (!Target.bIsEngineInstalled)
			{
				PrivateDependencyModuleNames.Add("AutomationDriver");
				PublicDefinitions.Add("WITH_AUTOMATION_DRIVER=1");
			}
			else
			{
				PublicDefinitions.Add("WITH_AUTOMATION_DRIVER=0");
			}
			PublicDefinitions.Add("WITH_RPC_REGISTRY=1");
			PublicDefinitions.Add("WITH_HTTPSERVER_LISTENERS=1");
		}

		SetupGameplayDebuggerSupport(Target);
		if (Target.Configuration != UnrealTargetConfiguration.Shipping && Target.Configuration != UnrealTargetConfiguration.Test)
		{
			PrivateDependencyModuleNames.Add("DrawDebugLibrary");
			PrivateDependencyModuleNames.Add("RewindDebuggerRuntimeInterface");
			PrivateDependencyModuleNames.Add("TraceLog");
		}
		SetupIrisSupport(Target);
	}
}
