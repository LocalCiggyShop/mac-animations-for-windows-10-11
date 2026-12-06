# Mac Animations for Windows 10/11

Smooth Animations is a native C++ utility that adds macOS-inspired Genie and window-switching effects to Windows. The included x64 build was tested on Windows 10. Windows 11 compatibility has yet to be verified.

## Run

Download the repository as a ZIP and extract it. Open the [Smooth-Animations](Smooth-Animations/) folder and double-click `Toggle-Genie.bat` to enable the effects. Double-click it again to turn them off. Keep the batch file beside `SmoothAnimations.exe`.

## Build

Open the x64 Native Tools Command Prompt for Visual Studio with the Windows SDK shader compiler (`fxc.exe`) on PATH. Run `build.bat` from the `Smooth-Animations` folder. To build into the ignored `build` directory, run `build.bat staged`.
