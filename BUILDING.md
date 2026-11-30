# Build and install the FFXI-FSR4 tools on Windows

The **standalone FSR probe** runs a test scene on your graphics card. The **ReShade add-on** can collect FFXI diagnostics and run an opt-in Native AA experiment in the game.
- **I have a build ZIP.** Start at [Use a prebuilt ZIP](#use-a-prebuilt-zip).
- **I have the source files.** Start at [Build the tools yourself](#build-the-tools-yourself).
- **I want to try AMD FSR on my PC.** Once you have the tools, go to [Run the standalone FSR probe](#run-the-standalone-fsr-probe).
- **I want to try FSR in FFXI.** Go to [Try in-game Native AA](#try-in-game-native-aa).
- **I want to collect a trace from FFXI.** Once you have the tools, go to [Install the FFXI diagnostic](#install-the-ffxi-diagnostic).

## Use a prebuilt ZIP

Sign in to GitHub and open a successful **Build validation tools** run from the `validation-tools` branch that includes the Native AA worker. [Build runs](https://github.com/thecursedcometh2/FFXI-FSR4/actions/workflows/build.yml?branch=validation-tools) Download **ffxi-fsr-validation** from **Artifacts**. Extract the download. If it contains an inner ZIP, extract that ZIP too. You can also use a ZIP made with the packaging command below.

Open the extracted folder in File Explorer. At the same level you should see `probe`, `trace`, `ffxi-fsr-runtime`, and `scripts`. Keep these folders together. If a build ZIP is unavailable, use the source build steps below.

To open PowerShell in the extracted folder, click the File Explorer address bar, type `pwsh`, and press **Enter**. Install [PowerShell 7](https://learn.microsoft.com/en-us/powershell/scripting/install/install-powershell-on-windows) if Windows cannot find `pwsh`. Install [Git for Windows](https://git-scm.com/download/win) if you plan to download the AMD runtime with the included script. You can skip both for a diagnostic-only install through File Explorer.

If you are running the standalone probe, paste this line in the PowerShell window. It tells the next section where your executables are.

```powershell
$toolsPath = '.'
```

## Build the tools yourself

### 1. Install the build programs

1. Install **Visual Studio 2022 Community** or **Build Tools for Visual Studio 2022**. In the installer, select **Desktop development with C++**. In the installation details, make sure **MSVC v143 C++ x64/x86 build tools** and a **Windows 10 or Windows 11 SDK** are selected. If you already have Visual Studio 2022, open **Visual Studio Installer**, select **Modify**, and check those components. [Visual Studio downloads](https://visualstudio.microsoft.com/downloads/)
2. Install **CMake 3.24 or newer**. If you use the CMake installer, select the option to add CMake to **PATH** so PowerShell can find it. [CMake downloads](https://cmake.org/download/)
3. Install **Git for Windows** and **PowerShell 7**. Keep Git's option to make `git` available from the command line. Reopen File Explorer and PowerShell after installing tools so they pick up the new commands. [Git for Windows](https://git-scm.com/download/win) · [PowerShell 7](https://learn.microsoft.com/en-us/powershell/scripting/install/install-powershell-on-windows)

### 2. Open the source folder

Get the current project source onto your Windows PC. If the version on GitHub contains `CMakeLists.txt` and `scripts`, choose **Code → Download ZIP** there. If the files are only in the Codex workspace, transfer that copy first. If you received a ZIP of the source, right-click it and choose **Extract All**. Use a folder you can write to, such as `C:\Projects\FFXI-FSR4`. In File Explorer, open the folder that directly contains `CMakeLists.txt` and the `scripts` folder. The ZIP may have added an extra folder level.

Click the address bar, type `pwsh`, and press **Enter**. Paste or type the commands below into that window, one line at a time. Press **Enter** after each line and wait for the prompt to return. Keep using the same window until you finish.

```powershell
$PSVersionTable.PSVersion
git --version
cmake --version
Test-Path .\CMakeLists.txt
```

Expect PowerShell 7 or newer, a Git version, CMake 3.24 or newer, and `True` on the last line. If a command is missing, check Step 1. If you see `False`, reopen PowerShell from the folder containing `CMakeLists.txt`.

### 3. Download the build dependencies

```powershell
.\scripts\Fetch-Dependencies.ps1
```

This downloads the pinned AMD SDK headers and ReShade source files. Wait for `Verified pinned dependencies`. A Git message about a *detached HEAD* is expected for the pinned ReShade version. Keep the `deps` folder where the script creates it.

If PowerShell says the script was blocked because it came from a download, review the script and its source. For a trusted copy, right-click `Fetch-Dependencies.ps1` in File Explorer, select **Properties**, and use **Unblock** if Windows offers it. If your PC is managed and still blocks the script, check with its administrator.

### 4. Build the 64-bit probe and Native AA worker

Run each command in order. Stop at the first error so you can see which step failed.

```powershell
cmake -S . -B out/x64 -G "Visual Studio 17 2022" -A x64 -DFFXI_BUILD_PROBE=ON
cmake --build out/x64 --config Release --parallel
ctest --test-dir out/x64 -C Release --output-on-failure
.\out\x64\Release\ffxi-fsr-probe.exe --check-shaders
cmake --install out/x64 --config Release --prefix out/stage
```

The first command prepares the build and the second creates the executable. Look for `100% tests passed` and `Compiled both standalone raster shaders` before running the last command. That command installs the probe and the Native AA worker, each with its settings file.

### 5. Build the 32-bit diagnostic and sharing client

FFXI and its diagnostic add-on use a 32-bit process even on 64-bit Windows. This build also supplies the small 32-bit program used by the standalone sharing test.

```powershell
cmake -S . -B out/x86 -G "Visual Studio 17 2022" -A Win32 -DFFXI_BUILD_TRACE=ON -DBUILD_TESTING=OFF
cmake --build out/x86 --config Release --parallel
cmake --install out/x86 --config Release --prefix out/stage
Get-ChildItem .\out\stage\probe, .\out\stage\trace
$toolsPath = '.\out\stage'
```

| Folder | Expected files |
| --- | --- |
| `out\stage\probe` | `ffxi-fsr-probe.exe`, `probe.ini` |
| `out\stage\ffxi-fsr-runtime` | `ffxi-fsr-runtime.exe`, `runtime.ini` |
| `out\stage\trace` | `ffxi-pass-trace.addon32`, `ffxi-share-client.exe` |

If you want a ZIP to move to another Windows PC, run `.\scripts\Package.ps1` from the source folder. It creates `out\ffxi-fsr-validation.zip` and prints its SHA-256 checksum. If that ZIP already exists, use another filename, for example `.\scripts\Package.ps1 -Output out/ffxi-fsr-validation-2.zip`.

## Run the standalone FSR probe

Use the same PowerShell window where you set `$toolsPath`. If you reopened PowerShell, set it again to `'.\out\stage'` from the source folder or `'.'` from the extracted ZIP folder. Use Windows 11 and a current graphics driver for the first test. See [Compatibility](COMPATIBILITY.md) for Windows 10 and GPU details.

### 1. Run a baseline

Open the probe's saved settings in Notepad.

```powershell
notepad (Join-Path $toolsPath 'probe\probe.ini')
```

Change `Backend = Auto` to `Backend = Off`, save with **Ctrl+S**, and close Notepad. Then run this in PowerShell.

```powershell
& "$toolsPath\probe\ffxi-fsr-probe.exe" --frames 48
$LASTEXITCODE
```

The probe prints to PowerShell and runs without a graphics window. Expect `Running original rasterized scene`, `Readback checks passed for 48 frames`, and exit code `0`. If this step fails, save the error before installing the AMD runtime.

### 2. Install the AMD runtime and run Native AA

```powershell
.\scripts\Fetch-Dependencies.ps1 -Runtime -InstallRuntimeTo "$toolsPath\probe"
```

Wait for `Verified pinned dependencies`. The script checks the official AMD DLLs against the pinned checksums and puts them next to `ffxi-fsr-probe.exe`. This step uses the standalone probe folder. If the program later reports missing DLL dependencies, install Microsoft's [x64 Visual C++ Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist) and try again.

Open the same `probe.ini` in Notepad. Set `Backend = Auto` and `Fallback = Error`, save, and close. Run the probe and save its color, depth, and motion images.

```powershell
$capturePath = "captures\fsr-$(Get-Date -Format yyyyMMdd-HHmmss)"
& "$toolsPath\probe\ffxi-fsr-probe.exe" --frames 48 --capture $capturePath --guides
$LASTEXITCODE
```

Look for `Effective AMD provider`, `Native AA 960x540`, `Readback checks passed for 48 frames`, and exit code `0`. The provider line tells you which FSR version actually ran. The images are saved in the new folder under `captures` in your current PowerShell directory.

| Setting in `probe.ini` | What it does |
| --- | --- |
| `Backend = Auto` | Tries a compatible FSR 4 provider, then FSR 3.1. |
| `Backend = FSR31` or `Backend = FSR4` | Requests that specific version. Run each separately to check support on your PC. |
| `Backend = Off` | Runs the original standalone test scene. |
| `Fallback = Error` | Reports an FSR failure with exit code `1`. Useful while validating the test. |
| `Fallback = Original` | Runs the original test scene after an FSR failure, then returns exit code `3` if the fallback succeeds. |
| `Mode = NativeAA` | Tests anti-aliasing at the same input and output size. |
| `Sharpening = 0.0` | Keeps sharpening off. Values above zero through one enable it. |
| `DebugView = Off` or `DebugView = Fsr` | Controls the optional SDK visualization, where the selected provider supports it. |

### 3. Run the graphics sharing check (optional)

This checks whether the 64-bit probe and 32-bit client can share graphics resources on your PC. Keep the `probe` and `trace` folders beside each other.

```powershell
& "$toolsPath\probe\ffxi-fsr-probe.exe" --interop
$LASTEXITCODE
```

The test deliberately exercises a stalled helper and an early helper exit. These messages are expected if the test finishes with `GPU texture round trips passed` and exit code `0`.

## Try in-game Native AA

Use your working FFXI setup with dgVoodoo2 in Direct3D 11 mode and the full add-on build of ReShade. Close the game and launcher before replacing the add-on.

1. From the extracted ZIP folder, open PowerShell 7 and run the command below. If you built from source, use `.\out\stage\ffxi-fsr-runtime` as the install path.

   ```powershell
   .\scripts\Fetch-Dependencies.ps1 -Runtime -InstallRuntimeTo .\ffxi-fsr-runtime
   ```

   Wait for `Verified pinned dependencies`. This puts the AMD DLLs beside the worker. `runtime.ini` defaults to `Backend = Auto`, which tries FSR 4 first, then FSR 3.1.

2. Copy `ffxi-pass-trace.addon32` from the `trace` folder into the folder that already contains your ReShade add-on. Replace the older copy. Copy the entire `ffxi-fsr-runtime` folder next to the add-on. For the Forever Offline setup used in testing, both go in `O:\XIForeverOffline\Ashita\bootloader`.
3. Launch the game as usual. Load a quiet scene, close the ReShade overlay and game menus, then hold the **backtick** key (the key above **Tab** on a US keyboard) and tap **F4** once. Wait a few seconds, then gently pan the camera. You can turn the experiment off with the same shortcut.
4. Look for `Experimental FSR completed its first in-game Native AA frame` or `Experimental FSR disabled` in `ReShade.log`. Save that log along with any observations about the picture or frame rate.

Camera motion is the only motion source in this build. Characters and nameplates can leave trails. Start with static scenery.

## Install the FFXI diagnostic

This section uses File Explorer. You only need `ffxi-pass-trace.addon32` from the `trace` folder. The AMD runtime and probe executable stay with the standalone tools.

### 1. Find the ReShade folder FFXI actually uses

Start with a working **32-bit dgVoodoo2 installation set to Direct3D 11** and a **32-bit full add-on build of ReShade**. Launch FFXI and verify that ReShade opens in the game window. The diagnostic was built against ReShade 6.7.3 headers. If you are setting up the wrappers for the first time, follow their instructions and establish that the game launches normally before adding this file. Ashita, Windower, and retail PlayOnline can start the game from different folders. [dgVoodoo2](https://dege.freeweb.hu/dgVoodoo2/) · [ReShade](https://reshade.me/) · [Launcher folder examples from the reference project](https://github.com/OpMoonRise2/FFXI-DLSS5-Clarity/tree/v1.3.3#install)

Open the active `ReShade.log` in Notepad. Search for **Searching for add-ons** to find the exact folder ReShade scans for `.addon32` files. You can also check **Add-on search path** in ReShade's **Add-ons** tab. Use the installation that runs in the FFXI game window. If ReShade reports limited add-on functionality, check whether your build supports full add-ons before copying the file.

### 2. Copy the add-on and collect one frame

1. Close FFXI and its launcher so the files are free to copy.
2. In File Explorer, open `out\stage\trace` if you built the project, or `trace` if you extracted a build ZIP. Copy **`ffxi-pass-trace.addon32`**.
3. Paste it into the add-on folder identified above. If you already have a file with that name, keep a copy of the existing file before updating it. Leave the rest of the folder as it is.
4. Launch FFXI as usual and enter the game. Open ReShade's **Add-ons** tab and look for **FFXI Pass Trace**.
5. Close the ReShade overlay, click the game window to focus it, and briefly press **F8**. Open `ReShade.log` and search for `FFXI trace begin` and `FFXI trace end`. The lines between those markers are the capture. See [Testing](TESTING.md) for the useful scenes to capture and the settings to note.

### Capture the scene as images with F9

If RenderDoc cannot follow your launcher into FFXI, the updated ReShade diagnostic can save two color previews and a depth preview for the D24S8 scene target. Start the game normally, stand still, open the FFXI main menu, and press **F9** once with the game focused. The game may pause briefly as the add-on reads back the textures.

Press **Win+R**, type `%TEMP%`, and press **Enter**. Sort by **Date modified** and look for the newest matching pair of `ffxi-trace-…-scene.bmp` and `ffxi-trace-…-scaled.bmp`. The first is the scene input before the detected scaling draw. The second is the intermediate output before the next draw on that target. The matching `ffxi-trace-…-depth.bmp` shows depth from the same scene draw as the scene image. It applies a display contrast curve to raw device depth and does not assume camera clipping planes. The images preserve their respective aspect ratios and are resized for sharing. If a file is missing, look for `FFXI image capture incomplete` or `FFXI depth preview unavailable` in `ReShade.log`.

### Compare camera settings with F10

To help identify which shader values describe the camera, stand still and press **F10** once with the game window focused. Let the frame finish. Tilt the camera upward slightly without walking or zooming, then stop moving it and press **F10** again. The add-on captures one frame per key press. Either capture can briefly pause the game. Share the single `ReShade.log` containing both captures. Search for `FFXI constants end` and check that each capture reports a nonzero `readable_slots` count.

F10 records up to two separated scene draws per vertex shader, eight shaders per capture, and up to 128 rows from constant-buffer slot 0 and 32 rows each from slots 1–3. F10 also logs the disassembly of sampled D3D11 vertex shaders when bytecode is available. For projection-jitter investigation, a single stationary F10 capture is enough to look for `FFXI VS assembly begin` blocks in `ReShade.log` and check which constants contribute to clip position.

### Capture two views for camera reprojection with F12

Stand still with the game menu closed and press **F12** once. Turn the camera slightly while keeping the character in place and the zoom unchanged. Try to keep the same nearby and distant objects in view. After the camera settles, press **F12** again.

Open `%TEMP%` from **Win+R**. Each capture saves a `-scene.bmp` and a matching `-device-depth.bmp`. Upload both pairs and `ReShade.log` from the add-on folder. The raw depth BMP looks like false color because its RGB channels preserve the original 24-bit depth at each sampled pixel. Keep it as a BMP. Each capture logs the matching file prefix, scene/depth save status, viewport, and sampled camera constants.

### Capture consecutive frames with the backtick key and F2

Close the menu and start turning the camera while keeping your character in place. Hold the physical **backtick/tilde key** below Esc and tap **F2** once. Keep turning through the brief capture pauses. Upload the new `-camera-motion.bin` file, the two matching pairs of `-scene.bmp` and `-device-depth.bmp`, and `ReShade.log`. The files are in `%TEMP%` and the log is in the add-on folder. Look for `burst_frame=1`, `burst_frame=2`, and `FFXI GPU camera motion` in the log. Upload the log even if the vector file is missing.

The second frame's vector file starts with the signature `FXM1`, followed by four little-endian unsigned 32-bit values for native width, native height, sample-grid width, and sample-grid height. Each sample contains two little-endian floats for current-to-previous motion in native render pixels. The diagnostic runs once on a private D3D11 compute path. Readback can slow the captured frames, so their timing does not measure gameplay performance.

### Measure an applied projection offset with backtick and F3

Stand still with the menu closed and the camera settled. Hold the **backtick/tilde key** below Esc and tap **F3** once. The add-on saves an unmodified frame followed by a frame with a diagnostic offset of 0.75 native render pixel right and 0.75 up on eligible world draws. It uses a temporary copy of the original vertex constants for each modified draw and restores the original binding immediately. The readback can briefly pause the game.

Upload both matching pairs of `-scene.bmp` and `-device-depth.bmp` from `%TEMP%` and `ReShade.log`. The log contains two `FFXI jitter test` records with the numbers of mirrored updates, eligible draws and applied offsets. Upload the log even if the applied count is zero or a file is missing.

### 3. Uninstall

Close FFXI and its launcher. Remove **`ffxi-pass-trace.addon32`** from the add-on folder, or restore your previous copy if you updated one. Launch the game normally. To remove the standalone tools too, delete the dedicated extracted folder or the source build's `out\stage` folder once you've saved any captures or settings you want to keep.

## Troubleshooting

| What you see | What to check |
| --- | --- |
| `cmake`, `git`, or `pwsh` is unrecognized | Install the missing tool and open a fresh PowerShell window. |
| CMake cannot find Visual Studio 2022 | Open Visual Studio Installer and check the C++ workload, v143 x64/x86 tools, and Windows SDK. Use separate `out/x64` and `out/x86` folders as shown above. |
| The dependency script reports a checksum mismatch | Keep the error text. Move aside only the flagged dependency file and rerun the script to fetch a fresh copy. |
| The AMD loader reports Win32 error 126 | Verify both AMD DLLs are beside the probe and that the x64 Visual C++ Redistributable is installed. |
| FSR 4 is unavailable | Try `Backend = FSR31` and check the effective provider. If you have two GPUs, try rerunning with `--adapter 1` and check the adapter name the probe prints. |
| The probe exits with code `2` | In standalone rendering, this indicates a graphics wait or device failure. Save the last printed message, then run the baseline and sharing checks separately. |
| A capture would overwrite a file | Generate a new timestamped `$capturePath` and rerun. |
| ReShade does not list FFXI Pass Trace | Check the add-on search path in the active log, the full add-on build, and that ReShade is 32-bit. |
| F8 records nothing | Check that the game window is focused, the overlay is closed, and the active ReShade runtime is using D3D11. Check for a conflicting F8 binding. |
| The trace ends with omitted records | Repeat the capture in a simpler scene. Include the omission count if you share the log. |

The build and test commands above use the Release configuration. For development, the GitHub Actions workflow also builds Debug. See [Testing](TESTING.md) for the validation status and the full Windows GPU test procedure.
