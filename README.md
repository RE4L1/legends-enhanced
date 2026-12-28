# Legends Enhanced

Free, unofficial fan project for **Rayman Legends** on PC. Not made, endorsed or supported by Ubisoft.

This repository is **`version.dll`**: dropped next to the game, it adds an in-game overlay (F1) with the Mods and
Options tabs, offers the mod pack below on first start (installed with a progress window, no restart needed), and
runs Lumline's online part inside the game.

| Project | What it is |
|---|---|
| [**Legendary Upgrade**](https://github.com/RE4L1/legendary-upgrade) | A mod pack built from the mods in the [Legendary Upgrade collection](https://gamebanana.com/collections/240656) on GameBanana. |
| [**Lumline**](https://github.com/RE4L1/lumline) | The online service that brings the game's online features back (challenges, leaderboards, ghosts, friends). **Steam only**: it needs the Steam version of the game with a genuine Ubisoft Connect; on other versions the overlay says so and nothing online is changed. Its client is in [lumrelay.cpp](https://github.com/RE4L1/lumline/blob/main/lumrelay.cpp) in RE4L1/lumline (view-only licence). |

Each project is its own repository; the folders `legendary-upgrade/` and `lumline/` here are links to them (Git
submodules), so taking one down leaves the others.

## Building version.dll

Windows, Visual Studio 2022 Build Tools (x86) and Python 3.8+. Once per checkout, make the shared client secret (it is
not in the repo): `python -I tools/make_client_secret.py`. Then `version_proxy\build.bat` (add `publish` for the
publishing build).

To get everything in one folder: `git clone --recurse-submodules https://github.com/RE4L1/legends-enhanced`.

Terms of use and privacy: [Lumline's TERMS.txt](https://github.com/RE4L1/lumline/blob/main/TERMS.txt). Questions and
problem reports: [Issues](../../issues).

Rayman, Rayman Legends and Ubisoft are trademarks of Ubisoft Entertainment. No game files are included here: the mod
pack downloads its mods from GameBanana, and Lumline needs your own copy of the game.
