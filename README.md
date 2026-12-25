<img src="packaging/arch/dev.bloodfin.BloodFin-256.png" width="160" alt="BloodFin icon: a triangle of bones dripping with blood">

# BloodFin

A native Jellyfin client for Linux, written in [Blood](https://github.com/anomalyco/blood). It plays films and TV shows, and keeps several servers and users signed in at once.

It needs an x86_64 machine running Wayland, and has only been tested on Hyprland with an NVIDIA card.

## Install on Arch

The package has a launcher entry and installs the libraries it needs. While the repo is private, `gh` has to be signed in to download it:

```sh
gh release download v0.1.0 -R hex248/BloodFin -p '*.pkg.tar.zst'
sudo pacman -U bloodfin-bin-0.1.0-1-x86_64.pkg.tar.zst
```

To build the package yourself from the released binary:

```sh
cd packaging/arch
gh release download v0.1.0 -p '*.tar.gz'
makepkg -si
```

Remove it with `sudo pacman -R bloodfin-bin`.

## Build and run

Install [Blood](https://github.com/anomalyco/blood), then the libraries. On Arch:

```sh
sudo pacman -S --needed clang lld curl unzip patch mpv libsecret glib2 wayland \
    libglvnd libxkbcommon libxcb harfbuzz fontconfig freetype2
```

Then, from this folder:

```sh
scripts/build
build/bloodfin
```

The first build runs `scripts/setup`, which downloads Blood's UI toolkit and wgpu-native, applies `patches/`, and installs the Blood version this project uses. Run `scripts/setup` again after changing a patch or a pinned version; it replaces `pkg/`.

To move the program elsewhere, take the whole `build` folder: it needs the files beside it.

Sign-ins are stored in the system keyring, so a keyring service such as gnome-keyring has to be running. Without one, you sign in again at each launch.

## Keys

| Key           | Anywhere           | While playing                  |
| ------------- | ------------------ | ------------------------------ |
| Arrows        | Move between items | Seek 10 seconds, change volume |
| Enter         | Open               |                                |
| Escape        | Back               | Leave full screen, then stop   |
| `/` or Ctrl+K | Search             |                                |
| Space or `k`  |                    | Pause                          |
| `f` or F11    |                    | Full screen                    |
| `a`, `c`      |                    | Audio, subtitles               |
| `m`           |                    | Mute                           |
| `s`           |                    | Skip intro or credits          |
| `n`, `p`      |                    | Next, previous                 |

## Development

```sh
blood check app native
blood test app
```

- `app/`: the interface and everything about Jellyfin
- `native/`: C code for video (mpv), HTTP, the keyring, media keys and server discovery
- `patches/`: changes to Blood's UI toolkit

Settings and the account list are in `~/.config/bloodfin/accounts.json`. Set `BLOODFIN_MPV_LOG=1` to see mpv's messages.
