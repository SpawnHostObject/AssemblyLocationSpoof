# MonoBridge

Spoofs the on-disk location of an injected assembly. When the game asks where the assembly lives, the path is returned as a legitimate assembly inside the game's `Managed` folder instead of the real location.

## Usage

Inject the DLL into a Unity game (Mono backend).

## How it works

- `DLL_PROCESS_ATTACH` spawns a thread that runs `InjectRoute()`
- Waits for `mono-2.0-bdwgc.dll` to load, then resolves a set of Mono API exports
- Finds the Mono root domain and calls `mono_thread_attach` so the injected thread can call managed code
- Hooks `RuntimeAssembly.get_Location` (via MinHook) — when the result contains `"monotest"`, the returned path is replaced with a fake path pointing to `<Game>_Data\Managed\UnityEngine.CoreModule.dll`
- Loads the mod from a hardcoded path (`C:\Users\VBS\Desktop\monotest.dll` — change this for your setup)
- Finds class `TestMod.Bootstrap` and invokes its parameterless `Init()` with `mono_runtime_invoke`

## Notes

- Logs are written to `MonoBridge.log` (Desktop first, then current directory).
- The mod path, log path, and `TestMod.Bootstrap.Init` entry point are hardcoded — edit them for your own use.