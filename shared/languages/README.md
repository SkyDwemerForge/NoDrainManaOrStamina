# Language packs

The AI descriptions feature edits spell descriptions with a small local language model. Each
`.json` file in this folder is a **language pack**: it teaches the mod how to recognize one
language, which words name each effect in it, and how to ask the model to delete those words.

- **Language with a pack** (English and Brazilian Portuguese ship with the mod): descriptions
  are edited directly in that language.
- **Language without a pack**: each description is translated to English, edited, and the same
  deletion is applied back to your language. This works, but less often (more descriptions keep
  the rule-based text) and more slowly.

You can write a pack for your language and share it. No code changes and no rebuild are needed.

## Installing and removing packs

Put the file in `Data/SKSE/Plugins/RemoveDrains/languages/` (with Mod Organizer 2, in a mod of
your own that has this path). Any name ending in `.json` works, for example `fr.json`.

To turn a pack off, rename it so it no longer ends in `.json` (for example `fr.json.off`). Do not
remove `en.json`: English is required.

Every time a pack is added, edited or removed, the mod regenerates all AI descriptions on the
next launch. This takes a few minutes in the background.

Only the pack that matches a text is used to edit it, so the number of packs does not change
memory use.

## What a pack contains

Start from `en.json` or `pt-BR.json` and change the values. All four effect names below are
required wherever effects are listed:

- `StaminaDrain`: frost damage to Stamina
- `FrostSlow`: frost slowing the target
- `MagickaDrain`: shock damage to Magicka
- `FireBurning`: extra damage to targets on fire

| Field | What to write |
|---|---|
| `schemaVersion` | `1` |
| `id` | Your language in upper case. Use the game's `sLanguage` value when there is one: `FRENCH`, `GERMAN`, `SPANISH`, `ITALIAN`, `POLISH`, `RUSSIAN`, `JAPANESE`, `CHINESE`. |
| `name` | Any readable name, shown in the log. |
| `detect.words` | 15–30 short words that are very frequent in your language's spell descriptions and do not appear in the same form in other languages. Look at how `en.json` and `pt-BR.json` do it. |
| `detect.script` | Instead of `words`, for languages written without spaces: `Han` (Chinese), `Kana` (Japanese), `Hangul` (Korean), `Cyrillic` or `Greek`. |
| `detect.minShare` | Share of the text that must match, usually `0.2` for words and `0.3` for a script. |
| `tokenize` | `words` for languages with spaces between words. Use `characters` for Chinese and Japanese. |
| `validation.keywords` | For each effect, the words your translation of the game uses for it, in lower case. They decide which descriptions mention an effect, and whether the rewrite really removed it. Use the start of a word to cover all its forms (`slow` covers `slows` and `slowed`). |
| `validation.ratePhrase` | How "per second" is written. When a description says it, the rewrite must keep it. Leave it out if your language has no fixed phrase. |
| `validation.connectives` | Words for "and" and "then". Each must be a single word (a single character with `characters`). |
| `validation.damageWords` | Words for "damage" and "points" that may follow an effect word in a removed clause ("and Stamina **damage**"). |
| `prompt.system` | The instruction to the model, best written in your language. Translate the one in `en.json`. |
| `prompt.removeLabel`, `prompt.descriptionLabel` | Your translation of `Remove:` and `Description:`. |
| `prompt.effects` | A short phrase for each effect, used after `removeLabel`. |
| `prompt.examples` | 6–10 examples (see below). |
| `feedback` | Optional. The sentences that tell the model why its answer was refused (see "Feedback sentences" below). |

### Examples

Each example shows the model one correct edit:

```json
{
  "remove": ["StaminaDrain"],
  "description": "A spell that does {A} points of frost damage per second to Health and Stamina.",
  "answer": "A spell that does {A} points of frost damage per second to Health."
}
```

- Take the descriptions from your game (see "Testing" below) and replace every value
  (`<mag>`, `<dur>`, numbers) with `{A}`, `{B}`, ... in order of appearance.
- The answer deletes only the words about the listed effects, plus a word like "and" that would
  be left dangling. Nothing else changes: same words, same order, same punctuation at the end.
- Cover every effect at least once, one example removing two effects at once (`["StaminaDrain",
  "FrostSlow"]`), and one where the removed clause sits between two kept parts.
- Keep the examples short. All of them together must fit the model's context with room for one
  description. If they do not, the pack is ignored and the log says how many tokens it needs.

When the mod loads a pack, it checks each example with the same rules it applies to the
model's answers. If an example fails, the log shows a warning naming it. Fix it: the model
learns from the examples, and the check rejects answers that look like a failing example.

## Feedback sentences

When the automatic check refuses a rewrite, the model is asked again, up to twice, in the same
chat. It sees its answer and one sentence that says what was wrong and names the words involved,
for example "You lost "per second". Keep it." The new answer goes through the same check; nothing
is accepted that the check would refuse.

