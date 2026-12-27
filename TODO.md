# TODO

## Shelved: LAN co-op and online co-op (2026-12-16)
Taken out of the build for now (user's call). Nothing is deleted:
- version.dll: `netpad_install` (virtual pads, pad-list rebuild, `lockstep_install`) is only built with `/DRL_COOP`.
  Without it the log says `OFF  co-op: LAN / online co-op not built in`.
- Overlay: the "LAN co-op" tab, room polling (`refresh_room`), `draw_lan_tab` / `draw_sync` sit behind `#ifdef RL_COOP`.
- Server: `room.py`, `lockstep.py` and the `/api/room*` endpoints are still in the package, just unused.
- Code: `version_proxy/netpad.c` (virtual pads + lockstep), `ds4_bridge.c`, `overlay.cpp` LAN tab,
  `room.py`, `lockstep.py`; DOCUMENTATION.md has the design notes.

To bring it back:
1. Add `/DRL_COOP` to the `cl` line in `version_proxy/build.bat`.
2. Check the controller overlay with co-op on: blocking then happens in `np_read_local` (this PC's player only), so
   lockstep stays in sync. Test that the L3+R3 press is neutral for the other PCs too.
3. Then the open co-op work: the field test of online co-op through rooms, and lockstep desync checks.

## Later: Discord sign-in from the DLL (2026-12-27)
- Scrapped for now (user, 2026-12-27). The DLL signs in with Lumline itself only through the Steam ticket. Discord
  (browser / QR) still goes through the local server's auth.py, which goes away with the DLL-only plan.
- To bring it back: the DLL calls the Worker's /auth/discord/begin and polls /auth/result itself, keeps the token
  like the Steam one (lumline.bin) and hands it to the relay. Until then the overlay's Discord buttons can be hidden.

## Later: rival ghosts appear a few seconds into a challenge run (2026-12-27)
Your own ghost shows at once (from the save); each rival ghost shows about a second after the previous one. This is
the game's own behaviour, not Lumline: the challenge screen's request helper (AIO object +0x950, update 0x7905b0,
0x58-byte slots) has ONE ghost slot (slot 2: request 0x7afd40 -> download job 0x58a220 -> UserStorage
GetContentURL + HTTP), so ghosts load strictly one at a time; the server answers in ~2 ms and the file is already
on the PC (Lumline prefetches them). Every job wait in the exe is 100 ms (0x536780); where the rest of the ~1 s per
ghost goes is not pinned down yet. Fix idea: several ghost slots / parallel download jobs through a DLL code patch
(new code, crash risk; a live breakpoint watcher froze the game once - use hardware breakpoints or read-only).
Cosmetic: the last of 4 rivals appears ~3-4 s in.

## Later: mailbox (2026-12-26)
Taken out of the DLL and the Options tab (user's call); rlonline.ini `mailbox=` is no longer read.
It was: D3D9Ex flip model (D3DSWAPEFFECT_FLIPEX, 2+ back buffers, no lockable back buffer, no MSAA) with
PresentationInterval IMMEDIATE, in `settings_adjust_pp` (settings.cpp): no tearing, the newest frame shown.
Found: no effect in exclusive fullscreen (no flip model there); stutters in a normal window (DWM composes and, on a
1080p screen, squeezes a 1920x1080 window); only smooth in borderless fullscreen. Uneven pacing also when the game
draws faster than the refresh rate. The last code is in backups/mailbox_removed_2026-12-26/settings.cpp.
To bring it back: borderless fullscreen only, and think about a frame cap at the refresh rate to avoid judder.

## Later: shared online through Cloudflare (2026-12-22)
Status 2026-12-22: Worker + local sync built and DEPLOYED at https://rl-server.lumline.workers.dev (DOCUMENTATION.md §49).
Left: own domain later (lumline.com taken, lumline.net free); friends and bans admin; Discord sign-in on the Worker.
User's call: build it later. Plan (agreed): each player's PC keeps its own server for the game (UDP); a small
Cloudflare Worker (free tier: Workers + D1 database + R2 for ghosts) syncs what players share.
- Synced: scores / leaderboards, ghosts, friends, bans. Not synced: live play (co-op stays shelved).
- The Worker checks the Steam / Discord login itself (same as auth.py), applies the score checks (rdv.check_result),
  ghost matching and bans, and keeps only the one-way codes (Privacy Policy sections 13-18 must stay true).
- The local server pushes results and pulls boards over HTTPS; if the Worker is down the game keeps working locally.
- GitHub: releases + auto update (done), project page / Terms on GitHub Pages, a signed ban list.
- The user creates the GitHub organization LegendsEnhanced and its repos (see project names below).
- Backup option for live features later: Oracle Cloud Always Free machine running the Python server as is.

## Later: non-Steam copies (2026-12-22)
User's call: for now only Steam copies are supported and can use the server. The publishing version.dll makes no
player key (so no login, no linking) unless the game is the Steam exe with Valve's own steam_api.dll, on a signed-in
Steam account that owns Rayman Legends (app 242550), on top of the genuine Ubisoft Connect check. Other copies see
"Online play needs the Steam version of Rayman Legends ... Other versions will come later." The own build (server
development on the AIO copy) is not gated.
To support other copies later, each needs its own proof of a real copy, like the Steam licence check:
- Ubisoft Connect (Ubisoft Store) copies: the Uplay loader's account and ownership (UPLAY_USER / UPLAY_OVERLAY APIs),
  and a different exe build (identify it like rl_build_name does for steam/aio).
- Epic Games Store copies (if the game is sold there): its own launcher/ownership check.
- Keys: today the non-Steam key is per save name (playerkey.c); decide whether that stays or uses the store account.
- Overlay: per-store link buttons and messages; Terms/Privacy text for any new store data.

## Next: antivirus false positives (2026-12-22, updated 2026-12-26)
VirusTotal on version.dll: Symantec Packed.Generic.538, Cynet Malicious (score 100), VBA32 BScope.Trojan.Silverfox;
on 2026-12-26 (first components build, 682ca3a5...) also CrowdStrike Win/malicious_confidence_60% and Microsoft
Trojan:Win32/Wacatac.B!ml (both machine-learning verdicts): 5/70.
Done 2026-12-26:
- no PowerShell anywhere in the DLL: mod pack install/apply native (rcplib.cpp), Python unzip native (rl_unzip),
  Restart = a second copy of the game waits (server_boot.c restart_waiter; Steam exe -> steam://rungameid, quits).
- no 1.2 MB RCDATA blob: the server is downloaded from Lumline's signed releases (components.c). DLL 2.3 -> 1.05 MB.
- VERSIONINFO resource (version.rc).
Left: proxy version.dll (DLL sideloading, as Silver Fox malware uses), in-memory code patches and import hooks,
downloads, CryptUnprotectData (player key), no Authenticode signature, no reputation. User's side: Authenticode
signing (SignPath Foundation free for public open source; Certum open-source cert; Microsoft Trusted Signing) and
false-positive reports to Microsoft (Wacatac !ml: submit at microsoft.com/wdsi), Symantec, CrowdStrike, Cynet, VBA32.
Re-scan the new build first.

## Project names: DECIDED 2026-12-25
- **Legends Enhanced** = the project, ONE private repo `RE4L1/legends-enhanced` (made 2026-12-25; user's choice: one repo
  on the personal account, no organization). Folders: `legendary-upgrade/` (mod pack, from modpack_rebuild),
  `lumline/` (online part, from online_emu), `docs/` (Pages root = the mod pack boot script). Front page README; issues =
  the Terms' contact address. Filled by `<work folder>\export_repo.py` (allow-list; never secrets, logs, captures).
- **Legendary Upgrade** = the mod pack (renamed from Legends Restored the same day). Its mods = the GameBanana collection
  "Legendary Upgrade" (gamebanana.com/collections/240656, 6 mods); build.ps1 warns when collection and pins differ.
  Steam lines use re4l1.github.io/legends-enhanced (Pages and the launch line only work once the repo is public);
  launcher releases are tagged `launcher-v<ver>`.
- **Lumline** = the online part (version.dll, local server, the shared Worker). DLL releases (tag `v<ver>`) go in the
  same repo; update.cpp reads the release list and takes the newest non-pre-release with the three update files.
- TODO (user's call): no releases and no logo yet; "one DLL under the legends-enhanced repo later". Before going public:
  check the admin page's background picture (bg.jpg / bg-phone.jpg, from the user's own picture) and the lum icons
  (made from the game's texture) are OK to publish.
- Code and texts renamed 2026-12-25 (overlay title/About/welcome = Legends Enhanced; server, sign-in pages, Worker
  = Lumline; Terms 2026-12-25.1). Still named after the old project: the .rl-server folder (rlonline.ini became enhanced.ini on 2026-12-27)
  (renaming them moves players' data: only with a migration), the Discord app (not created yet).
- To do by the user: create the organization and the three repos, move the mod pack repo, then GitHub Pages.

## Earlier: project name ideas (2026-12-22)
User's idea: project **OpenLegends**, mod pack **Legends Restored**, online part **Lumline**. Checked 2026-12-22:
- Legends Restored, Lumline: no project found with these names; GitHub user/org names `legendsrestored`, `lumline`
  free (closest: "Lumenline", LED lights, US trademark, unrelated).
- OpenLegends: taken several times (GitHub org `openlegends` = Rust multiplayer game server/client, 11 repos;
  VictorTaelin/OpenLegends MOBA; Open Legends 2D engine on SourceForge; Open Legend tabletop RPG). If kept: use
  "OpenLegends for Rayman Legends" / `openlegends-rl`. Alternatives offered: Lumline as umbrella, Legends Project,
  Glade Works, Teensy Works. Trademark registers (USPTO/EUIPO) not checked yet. Keep "Rayman" out of the names.
- Renaming touches: overlay title/About/Credits, .rl-server folder, rlonline.ini, Terms/Privacy, pack.txt + Mods
  heading, repo names, Discord app name.

## Done: background control of the game for automated tests (2026-12-22)
Development DLL + RLONLINE_TEST_BACKGROUND=1 (version_proxy/devinput.cpp): post WM_KEYDOWN/WM_KEYUP to the game
window (scratchpad keys.ps1 does it) and the game takes them while in the background, menus and gameplay alike.
What it took: GetActiveWindow always = game window (input queries AIO 0xcfa1f0/0xcfa3a0 and the pause path
0xc4fbd9 check it); GetKeyState/GetAsyncKeyState report posted keys as held (0xFF80: the game tests 0x80); hold each
key ~1 s (in the background the game's frames are slow and a down+up in one frame is lost: key events are queued at
adapter+0x828 and set state +0x24 per frame, main loop 0x4028b2 -> 0x435bf0). Trace of key/focus messages in the log.
Not in the publishing DLL.

## Done: OnlineConfigHost.txt is not created for players (2026-12-22; fixed, DOCUMENTATION §48)
Cause of "Ubisoft servers are momentarily unavailable" in the test copy: the game folder had no
OnlineConfigHost.txt (127.0.0.1), so the game never asked our server for its online config. With the file copied in,
login -> config -> PRUDP worked and the Challenges room, Daily Challenge board and challenge start all ran on our
server (tested 2026-12-22 with the user's save copied into the test copy, keys posted in the background).
Nothing in version.dll or the pack installer creates this file: a player who installs only version.dll gets no
online. Fixed: version_proxy/confighost.cpp answers the game's read with a .rl-server copy.
Also: keys.ps1 must post the activation messages (default) - after a real focus loss, posted keys are ignored until
the game gets WM_ACTIVATEAPP(1)/WM_ACTIVATE/WM_SETFOCUS again.
## Later: missing country flags (2026-12-22)
The game's flag sheet (world/common/ui/icons/textures/flags.tga) has only 136 of the ~250 countries in its country
list (exe table AIO 0x9c358c). Missing ones include Israel, Iran, Iraq and most of Africa/Asia. For now rdv shows the
US flag for any country without a picture (FLAG_CODES / NO_FLAG_FALLBACK in rdv.py). Real fix: draw the missing
flags in the same style, add them to the sheet through the modpack, and find where the game maps a country id to a
cell (no table in the exe matched; the mapping is computed somewhere) so the new cells are used.

## Later: test the Profile button on the Steam exe (2026-12-25)
The Profile button on My Card (Profile Button mod + version.dll, profile_button.c) works on the AIO exe: shown,
labelled "Profile", presses reach the DLL. Still to check on the Steam exe with Steam running (publishing DLL):
- pressing it opens the player's Steam profile in the Steam overlay;
- other players' cards (leaderboards, friends) still keep the button hidden.
Later: what it should open for other players (their Steam profile needs their SteamID from the server).

## Later: in-game checks for All Exclusive Characters Added (2026-12-26)
Done and seen in game: Ray Plumber's wings, the other Rayman bone sets, Glob Plumber's piece swaps (modpack
docs/all_exclusive_characters.md). Still to check in game; to show the original bug, undo one fix at a time in the
mod library, re-apply, test, then restore:
- Ray Vaas and Far Glob show a name in the Heroes gallery.
- Splinter Ray's textures with the PC header vs the old Switch header (backlight in a strongly backlit level).
- A Moskito level as an affected costume (e.g. Ray Plumber) loads; with the old 0x12 version byte, does it softlock?
- Avelina's unlock requirement compared with Selena's.

## Later: added costumes online (2026-12-26)
Ghosts and leaderboard/profile data carry the player's costume. A player using a costume from All Exclusive
Characters Added (e.g. Ray Plumber) can reach players who don't have the mod, whose game has no such costume.
Test with two setups (mod on / mod off): race a ghost recorded with an added costume, view that player in Cups
Ranking and on their profile card. If the game without the mod crashes or shows nothing, decide on a fallback (e.g.
the server or the DLL swaps an unknown costume for the base character). Same question for a player who removes the
mod while an added costume is selected in their save.

## Later: faster level loads (2026-12-26)
The PS4 loads levels almost at once: at boot it keeps 467 MB of shared resources in memory (BootResourceMap_ORBIS.ipk
plus the .preres lists; levels.preres names each of the 131 levels' shared resources). The PC exe (Steam and AIO) has no
code for this and reads everything from the 6.6 GB Bundle_PC.ipk.
1. Background caching (first, ~1 hour, no risk): after the game starts, version.dll reads Bundle_PC.ipk in the
   background at low priority so Windows keeps it in its file cache; level loads then read from RAM. No game files
   change and the game's own memory is not used. Measure hub -> painting -> level load times before and after.
2. If that's not enough: check whether the PC holds the loading screen for a minimum time (DLL patch if so).
3. Bigger: move the PS4's shared resource set into persistentLoading_PC.ipk (the PC already keeps that bundle loaded).
   Needs reverse engineering to confirm the game keeps those resources between levels.
4. Full port of the PS4 preload system: weeks of engine work (loader and resource manager hooks), high crash risk.
   Only if 1-3 fall short.

## Later: use original console textures for 23 added costumes (2026-12-26)
All Exclusive Characters Added re-encodes 23 textures that also ship in the PS4 and Switch builds at the same path,
size and format (Rayman Assassin, Demo and Ubisoft costumes: rayman, duck, shootermoskitoray; plus ui_bar_globox_a8b,
ui_bar_rayman_a10, ui_bar_rayman_a11). The mod's copies are about 1 out of 100 away from the originals (average
colour off ~1.3/255, worst pixels ~11/100): invisible in game, so low priority.
If done: convert the console originals losslessly (port-tools/tex.py) and swap them in through the fixes mod, then
check those costumes in game.

## Later: Blue Player Cards mod (2026-12-26)
Built, not tested: gamebanana_uploads/RL_Blue_Player_Cards_1.0.0.zip (folder RL_Blue_Player_Cards).
On PS4/Switch, other players' cards use a blue suitcase background (drcmenumystuff_v2.tga); your own stays brown.
PC has no v2 texture. GameBanana mod 513954 (Alternate suitcase background, Blaster 3800) turns every suitcase blue;
license CC BY-NC-ND, so this mod uses none of its files.
Changes:
1. Adds world/common/ui/drcmenubuttons/textures/drcmenumystuff_v2.tga.ckd: the Switch texture, lossless (DXT1, 2048x1024).
2. world/common/ui/menuhome/x360/menuhome_playercard.isc.ckd: PC's own file with one reference changed,
   drcmenumystuff.tga (CRC e990c48d) -> drcmenumystuff_v2.tga (CRC 483f17f7, from the console file).
Open:
- Installed and tested 2026-12-27 (own mod in the library): another player's card (Polokus) is blue, their
  Statistics page brown as expected. Own card: brown from My Stuff, blue from Cups Ranking
  (same screen as other players', as intended). Works; stays installed in the Steam folder for now.
- Statistics page stays brown for everyone. Consoles have two backgrounds there (background, background_2) and
  the exe picks one; PC has only one and no code for it. Full fix = DLL hook that swaps the background when
  viewing someone else's stats (needs reverse engineering first).
- Decide whether to add it to Legendary Upgrade or publish it; a comment for the modder was drafted in chat.
