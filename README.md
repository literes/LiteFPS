# LiteFPS

A small FPS counter for Windows games. I wanted something that just shows the number
and doesn't eat RAM or hook into the game, so I made this.

It doesn't inject anything into the game process. It reads the frame (present) events
Windows already produces through ETW, the same way PresentMon does. So it shouldn't
bother anti-cheat.

The exe is around 70 KB, uses roughly 0.5 MB of RAM and basically no CPU while you play.
No installer, no runtimes, just one file.

## Download

Get `LiteFPS.exe` from [Releases](../../releases) and run it. Windows 10/11, 64-bit.

It will ask for admin rights. That's needed to read ETW events, there's no way around it.
The exe isn't signed, so SmartScreen will probably complain the first time.
Click "More info" and then "Run anyway".

## Using it

The settings window opens when you start it. Closing it doesn't quit the app,
it stays in the tray. Right click the tray icon to show/hide the overlay or exit.

You can change the color (or let it color by FPS), outline/shadow, pixel size,
spacing, transparency and which corner it sits in. Settings are saved in
`%APPDATA%\LiteFPS\settings.ini`. To remove it, delete the exe and that folder.

## How it works

It starts a real-time ETW session and listens to:

- `Microsoft-Windows-DXGI` and `Microsoft-Windows-D3D9` present events (DX9 to DX12)
- `Microsoft-Windows-DxgKrnl` as a fallback, which also catches Vulkan/OpenGL and
  games that were already running before LiteFPS

It only counts frames from whatever window is in the foreground, using the event
timestamps, and draws the number in a transparent click-through window.

## Known limitations

- Needs admin.
- True exclusive fullscreen can't be drawn over without injecting into the game.
  Borderless works fine, and most games today run in Windows' "optimized fullscreen"
  anyway, which also works.

## Building

You need Visual Studio 2022 or newer with "Desktop development with C++".
Open `LiteFPS.sln`, pick Release / x64 and build. The release build doesn't use the
C runtime, that's why the exe is so small.

## License

MIT, see [LICENSE](LICENSE).
