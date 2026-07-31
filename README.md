# StoryModule

Multi-character dialogue scenes for Unreal Engine 5.8. One widget, several characters, a DataTable
that says who says what, and a portrait material whose mouth is driven while that character is
talking. Ten inline minigames, optional LLM-generated lines, and replicated scenes for multiplayer.

This repository contains the source files for the StoryModule Unreal Engine plugin. If you need the
full plugin project including the example widgets, DataTables and levels, you're in the right place.

The plugin is **standalone**: it depends only on Core/CoreUObject/Engine/UMG/Slate plus
Json/HTTP for the optional LLM path. It does **not** depend on RTSUnitTemplate, WeaponModule or Mass,
so a scene can be dropped into any project. All symbol names are prefixed, so this plugin and
RTSUnitTemplate's older single-speaker `UStoryWidgetBase` can be enabled at the same time.

## Download Link for the Full Plugin Project

If you require a download link for the complete plugin project, please send an email to
[info@teufel-engineering.com](mailto:info@teufel-engineering.com), and I will provide you with a
Google Link containing the plugin content, example blueprints and levels.

## Usage

With these source files you can create a plugin on your own and replace the existing source folder.
To set up:

1. Right-click on the Project File.
2. Choose "Generate Visual Studio Project Files".
3. Compile the plugin in the Unreal Engine Editor.
4. Once successfully compiled, you can create blueprints from these classes.

Remember, if you purchase the plugin from the Fab Store, it already includes example blueprints,
DataTables and levels for a more seamless setup.

## How it works

Two DataTables drive everything:

* **`DT_StoryCharacters`** (row struct `FStoryCharacterRow`) - one row per participant, the row name
  being the SpeakerId. Holds the display name, the portrait material or texture, which slot the
  portrait sits in, active/inactive tints, the typing blip, per-character typing speed and the
  lip-sync parameter names.
* **`DT_StoryDialogue`** (row struct `FStoryLineRow`) - rows sharing a `SceneId` form one
  conversation, sorted by `Order`. Holds the line, pacing, voice-over, emotion, non-linear flow
  (`GotoRow`, `bEndScene`), flag gating, branch choices and the optional minigame for that line.

| Folder | What lives there |
| --- | --- |
| `Data` | The two row structs and the scene/line types. |
| `Widgets` | The dialogue widget, character slots and choice entries. |
| `LipSync` | Drives the portrait material's mouth parameters from text or an audio envelope. |
| `Minigames` | `UStoryMinigameWidgetBase` plus ten built-in games. |
| `System` | The director subsystem: scene state, flags that survive between scenes. |
| `Net` | Replicated scenes - a session actor plus a component on the PlayerController. |
| `LLM` | Optional generated dialogue (Gemini or an OpenAI-compatible local endpoint) with a bake step. |
| `Actors` | The trigger actor that starts a scene from the world. |

Every lip-sync material parameter name is optional - writing a parameter a material does not declare
is a no-op, so a portrait implements as much or as little of it as it wants.

## Documentation

For a detailed understanding of the classes, refer to the documentation available at
[wiki.teufel-engineering.com](http://wiki.teufel-engineering.com).

## ⚖️ License & Usage (Source-Available)

This repository operates under a **Dual-Licensing Model** (Free for Non-Commercial / Paid for
Commercial).

* **Free for Non-Commercial Use:** You can download, fork, modify, and use this plugin entirely for
  free in your personal, educational, and non-monetized projects.
* **Paid for Commercial Use:** If you plan to sell your game or monetize it in any way (including
  microtransactions, ads, or Patreon), you **must** purchase a commercial license from the official
  Fab Store.

See [LICENSE.txt](LICENSE.txt) for the full terms.