By default these sentences are in English. A pack can give them in its own language with an
optional `feedback` object, which helps small models follow them:

```json
"feedback": {
  "retry": "Escreva só a descrição corrigida.",
  "reasons": {
    "still_mentions_effect": "Sua resposta ainda menciona \"{detail}\". Remova essa parte.",
    "lost_rate": "Você perdeu \"{detail}\". Mantenha.",
    ...
  }
}
```

`retry` is added after every sentence. `reasons` must hold exactly these 12 keys. `{detail}` is
replaced by the words the check found; it may appear once, and not at all in the last four:

| Key | `{detail}` holds |
|---|---|
| `still_mentions_effect` | the effect word still in the answer ("Stamina") |
| `removed_kept_effect` | the word of an effect that had to stay ("Magicka") |
| `lost_rate` | your `ratePhrase` as the description writes it ("per second") |
| `removed_unrelated` | the first deleted stretch that is not about the removed effect, in lower case |
| `not_deletion_only` | up to 5 words the original does not have, separated by commas |
| `number_added` | the number the answer added |
| `placeholder_missing` | the marker the answer dropped, such as `{A}` |
| `placeholder_added` | the marker the answer made up, such as `{C}` |
| `too_long`, `too_short`, `empty`, `multi_line` | nothing: write the sentence without `{detail}` |

The object is all or nothing: a missing key, an unknown key, an empty sentence or a misplaced
`{detail}` makes the whole pack invalid, and the log names the key
(`Language pack skipped: fr.json: "feedback.reasons.lost_rate" is missing`). Leave `feedback` out
to use the English sentences. Editing `feedback`, like any other change to a pack, makes the mod
generate every cached rewrite again on the next launch.

In an `--eval` report (see below), each item shows `attempts` (checked answers on the path that
gave the final result) and, when there was more than one, `history`: every answer with its
`reason` and `detail`. `acceptedAfterRetry` lists the texts that were only accepted after a retry
or on the second path; check those by hand like the others.

## Testing your pack

Everything you need comes with the AI pack. Run these commands in a terminal opened in
`Data/SKSE/Plugins/RemoveDrains/`.

1. Install your pack and launch the game once, to the main menu. The mod writes
   `descriptions.json` with every spell description of your game, in your language. With
   Mod Organizer 2, the file is in the `overwrite` folder (or the mod that collects SKSE output),
   under `SKSE/Plugins/RemoveDrains/`. Copy it next to `RemoveDrainsLLM.exe`.

2. Check that your pack recognizes your language:

   ```
   RemoveDrainsLLM.exe --detect descriptions.json
   ```

   It lists every text it would assign to another language, and how many texts each pack
   recognized. Almost every description of your game should be recognized as your `id`.
   Short names such as "Slows Target" may read as English; that is fine.

3. Run the model on your descriptions and write a report:

   ```
   RemoveDrainsLLM.exe --eval descriptions.json --manifest model.json --language FRENCH --detected --out report.json
   ```

   `--detected` picks the texts your pack recognizes. The summary shows how many rewrites were
   accepted and why the others were rejected. It runs a few minutes on a normal CPU.

4. Read `report.json`. For every item with `"status": "accepted"`, compare `original` with
   `text`. **Every accepted text must be right**: only the clauses of the removed effects
   (`variant`) are gone, everything else is unchanged. One wrong accepted text means a keyword
   or an example needs fixing.

   For rejected items, `candidate` shows what the model wrote and `reason` why it was refused:

   | Reason | What to change |
   |---|---|
   | `still_mentions_effect` | The model kept the effect. Add an example like that description. |
   | `removed_kept_effect` | The model removed an effect that should stay. Add an example where one effect stays. |
   | `removed_unrelated` | The model deleted words that are not about the effect. Check `connectives` and `damageWords`, then the examples. |
   | `lost_rate` | The model dropped "per second". Add an example that keeps it. |
   | `not_deletion_only` | The model reworded the text. Check that your answers only delete words. |

   Aim for at least 75% accepted, and no wrong accepted text.

5. Share the `.json` file. Say which game translation you tested with, the accepted share, and
   that you checked every accepted text.

## When something goes wrong

The mod writes to `RemoveDrains.log` (in `Documents/My Games/Skyrim Special Edition/SKSE/`):

- `Language pack skipped: fr.json: ...`: the file has an error; the message names the field.
- `Language pack: fr.json: example 3: ...`: an example breaks the rules (see above).
- `language pack fr.json (FRENCH) ignored: its prompt needs ... tokens`: the examples are too
  long.
- `Language packs: ENGLISH, PORTUGUESE, FRENCH.`: the packs in use.
- `Language FRENCH: 640 source texts (ENGLISH 12, FRENCH 628), ...`: how many descriptions each
  pack recognized in your game.
