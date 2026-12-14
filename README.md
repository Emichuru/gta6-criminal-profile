# Criminal Profile

A [Kerosene](https://github.com/ACDevkit/Kerosene) addon for GTA VI story mode. It lets you set Jason's and Lucia's
**criminal profile** in game: Professional, Hardened, Violent, Psycho, or the permanent Irredeemable. It also adds a
slim on-screen bar that shows your current tier with the game's own tier icons.

![The profile bar in game](docs/bar.png)

## What it changes

The addon edits the same per-character values the game writes into your story save: the criminal score and the
tier lock. So the change is real and carries into your next save. It isn't just a menu label.

| Tier | Score the addon sets |
| --- | --- |
| Professional | 0 |
| Hardened | -34 |
| Violent | -56 |
| Psycho | -110 |
| Irredeemable (cracked Psycho) | -150 + permanent lock |

## Features

- **Per character** (F5 > Addons > Criminal Profile):
  - Pick a tier and apply it.
  - Fine-tune the score with a slider.
  - **Keep** a tier so the game can't drift it.
  - **Undo** back to the value the character had when you first changed it.
- **Profile bar**: hold **D-pad down** and the bar appears for 10 seconds for the character you're playing, then
  fades out. It also pops up briefly after you change something.
  - **Show Bar** can be set to *With D-pad Down*, *Always* or *Off*. Keyboard players can use *Always*, or *Preview Bar*.
  - Controllers: Xbox/XInput pads and PlayStation DualSense / DualShock 4 (USB or Bluetooth).
- Hides itself in Kerosene's clean mode (screenshots and photo mode).

## Requirements

- GTA VI with **ViceHook** and **Kerosene 0.10.0 or newer** (addon API 1.1).
- Made and tested on game build 1794606036. Kerosene's *About > Game Data* line tells you whether it found the
  character records in your build.

## Install

1. Download the release zip.
2. Extract it into the folder that holds your game's `vicehook` folder, so you end up with:
   - `vicehook\CriminalProfile.asi`
   - `vicehook\Kerosene\addons\emichuru.criminalprofile\bar\` (the bar images)
3. Start the game, or type `reload` in the ViceHook console. The menu is at **F5 > Addons > Criminal Profile**.

To uninstall, delete `vicehook\CriminalProfile.asi` and the `emichuru.criminalprofile` folder. Any tier you applied
stays in your saves. Set it back with the addon first if you want the original.

**Back up your saves before changing tiers.** Irredeemable sets the game's permanent lock.

## Build from source

You need Visual Studio 2022 or newer with *Desktop development with C++*.

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

This writes `build\CriminalProfile.asi`.

## How it works (for modders)

- A global (found by signature `48 8B 15 ?? ?? ?? ?? 89 CF 8B 82 48 01 00 00 4C 8B B2 50 01 00 00`) points to a
  hash map of story-character records:
  - `root+0x148` is the group count (low 28 bits) and `root+0x150` is the groups.
  - Each group is 0x1710 bytes: 16 control bytes followed by 16 slots of 0x170.
- In each slot:
  - `+0x000` is the character hash (Jason `0x257e5bac`, Lucia `0x2fe5af54`).
  - `+0x14C` is the criminal score (float).
  - `+0x150` is the tier lock (0 = none, 1 = forced Psycho, 2 = cracked Psycho / Irredeemable).
- The save serializer writes exactly these fields, which is how they were confirmed as the story values.
- Tier edges measured live are approximate: Professional > -14 > Hardened > -42.5 > Violent > -72 > Psycho.
- The player character is detected with `PLAYER_PED_ID` + `GET_ENTITY_MODEL`.
- All reads and writes are guarded, and nothing runs on extra threads except a short device search for PlayStation pads.

## Credits and license

- Code: MIT, (c) 2026 Emichuru. See [LICENSE](LICENSE).
- `src/kerosene_addon.h`: Kerosene, MIT (see `src/KEROSENE_LICENSE.txt`).
- Tier icons: Grand Theft Auto VI artwork (c) Rockstar Games. Not affiliated with or endorsed by Rockstar Games or Take-Two.
