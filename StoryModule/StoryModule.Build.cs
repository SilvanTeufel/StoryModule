// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

using UnrealBuildTool;

public class StoryModule : ModuleRules
{
	public StoryModule(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Deliberately standalone: the module knows nothing about RTSUnitTemplate so the same
		// dialogue scenes can be dropped into any project. Integration happens through the
		// trigger actor's tag/class filter, not through a code dependency.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"UMG",

				// Shared scenes replicate a session actor and reach the server through a
				// component on the PlayerController.
				"NetCore",

				// Optional LLM dialogue generation (Gemini / OpenAI-compatible local endpoint).
				"Json",
				"JsonUtilities",
				"HTTP",

				"DeveloperSettings",

				// A line can open a video clip (FStoryMediaCue). MediaAssets is an engine runtime
				// module, so this costs the plugin nothing in standalone-ness.
				"MediaAssets",

				// FAnimNode_Slot lives here, and it is what gives a talking avatar its cross-fade:
				// the single-node player a mesh gets from PlayAnimation() cannot blend between two
				// sequences at all. Shipped runtime module, so the plugin stays standalone.
				"AnimGraphRuntime"
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Slate",
				"SlateCore",
				"InputCore",
				"RenderCore",

				// USynthComponent::SetVolumeMultiplier, for the media clip's own audio track.
				"AudioMixer"
			}
			);
	}
}
