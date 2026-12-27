# Is it safe? Everything Legends Enhanced connects to

This page lists every connection Legends Enhanced makes, what it sends and what it receives, with a link to the
source code that does it. Nothing else leaves your PC.

- **No Ubisoft password is ever asked for, sent or stored.** The game's Ubisoft sign-in is answered on your own PC.
- **Your save files are never read, changed or uploaded.**
- **No telemetry, ads or trackers.** Nothing is sent unless you choose the online part (Lumline).
- **Everything downloaded is checked** against a SHA-256 fingerprint, and updates must carry the project's signature.

## What runs on your PC

| Part | What it is | Source |
|---|---|---|
| `version.dll` | Loaded by the game from its own folder. Adds the overlay (F1), the mod manager and the first-start window, and answers the game's online requests inside the game itself, passing them to Lumline. It listens only on `127.0.0.1` (this PC): other computers can't reach it. Nothing else is started. | [version_proxy/](version_proxy/), the online part in [lumrelay.cpp](https://github.com/RE4L1/lumline/blob/main/lumrelay.cpp) (RE4L1/lumline, view only) |

Files written: the game folder gets `version.dll` and its settings (`enhanced.ini`), plus the mods you install (as
Rayman Control Panel mods, so the original files are kept). The mod pack's files and your answers in the first-start
window (`boot.ini`) are kept in `%USERPROFILE%\.rl-server`; your Lumline sign-in in
`%LOCALAPPDATA%\RLOnline\lumline.bin`, encrypted so only your Windows account can read it.

## Every outside connection

| To | When | Sends | Receives | Code |
|---|---|---|---|---|
| `github.com`, `api.github.com` | First start; about 20 s after each game start (update check) | Nothing but the request for the file or the release list | Updates and the mod pack's patch set. Each is checked: SHA-256 and the project's ECDSA signature | [components.c](version_proxy/components.c), [update.cpp](version_proxy/update.cpp) |
| `gamebanana.com` | Only when you install the mod pack | Nothing but the download request | The original mod files, each checked against its SHA-256 | [rcplib.cpp](version_proxy/rcplib.cpp) |
| **Lumline** `rl-server.lumline.workers.dev` | While you play online, only after you accept the Terms | See below | Challenges, leaderboards, ghosts, messages, friends | [lumrelay.cpp](https://github.com/RE4L1/lumline/blob/main/lumrelay.cpp) (RE4L1/lumline, view only), [overlay.cpp](version_proxy/overlay.cpp) (`lum_http`) |
| Steam (through the game's own `steam_api.dll`) | Sign-in to Lumline | A one-time Steam sign-in ticket, which Lumline checks with Steam | Your SteamID (used as your Lumline login) | [overlay.cpp](version_proxy/overlay.cpp) (`ticket_login`) |

## What Lumline receives and keeps

Only while you are signed in to Lumline:

- **Your Lumline profile:** the name of your game profile, costume, country, status and the stats the game shows on your player card.
- **Your challenge results:** scores, times and the ghost of your best run (so others can race it).
- **Your friends list** and challenge messages you send in game.
- **The game's online requests** for challenges, leaderboards, ghosts and friends, as the game makes them, to
  answer them. The game's own sign-in is answered on your PC and never sent.

Lumline never receives your Steam password, your save files, files from your PC, or your IP address
beyond what any web request carries. **Options → Delete Account** in the overlay (F1) deletes everything Lumline
stores about you (the request, `DELETE /v1/me`, is sent by [overlay.cpp](version_proxy/overlay.cpp)).

## Check it yourself

- All the code that runs on your PC is public: `version.dll`, in this repository. The Lumline service itself runs
  on Cloudflare; what it receives is exactly what the code above sends.

- The `version.dll` on the release page is built from this repository; its SHA-256 is listed with the release, and
  the launch option checks it before use.
- Every address above appears in the code exactly as linked. Searching the sources for `http` shows the full list.
