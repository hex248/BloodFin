<img src="packaging/arch/dev.bloodfin.BloodFin-256.png" width="160" alt="BloodFin icon: a triangle of bones dripping with blood">

# BloodFin

A native Jellyfin client for Linux, macOS and Windows, written in [Blood](https://github.com/anomalyco/blood). It plays films and TV shows, and keeps several servers and users signed in at once.

Website: [bloodfin.oliverbryan.com](https://bloodfin.oliverbryan.com)

## Install on Linux

Packages for x86_64 are on the [releases page](https://github.com/hex248/BloodFin/releases).

| System                                          | File           | State                                |
| ----------------------------------------------- | -------------- | ------------------------------------ |
| Arch                                            | `.pkg.tar.zst` | In daily use on Hyprland with NVIDIA |
| Debian 12+, Ubuntu 24.04+ and their relatives   | `.deb`         | Beta                                 |
| Any other Linux with glibc 2.35 or newer        | `.AppImage`    | Beta                                 |

Beta means it was built and played a film on an automated machine, and hasn't been used much by a person. It needs a graphics card with Vulkan. Wayland and X11 both work, with less work for the processor on Wayland.

```sh
sudo pacman -U bloodfin-bin-*.pkg.tar.zst           # arch
sudo apt install ./bloodfin_*_amd64.deb             # debian, ubuntu
chmod +x BloodFin-*.AppImage && ./BloodFin-*.AppImage
```

## Install on macOS

There is no download for macOS: you build the app on your own Mac. It needs an Apple silicon Mac with macOS 15 or newer, and is in beta.

1. Install Apple's command line tools with `xcode-select --install`, and [Homebrew](https://brew.sh).
2. Install Blood, then open a new terminal:

   ```sh
   curl -fsSLO https://raw.githubusercontent.com/anomalyco/blood/v0.0.26/tools/install/install.sh
   sh install.sh --version 0.0.26
   echo 'export PATH="$HOME/.blood/bin:$PATH"' >> ~/.zprofile
   ```

3. Build BloodFin and copy it to Applications:

   ```sh
   git clone https://github.com/hex248/BloodFin
   cd BloodFin
   scripts/setup && scripts/build && packaging/mac/package
   cp -R dist/BloodFin.app /Applications/
   ```

The first build also gets mpv from Homebrew. Its libraries are copied into the app, so the app keeps working if you remove mpv later.

When macOS asks, allow BloodFin to find devices on your network, or it can't reach a server at home.

## Install on Windows

BloodFin for Windows is in beta, and needs 64-bit Windows 10 or 11. Download the newest `-setup.exe` from the [releases page](https://github.com/hex248/BloodFin/releases) and run it. It installs for you only, and adds BloodFin to the Start menu. Not every release has one.

The installer isn't signed, so Windows may show a "Windows protected your PC" warning. To go on, choose **More info**, then **Run anyway**.

### Build it yourself

This needs a processor with AVX2 (most since 2013) and several gigabytes of space for the build tools.

1. In PowerShell, install the build tools. Windows asks for permission a few times:

   ```powershell
   winget install --id Git.Git
   winget install --id LLVM.LLVM
   winget install --id 7zip.7zip
   winget install --id JRSoftware.InnoSetup --scope machine
   winget install --id Microsoft.VisualStudio.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
   ```

2. In a new PowerShell window, install Blood and vcpkg:

   ```powershell
   cd $HOME
   Invoke-WebRequest https://raw.githubusercontent.com/anomalyco/blood/v0.0.26/tools/install/install.ps1 -OutFile install-blood.ps1
   powershell -ExecutionPolicy Bypass -File install-blood.ps1 -Version 0.0.26
   git clone https://github.com/microsoft/vcpkg
   .\vcpkg\bootstrap-vcpkg.bat
   ```

3. From the Start menu, open **x64 Native Tools Command Prompt for VS** and build the installer:

   ```bat
   cd /d %USERPROFILE%
   git clone -c core.autocrlf=false https://github.com/hex248/BloodFin
   cd BloodFin
   set VCPKG_INSTALLATION_ROOT=%USERPROFILE%\vcpkg
   set PATH=C:\Program Files\LLVM\bin;C:\Program Files\7-Zip;%PATH%
   "C:\Program Files\Git\bin\bash.exe" -c "scripts/setup && scripts/build && packaging/win/package"
   ```

4. Run the `-setup.exe` it made in `dist`.

## Update on macOS or Windows

If you downloaded the Windows installer, close BloodFin and run the newer one.

If you built it yourself, close BloodFin and run `git pull` in the `BloodFin` folder. Then repeat step 3 without the `git clone` line, and on Windows step 4 as well. On macOS, delete the old app from Applications before copying the new one. macOS may ask whether the new build can use your saved sign-ins.

## Build and run on Linux

Install [Blood](https://github.com/anomalyco/blood), then the libraries and [Rust](https://rustup.rs). On Arch:

```sh
sudo pacman -S --needed clang lld curl git patch mpv libsecret glib2 wayland \
    libglvnd libxkbcommon libxcb harfbuzz fontconfig freetype2
```

Then, from this folder:

```sh
scripts/build
build/bloodfin
```

The first build runs `scripts/setup`, which downloads Blood's UI toolkit, builds the graphics library it draws with, applies `patches/`, and installs the Blood version this project uses. Run `scripts/setup` again after changing a patch or a pinned version; it replaces `pkg/`.

To move the program elsewhere, take the whole `build` folder: it needs the files beside it.

Sign-ins are stored in the macOS keychain, the Windows Credential Manager, or the Linux keyring, where a service such as gnome-keyring has to be running. Without one, you sign in again at each launch.

To make the Linux packages, in `dist/`, with Docker:

```sh
packaging/linux/build deb
packaging/linux/build appimage
```

The Build workflow makes the packages for every system on GitHub, and plays a film with the macOS and Windows ones.

## Keys

| Key                           | Anywhere           | While playing                  |
| ----------------------------- | ------------------ | ------------------------------ |
| Arrows                        | Move between items | Seek 10 seconds, change volume |
| Enter                         | Open               |                                |
| Escape                        | Back               | Leave full screen, then stop   |
| `/`, Ctrl/Cmd+K               | Search             |                                |
| Space or `k`                  |                    | Pause                          |
| `f` or F11                    |                    | Full screen                    |
| `a`, `c`                      |                    | Audio, subtitles               |
| `m`                           |                    | Mute                           |
| `s`                           |                    | Skip intro or credits          |
| `n`, `p`                      |                    | Next, previous                 |
| Ctrl+Left/Right, Page Up/Down |                    | Previous, next chapter         |
| `[`, `]`                      |                    | Slower, faster                 |
| `z`, `x`                      |                    | Subtitles earlier, later       |

## Seek bar thumbnails

The pictures come from your Jellyfin server, which doesn't make them by default. As an admin:

1. In Dashboard > Libraries, choose **Manage library** for each library, tick **Enable trickplay image extraction** and save
2. In Dashboard > Scheduled Tasks, run **Generate Trickplay Images**. This can take a long time for a big library

## Development

```sh
. scripts/env
blood check app native
blood test app
```

- `app/`: the interface and everything about Jellyfin
- `native/`: C code for video (mpv), HTTP, the keyring, media keys and server discovery
- `patches/`: changes to Blood's UI toolkit

Settings, the account list, the audio and subtitles picked for each show and the order of each library are in `accounts.json`, in `~/.config/bloodfin`, `~/Library/Application Support/BloodFin` or `%APPDATA%\BloodFin`. Set `BLOODFIN_MPV_LOG=1` to see mpv's messages.

## License and credits

BloodFin is free software under the [GNU General Public License](LICENSE), version 3 or any later version.

The AppImage includes mpv and other libraries from Ubuntu. Their licenses, and links to their source, are inside it in `usr/share/doc/bloodfin/libraries`. To unpack it, run it with `--appimage-extract`.

The icon is based on the [Jellyfin logo](https://github.com/jellyfin/jellyfin-ux) by the Jellyfin project, changed and shared under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). BloodFin is not made or endorsed by the Jellyfin project.
