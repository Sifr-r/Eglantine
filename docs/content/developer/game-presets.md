# Recommended game settings

`src/common/game_presets.h` contains the `Settings::game_presets` catalogue, keyed
by program ID. Each entry supplies a display name and the settings to recommend:

```cpp
{0x0100000000000000ULL,
 {"Example Game",
  {{"backend", RendererBackend::Vulkan},
   {"resolution_setup", ResolutionSetup::Res1X},
   {"use_asynchronous_shaders", true}}}},
```

Use the registered labels from `src/common/settings.h` as keys. Values accept
enums, booleans, and numbers. Only list the settings the game needs; unlisted
settings retain the user's preferences. Recommendations must use switchable
settings so they can be applied without changing global preferences.

The catalogue and preset application helpers are available to frontend callers.
The desktop shell and SDL hosts launch with the effective configuration for the
game. To validate a catalogue entry and exercise the application helpers, run
`./build/bin/tests "[game_presets]"`.
