<img src="packaging/arch/dev.bloodfin.BloodFin-256.png" width="160" alt="BloodFin icon: a triangle of bones dripping with blood">

# BloodFin

A native Jellyfin client for Linux, macOS and Windows, written in [Blood](https://github.com/anomalyco/blood). It plays films and TV shows, and keeps several servers and users signed in at once.

## Install

Everything is on the [releases page](https://github.com/hex248/BloodFin/releases).

| System                                                  | File                 | State                                |
| ------------------------------------------------------- | -------------------- | ------------------------------------ |
| Arch                                                    | `.pkg.tar.zst`       | In daily use on Hyprland with NVIDIA |
| Debian 12+, Ubuntu 24.04+ and their relatives           | `.deb`               | Beta                                 |
| Any other x86_64 Linux with glibc 2.35 or newer         | `.AppImage`          | Beta                                 |
| macOS 15+ on Apple silicon                              | `.dmg`               | Beta                                 |
| Windows 10 and 11, x86_64                               | `-setup.exe`, `.zip` | Beta                                 |

Beta means it was built and played a film on an automated machine, and hasn't been used much by a person. Linux needs a graphics card with Vulkan; Wayland and X11 both work, with less work for the processor on Wayland.

### Linux

```sh
sudo pacman -U bloodfin-bin-*.pkg.tar.zst           # arch
sudo apt install ./bloodfin_*_amd64.deb             # debian, ubuntu
chmod +x BloodFin-*.AppImage && ./BloodFin-*.AppImage
```

### macOS

Open the `.dmg` and drag BloodFin to Applications. It isn't signed with an Apple certificate, so the first launch is blocked. Open System Settings, then Privacy & Security, scroll down and choose Open Anyway. Allow it to find devices on your network, or it can't reach a server at home.

### Windows

Run the installer, or unpack the `.zip` and run `BloodFin.exe`. It isn't signed, so SmartScreen may stop it: choose More info, then Run anyway.

## Build and run

Install [Blood](https://github.com/anomalyco/blood), then the libraries.

On Arch:

```sh
sudo pacman -S --needed clang lld curl unzip patch mpv libsecret glib2 wayland \
    libglvnd libxkbcommon libxcb harfbuzz fontconfig freetype2
```

On macOS, install the Xcode command line tools and [Homebrew](https://brew.sh); the first build gets mpv from there.

On Windows, install Visual Studio Build Tools with the C++ workload, LLVM, 7-Zip, Git and vcpkg, and set `VCPKG_ROOT`. Use Git Bash started from a Visual Studio x64 developer prompt.

Then, from this folder:

```sh
scripts/build
build/bloodfin
```

The first build runs `scripts/setup`, which downloads Blood's UI toolkit and the system's other libraries, applies `patches/`, and installs the Blood version this project uses. Run `scripts/setup` again after changing a patch or a pinned version; it replaces `pkg/`.

To move the program elsewhere, take the whole `build` folder: it needs the files beside it.

Sign-ins are stored in the macOS keychain, the Windows Credential Manager, or the Linux keyring, where a service such as gnome-keyring has to be running. Without one, you sign in again at each launch.

To make the packages, in `dist/`:

```sh
packaging/linux/build deb        # needs docker, as does appimage
packaging/linux/build appimage
packaging/mac/package            # after scripts/build, on a mac
packaging/win/package            # after scripts/build, on windows
```

The Build workflow does all of this on GitHub, and plays a film with the macOS and Windows packages.

## Keys

| Key           | Anywhere           | While playing                  |
| ------------- | ------------------ | ------------------------------ |
| Arrows        | Move between items | Seek 10 seconds, change volume |
| Enter         | Open               |                                |
| Escape        | Back               | Leave full screen, then stop   |
| `/`, Ctrl/Cmd+K | Search             |                                |
| Space or `k`  |                    | Pause                          |
| `f` or F11    |                    | Full screen                    |
| `a`, `c`      |                    | Audio, subtitles               |
| `m`           |                    | Mute                           |
| `s`           |                    | Skip intro or credits          |
| `n`, `p`      |                    | Next, previous                 |

## Development

```sh
. scripts/env
blood check app native
blood test app
```

- `app/`: the interface and everything about Jellyfin
- `native/`: C code for video (mpv), HTTP, the keyring, media keys and server discovery
- `patches/`: changes to Blood's UI toolkit

Settings and the account list are in `accounts.json`, in `~/.config/bloodfin`, `~/Library/Application Support/BloodFin` or `%APPDATA%\BloodFin`. Set `BLOODFIN_MPV_LOG=1` to see mpv's messages.
