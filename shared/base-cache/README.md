# Base description cache

`descriptions.base.json` is the prebuilt cache of AI-rewritten spell descriptions that ships in
the main download as `SKSE/Plugins/RemoveDrains/descriptions.base.json`
(`specs/004-prebuilt-description-cache/contracts/base-cache-file.md`). The plugin reads it with
or without the AI pack and never writes it.

Do not edit it by hand. Produce it from a complete local cache with the worker:

```powershell
build/release/RemoveDrainsLLM.exe --build-base <MO2>/overwrite/SKSE/Plugins/RemoveDrains/descriptions.json `
  --manifest <AI pack>/SKSE/Plugins/RemoveDrains/model.json `
  --out shared/base-cache/descriptions.base.json
```

Run it with the same worker build and language packs that the AI pack ships, so the versions
match. Every build copies the file next to the DLL when `SKYRIM_MODS_FOLDER` is set.
