# CommonLibSSE NG

Because this uses [CommonLibSSE NG](https://github.com/CharmedBaryon/CommonLibSSE-NG), it supports Skyrim SE, AE, GOG, and VR.

[CommonLibSSE NG](https://github.com/CharmedBaryon/CommonLibSSE-NG) is a fork of the popular [powerof3 fork](https://github.com/powerof3/CommonLibSSE) of the _original_ `CommonLibSSE` library created by [Ryan McKenzie](https://github.com/Ryan-rsm-McKenzie) in [2018](https://github.com/Ryan-rsm-McKenzie/CommonLibSSE/commit/224773c424bdb8e36c761810cdff0fcfefda5f4a).

# Requirements

- [Visual Studio 2022](https://visualstudio.microsoft.com/) (_the free Community edition_)
- [`vcpkg`](https://github.com/microsoft/vcpkg)
  - 1. Clone the repository using git OR [download it as a .zip](https://github.com/microsoft/vcpkg/archive/refs/heads/master.zip)
  - 1. Go into the `vcpkg` folder and double-click on `bootstrap-vcpkg.bat`
  - 1. Edit your system or user Environment Variables and add a new one:
    - Name: `VCPKG_ROOT`  
      Value: `C:\path\to\wherever\your\vcpkg\folder\is`

<img src="https://raw.githubusercontent.com/SkyrimDev/Images/main/images/screenshots/Setting%20Environment%20Variables/VCPKG_ROOT.png" height="150">

## Opening the project

Once you have Visual Studio 2022 installed, you can open this folder in basically any C++ editor, e.g. [VS Code](https://code.visualstudio.com/) or [CLion](https://www.jetbrains.com/clion/) or [Visual Studio](https://visualstudio.microsoft.com/)
>
- > _for VS Code, if you are not automatically prompted to install the [C++](https://marketplace.visualstudio.com/items?itemName=ms-vscode.cpptools) and [CMake Tools](https://marketplace.visualstudio.com/items?itemName=ms-vscode.cmake-tools) extensions, please install those and then close VS Code and then open this project as a folder in VS Code_

You may need to click `OK` on a few windows, but the project should automatically run CMake!

It will _automatically_ download [CommonLibSSE NG](https://github.com/CharmedBaryon/CommonLibSSE-NG) and everything you need to get started making your new plugin!

# Project setup

By default, when this project compiles it will output a `.dll` for your SKSE plugin into the `build/` folder.

If you want to configure this project to output your plugin files
into your "`mods`" folder:  
(_for Mod Organizer 2 or Vortex_)

- Set the `SKYRIM_MODS_FOLDER` environment variable to the path of your mods folder:  
  e.g. `C:\Users\<user>\AppData\Local\ModOrganizer\Skyrim Special Edition\mods`  
  e.g. `C:\Users\<user>\AppData\Roaming\Vortex\skyrimse\mods`

<img src="https://raw.githubusercontent.com/SkyrimDev/Images/main/images/screenshots/Setting%20Environment%20Variables/SKYRIM_MODS_FOLDER.png" height="150">
# Spell costs

Fire, frost and shock spells cost less Magicka when you lower the effect they carry and more
when you raise it. At load the mod prices each component from three vanilla spells:

- **Flames** prices one point of Health damage (its burning is only about 1% of its damage).
- **Sparks** prices one point of Magicka damage: its cost minus its Health damage.
- **Frostbite**: what is left after its Health damage is split half to Stamina damage and half
  to the slow.

Each spell then gets the share of its cost that each component represents, and costs
`original × (1 + Σ share × (scale − 1))`, rounded, at least 1. With every scale at `1.0` every
spell keeps its exact original cost. Skill, perks and dual casting still apply on top. Scrolls,
staves, enchantments and potions never change. If a reference spell is missing or a load order
changes it so much that a price comes out negative, the mod uses the vanilla prices.

Examples with the vanilla prices (share of the cost that the scale controls):

| Spell | Component | Share |
| --- | --- | --- |
| Flames | burning | 1% |
| Firebolt | burning | 9.1% |
| Fireball | burning | 16.7% |
| Fire Storm | burning | 28.6% |
| Sparks | Magicka damage | 27% |
| Lightning Bolt, Chain Lightning | Magicka damage | 15.6% |
| Frostbite, Ice Spike | Stamina damage + slow | 6.7% + 6.7% |

So Sparks costs 19 at `1.0`, 14 with "Shock: Magicka drain" at `0` and 24 at `2.0`.

`Data/SKSE/Plugins/RemoveDrains.ini`:

```ini
[Costs]
; 1 = adjust the Magicka cost of fire, frost and shock spells to the effect scales; 0 = vanilla costs
Balance=1
```

In the "Scaling" panel, the **Balance spell costs** checkbox turns it off or on; **Apply changes**
updates the costs in the running game.

# AI descriptions (optional AI pack)

The mod can rewrite the descriptions of frost, shock and fire spells with a small local language
model, so they read like the original minus the clauses of the effects you set to `0` (frost
Stamina drain, frost slow, shock Magicka drain, fire burning damage). Without the AI pack the mod
works exactly as before, with its rule-based text.

## Installing

The AI pack is a **separate, optional download**. Install it like any other mod, after the main
file. It adds these files under `Data/SKSE/Plugins/RemoveDrains/`:

| File | Purpose |
| --- | --- |
| `RemoveDrainsLLM.exe` | Worker process that runs the model (CPU only, idle priority, at most 2 GB of RAM) |
| `model.gguf` (name in `model.json`) | The language model |
| `model.json` | Model manifest (`modelId`, `file`, `bytes`, `contextSize`, `promptVersion`) |
| `languages/*.json` | Language packs: how each language is recognized and edited (English and Brazilian Portuguese included) |
| `LICENSES/` | Licenses of llama.cpp, ggml, nlohmann-json and the model |

No internet connection is used; everything runs on your PC.

## First launch

At the main menu the mod checks which descriptions still need a rewrite. Only if something is
missing it starts the worker in the background; you can keep playing meanwhile. The first launch
of a base game + DLC setup takes a few minutes in English or Portuguese, which are edited directly.
Other languages take longer: each text is translated to English, rewritten, and the same deletion
is applied to your language. A language pack in `languages/` lets a language be edited directly
(see `specs/001-ai-spell-descriptions/contracts/language-pack.md`); editing a pack regenerates the
rewrites on the next launch.
Spells not processed yet show the rule-based text until their rewrite is ready.

Every combination of the four settings is generated, so moving a slider later switches text
instantly, without running the model again. Later launches reuse the results and do not start
the worker unless your load order adds or changes descriptions.

## Settings

`Data/SKSE/Plugins/RemoveDrains.ini`:

```ini
[AI]
; 1 = use AI-rewritten descriptions when the AI pack is installed; 0 = rule-based text only
Enabled=1
; Worker CPU threads; 0 = automatic (half the logical cores, clamped to 1..4)
Threads=0
```

In the SKSE Menu Framework panel ("Scaling"): the **AI descriptions** checkbox, the **AI worker
threads** slider (`auto` = 0) and a status line (`AI: not installed`, `AI: off`,
`AI: generating 37/120`, `AI: ready (112 rewritten, 8 fallback)`). **Apply changes** saves the
INI and, when the AI is on and rewrites are missing, starts generating them without a restart.

## The description cache

Results are stored in `Data/SKSE/Plugins/RemoveDrains/descriptions.json` (under Mod Organizer 2
it lands in the overwrite folder). It is human-readable: every original text with its rewrites
and, for rejected ones, the reason. Deleting it forces a full regeneration on the next launch.
A rewrite that fails the automatic check (added numbers, missing value markers, not a pure
deletion, still mentions the removed effect, ...) is never shown; the rule-based text is used and
the reason is written to `RemoveDrains.log`.

Before giving up on a rejected rewrite, the worker asks the model again, up to twice, telling it
what was wrong ("You lost "per second". Keep it."). Every answer goes through the same
automatic check. At the end of a run the log shows how each rewrite was obtained:

```text
[RD][AI] Generation finished: 0 reused, 153 generated (141 first try, 12 after retry, 0 on the second path), 143 unchanged, 25 rejected.
```

## Building the AI pack

The worker is built with the plugin (`cmake --build build/release` produces
`RemoveDrainsLLM.exe`). To evaluate a model against recorded descriptions:

```powershell
RemoveDrainsLLM.exe --eval descriptions.json --manifest model.json --language ENGLISH --out report.json
```

`--max-retries 0 --no-fallback` turns the retries and the second path off, for comparison
(the game always runs without the second path, as `--no-fallback` does);
`python tools/eval/compare_reports.py old.json new.json` lists what changed between two reports.

A Debug build records `descriptions.json` even without the AI pack, which gives the evaluation
corpus. `RemoveDrainsLLM.exe --detect descriptions.json` shows which language pack recognizes each
recorded text; both modes read the language packs from `languages\` next to the exe (or
`--languages <dir>`). To package:

```powershell
./tools/package-ai-pack.ps1 -ModelDir <folder with model.json and the model> -ModelLicense <model license file>
```

Unit tests of the shared validation code: `ctest --test-dir build/release`.
