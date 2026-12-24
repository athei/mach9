# Mach9.app

Mach9.app runs Windows games on Mach9 ([README](../README.md)).
Direct3D 9 games run on [mtld3d](internals.md#mtld3d), Mach9's own
Direct3D 9 implementation, which draws straight on Metal. It needs a Mac
with Apple silicon and a recent macOS; macOS tells you when yours is too
old to open it.

## Install

1. Download
   [Mach9.dmg](https://github.com/athei/mach9/releases/latest/download/Mach9.dmg)
   and drag Mach9 to Applications. It does not update itself when started
   from the disk image.
2. Open it from Applications. macOS shows "Background Items Added", which
   means the Dock menu is set up. With no game added yet, Mach9 asks for
   one (see [Add a game](#add-a-game)).
3. Right-click its Dock icon and choose Options, Keep in Dock.

Once Mach9 is in the Dock and not running, right-clicking its icon shows
the Dock menu:

<p align="center">
  <img
    src="images/dock-menu.jpg"
    width="298"
    alt="Mach9 Dock menu with a list of games and the menu items">
</p>

## Add a game

Choose New Executable… in the Dock menu. The window has these fields:

- Name: the name in the Dock menu. Left empty, it is the executable's
  name.
- Executable: the Windows `.exe`, typed or picked with Choose….
- Arguments: the arguments passed to it.
- Environment: environment variables, one `NAME=value` per line.
- Save as new game: on by default. Turn it off to run something once,
  such as an installer, without adding it to the menu.

Run starts it.

Install games into a normal macOS folder such as `~/Games`, not into the
prefix's `C:` drive, so they survive a prefix reset. Windows installers see
the root of your Mac as drive `Z:`, so that folder is
`Z:\Users\<you>\Games\<Game>`. When the installer is done, add the
installed game's `.exe` with Save as new game on.

Steam works the same way:

1. Run the Windows Steam installer with Save as new game off.
2. Install it to `Z:\Users\<you>\Games\Steam`.
3. Add `steam.exe` from `~/Games/Steam` as a game.

Steam's library then also lives outside the prefix.

## Play

The checked game in the Dock menu is the selected one. Clicking the Dock
icon starts it, and choosing another game in the menu selects and starts
that one. While a game runs, the Dock shows the normal menu of a running
app, so switch games between sessions.

## Settings

Open Config Folder shows `~/Library/Application Support/app.mach9/`:

- `gamelauncher.toml`: the defaults every game starts from.
- `games/<Name>.toml`: one file per game. Renaming the file renames the
  game.
- `prefix/`: the Wine prefix, shared by all games.
- `gamelauncher.log`: the output of the last launch.

Comments in `gamelauncher.toml` and in each game file explain every option.

A setting at the top level of these files is for every process of a launch,
and a built-in rule for one program wins over it. A block that names the
program wins over both. A
[built-in rule](compatdb.md#direct3d-backends) hides D3D12 from the x64 World
of Warcraft client, for example, and this block allows it D3D12, on
[Mullion](internals.md#mullion). The client then uses D3D12 only when it is
started with `-d3d12`; a program that starts it can ask for D3D11:

```toml
[process."wow"]
exe = "Wow.exe"
company = "Blizzard Entertainment"
dxgi = "dxmt-mullion"
dll_overrides = ["d3d12,d3d12core=default", "dxcore=default"]
```

To reset the prefix, quit all games and delete `prefix/`. The next launch
creates a new one. Games installed outside it keep working.

## Updates

Mach9 checks for updates from time to time when it starts. Check for
Updates… in the Dock menu checks right away. Website in the Dock menu
opens [mach9.app](https://mach9.app), which links the latest download and
its release notes.

The first launch after an update refreshes the Dock menu. After an update
to 0.3.0 or earlier, run `killall Dock` once to see the new menu.

Mach9 0.1.0, 0.2.0-rc.1 and 0.2.0-rc.2 do not update themselves, and
Check for Updates… in them shows an error. To update one of them,
download
[Mach9.dmg](https://github.com/athei/mach9/releases/latest/download/Mach9.dmg)
and replace Mach9 in Applications with the new one. Your games and
settings stay.

The comments in config files an earlier Mach9 wrote link to
`docs.mach9.app`, which no longer exists. The same pages are on
`mach9.app`: replace the host in the link.

## Licences

Licenses in the Dock menu opens, in Finder, the folder with the licence
texts of Mach9 and of what it ships, with `SOURCES.md` selected. That file
names, for each component under a GNU licence (GPL or LGPL), the source it
was built from and where to get it. The texts of the Wine engine are in the
folder `engine`.

## When something goes wrong

- The Dock menu shows no games, only Options and Open: open Mach9 once from
  Applications, then remove it from the Dock and add it again.
- A game does not start or crashes: look in `gamelauncher.log` in the
  config folder.
- Report problems in the [issues](https://github.com/athei/mach9/issues),
  with the log attached.
