# Chataigne
Artist-friendly Modular Machine for Art and Technology
Official website : https://benjamin.kuperberg.fr/chataigne

### Intro

Chataigne is made with one goal in mind : create a common tool for artists, technicians and developers who wish to use technology and synchronize softwares for shows, interactive installations or prototyping.
It aims to be as simple as possible for basic interactions, but can be easily extended to create complex interactions.

![What a beautiful screenshot !](https://benjamin.kuperberg.fr/chataigne/user/images/screenshot2.png)


### Okay, but what does it do exactly ?

While Chataigne won't do much by itself, its purpose is to be the central hub in a project involving multiple interfaces, softwares, devices and sensors.
You can see it as a Conductor, which will control all the softwares with the big picture in mind.
Chataigne as been designed to fit both linear shows and realtime/interactive project needs.

### Seems cool, tell me more !

You can check the tutorials to better understand what and how you can use Chataigne for your projects.

### Features
  - Supports communication and synchronization of the following protocols :
    - OSC
    - OSCQuery
    - MIDI
    - DMX (Enttec OpenDMX, Enttec DMXPro, Enttec DMX-MkII, Art-Net, sACN/E1.31)
    - DMX Fixtures (library / GDTF import / named channels)
    - Serial
    - Firmata (Arduino / StandardFirmata)
    - UDP
    - TCP
    - HTTP
    - MQTT
    - WebSockets
    - PJLink
    - Ableton Link
    - PosiStageNet
    
  - Supports communication and synchronization of the following hardware :
    - Buttplug devices (through Intiface Central)
    - KinectV2 (Windows only)
    - StreamDeck
    - Joystick
    - Gamepad
    - Mouse
    - Keyboard
    - Wiimote
    - Joycon
    - Sound card
    - Loupedeck
    - GPIO (Raspberry only)
    
  - Pre-configured modules for controlling softwares :
    - Resolume
    - Madmapper
    - Millumin
    - TouchDesigner
    - Unity
    - QLab
    - HeavyM
    - D::Light
    - Reaper
    - Ableton Live (through a M4L patch)
    - Powerpoint
    - Watchout
 
  - Community-powered modules :
    - Leap Motion
    - EOS-OSC
    - OBS
    - X-Touch
    - Novation Launchkey
    - D&B DS100
    - Blackmagic Atem-OSC
    - Flowtoys Vision and Creators
    - Lighttoys FT Props
    - VPT8
    - LightShark
    - Midas M32
    - MPC1005-6
   
 - State Machine : Create both simple and complex real-time interactions and automations.
 - Time Machine : Create sequence based value and colors animations, trigger events, play audio...
 - Module Router : Easily route multiple values at once from one software to another, independent of the protocol
 - Custom Variables : Store and manipulate values, use presets and interpolate group of values.
 - Dashboard : Create your own UI and controls, customize colors and labels and control it from a web interface
 - Detective : Analyse the evolution of a parameter in time to fully understand what's going on
 - Parrot : Easily record and playback datasets of any parameter animation across the whole software to simulate input and behaviours
 - Outliner : See in one place the whole hierarchy of your session
 

## Using the software

Compiled versions for Windows, Mac OSX and Linux are available at : https://benjamin.kuperberg.fr/chataigne/#download

If beta versions are available, they will show up on this page.

If you wish to test the latest features and commits, the bleeding-edge section is generated at each commit.

## Getting Started

You can start by checking the Amazing Chataigne Documentation, made with love ! https://benjamin.kuperberg.fr/chataigne/docs

Also you can watch tutorials from the website and follow the interactive guide from withing the application.

### Controlling devices through Intiface

Start the WebSocket server in Intiface Central, then add **Hardware > Buttplug**
in Chataigne. The default server is `127.0.0.1:12345`; you can also enter a
`ws://` or `wss://` URL. The module uses Buttplug protocol v3, discovers devices
on connection, and reconnects automatically when the server becomes available.
Copy the address displayed in Intiface: its port may differ from `12345`,
especially if another application already uses that port (for example, Leap Motion).
Connection problems appear through Chataigne's standard warnings and log messages.

You can also enable **Broadcast Server Info via mDNS** in Intiface's advanced
settings before starting its server. Click **Auto Detect** in the Buttplug module
and select the advertised server. Chataigne browses `_intiface_engine._tcp.` and
sets the server address, port, and WebSocket path automatically. Servers running
on this computer use the loopback address; servers on other computers must allow
connections from the local network in Intiface's settings.

Connected devices appear under **Values**, with their **Device Index** and
supported **Features**. Use that device index in the **Vibrate**, **Set Scalar**,
**Rotate**, **Linear**, or **Stop Device** commands. A **Feature Index** of `-1`
controls all matching features; otherwise use the zero-based index within that
command's feature array. Vibrate filters scalar features to vibration motors.
Actuator values range from 0 to 1, and linear movement duration is in milliseconds.
These actuator commands support mappings and sequence automation.

**Start Scanning**, **Stop Scanning**, **Refresh Devices**, and **Stop All Devices**
are available as module controls and commands. The module sends Stop All Devices
before disconnecting or being disabled; it does not restore actuator values when
reconnecting. Intiface provides hardware and Bluetooth support, so no additional
device drivers or Buttplug library are required by Chataigne.

## Building the software

Chataigne is built on top of the JUCE frameworks. You can find more infos about it there : https://www.juce.com
Chataigne is using a modified version of JUCE. So you first need to compile the Projucer from the modified version of JUCE instead of downloading JUCE :

  - Clone the develop-local branch from the JUCE git here : https://github.com/benkuper/JUCE 
  ```
  git clone --branch=develop-local https://github.com/benkuper/JUCE
  ```
  - In the *JUCE/extras/Projucer/Builds* folder, choose the folder depending on you system, open the solution with your IDE and compile it or make in linux. You can then open the new Projucer app that you just built.
  
  - Clone Chataigne with --recursive options to integrate organicUI and timeline modules
  ```
  git clone --recursive https://github.com/benkuper/Chataigne
  ```
  - Launch the Projucer and open Chataigne.jucer
  - Set your Global Paths (see picture below) 
  - Save the jucer
  - Open the solution for you platform in the Builds folder
  - Build the solution from your IDE and compile it or make in linux
  - Check the dependency section below if you have dependency problems when running Chataigne
  - Enjoy !

### macOS specific tips

**Prerequisites:** Xcode (available from the Mac App Store) is required to build on macOS.

The Xcode project expects JUCE to be at `~/JUCE`. Since JUCE is already bundled in this repository, the easiest setup is a symlink:
```bash
ln -s /path/to/Chataigne/JUCE ~/JUCE
```
Replace `/path/to/Chataigne` with the actual path where you cloned this repo.

Once the symlink is in place, open `Builds/MacOSX/Chataigne.xcodeproj` in Xcode and build, or use the command line:
```bash
# For Apple Silicon (arm64)
xcodebuild -project Builds/MacOSX/Chataigne.xcodeproj \
           -scheme "Chataigne - App" \
           -configuration DebugSilicon \
           -destination "platform=macOS" \
           build

# For Intel (x86_64)
xcodebuild -project Builds/MacOSX/Chataigne.xcodeproj \
           -scheme "Chataigne - App" \
           -configuration Debug \
           -destination "platform=macOS" \
           build
```

The built app will be at `Builds/MacOSX/build/<configuration>/Chataigne.app`.

Use `Release` / `ReleaseSilicon` instead of `Debug` / `DebugSilicon` for optimized builds.

**Post-build: bundle required dylibs**

After building, the pre-built mosquitto and OpenSSL dylibs (already present in `External/mosquitto/lib/osx/`) must be copied into the app bundle and re-signed, otherwise the app will crash at launch:
```bash
APP=Builds/MacOSX/build/DebugSilicon/Chataigne.app   # adjust config as needed
FRAMEWORKS="$APP/Contents/Frameworks"

mkdir -p "$FRAMEWORKS"
cp External/mosquitto/lib/osx/lib{mosquitto,mosquittopp,ssl,crypto}.dylib "$FRAMEWORKS/"
codesign --force --deep --sign - "$APP"
```

### Linux specific tips
You'll need to build this lib to run the app:
https://github.com/HBPVIS/servus

You'll need at least these libs to compile the app:
```bash
apt-get install build-essential libbluetooth-dev libcurl4-gnutls-dev  libfreetype-dev libfreetype6 libfreetype6-dev libwebkit2gtk-4.0-dev libhidapi-dev
```

Compile it with the JUCE modules specified:
```bash
Chataigne/Builds/LinuxMakefile$ CXXFLAGS="-I../../../JUCE/modules -I" make -j8
```

To start the built binary:
```bash
LD_LIBRARY_PATH=/path/to/Servus/build/lib/:$LD_LIBRARY_PATH ./build/Chataigne
```

Alternatively put `export LD_LIBRARY_PATH=/path/to/Servus/build/lib/:$LD_LIBRARY_PATH` into your .bashrc, and open a new terminal to make it work.



### Setting JUCE Global Paths
  
 ![Don't forget to set the paths  !](https://benjamin.kuperberg.fr/chataigne/user/images/juce_paths.png?) 
  
## Dependencies

### Windows running instructions ###

**VS Code debugging (local Windows workspace)**: Open the Chataigne folder and
press **F5** with **Chataigne Debug** selected. The C/C++ extension launches the
Windows debugger after building Debug x64 and staging libmpv. **Ctrl+Shift+B**
builds Debug, and **Tasks: Run Task > Run Debug** builds and opens the Debug app
without attaching a debugger. From the integrated terminal, use `./run_debug.cmd`.
The shared build helper is `Tools/vscode/debug.ps1`; it finds MSBuild through
Visual Studio Installer and uses the existing shared JUCE checkout. The local
`.vscode` launch and task configurations are intentionally ignored by Git.

**DLL dependencies** :
  - For **Release**, you can just copy the dll files from there : https://benjamin.kuperberg.fr/chataigne/user/data/Chataigne-win-x64-release-dependencies.zip and paste them in the same folder as the generated executable (in the Binaries folder)
  
  - For **Debug**, you can get a dependency pack there https://benjamin.kuperberg.fr/chataigne/user/data/Chataigne-win-x64-debug-dependencies.zip and do the same in the Binaries/Debug folder
 
### Linux running instructions ###
  - Before running Chataigne, you just need to do a chmod a+x on the .AppImage file, or right-click on it and allow execution, then you're ready to play !  
  - If you're running Arch Linux, you can now just do `yay -S chataigne-stable-bin` or `paru -S chataigne-stable-bin` (Thanks Stephan !)
  - On Raspberry Pi, you may need to install some more dependencies: `sudo apt install libbluetooth-dev libx11-dev libgpiod-dev`
  - To use a Stream Deck, give your user access to its HID device with a udev rule, then replug the deck: `echo 'KERNEL=="hidraw*", ATTRS{idVendor}=="0fd9", MODE="0660", GROUP="plugdev", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/50-elgato-streamdeck.rules && sudo udevadm control --reload-rules && sudo udevadm trigger`. Without it the deck is connected but never shows up in the module, because `/dev/hidraw*` is root-only by default.
## Troubleshooting

If you have any issue regarding the software, you can post an issue on github (preferred for code-related problems and features),
there is also the official forum here : https://benjamin.kuperberg.fr/chataigne/forum more suited for questions, wishes and user-level issues.

Chataigne is now on Discord, join and meet the community !

[![Chataigne on discord](https://discordapp.com/api/guilds/697400442027769998/widget.png?style=banner2)](https://discord.gg/wYNB3rK)

## The Badge Zone

Windows 7 x64 / Windows 10 x64 / MacOS / Linux x64 / Raspberry Pi :
[![Build Status](https://github.com/benkuper/Chataigne/actions/workflows/build.yml/badge.svg)](https://github.com/benkuper/Chataigne/actions/workflows/build.yml)

[![forthebadge](https://forthebadge.com/images/badges/built-with-love.svg)](https://forthebadge.com)
[![forthebadge](https://forthebadge.com/images/badges/makes-people-smile.svg)](https://forthebadge.com)
[![https://good-labs.github.io/greater-good-affirmation/assets/images/badge.svg](https://good-labs.github.io/greater-good-affirmation/assets/images/badge.svg)](https://good-labs.github.io/greater-good-affirmation)

## Libraries uses, references and other kudos

This list contains all the references to projects and libraries that Chataigne uses, either as an external libraries, or merged with and modified for Chataigne's source code.

- JUCE : https://www.juce.com
- Buttplug protocol and module logo : https://buttplug.io
- Serial Library : https://github.com/wjwwood/serial
- MIDI Timecode, from MStarPlayer : https://github.com/ServiusHack/MStarPlayer
- Wiimote library Wiiuse : https://github.com/wiiuse/wiiuse
- JoyShockLibrary : https://github.com/JibbSmart/JoyShockLibrary
- Zeroconf library Servus : https://github.com/HBPVIS/Servus
- Joystick Library SDL : https://www.libsdl.org/
- HIDAPI : https://github.com/signal11/hidapi
- Microsoft Kinect SDK 2.0 : https://developer.microsoft.com/en-us/windows/kinect
- Pitch Detection (YIN/MPM) : https://github.com/adamski/pitch_detector
- Ableton Link : https://github.com/Ableton/link

Thanks to Manuel Mitasch, Norbert Rostaing, David-Alexandre Chanel, Tom Magnier, Emerick Herve and many more for their contributions and very helpful presence in the community !

## Perhaps the most important

I do this on my own free time, feel free to buy me a beer :)

[![Donate](https://img.shields.io/badge/Donate-PayPal-green.svg)](https://www.paypal.com/cgi-bin/webscr?cmd=_donations&business=KLQ6QBDF3ZL2W&lc=FR&item_name=Chataigne&item_number=chataigne%2dgithub&currency_code=EUR&bn=PP%2dDonationsBF%3adonate%2epng%3aNonHosted)

[![Donate](https://benjamin.kuperberg.fr/chataigne/user/images/paypal_qr.png)](https://www.paypal.com/donate/?hosted_button_id=VCCTD7P9EG27Q)

Donate with Metamask ! Public key : 0x236F32251cD85745006353f9C61b49519412D5d5

Are you using Chataigne on a regular basis ? Then why not support me accordingly, so I can have a more stable way to work on it !

Choose your angel weapon :

[![Click click click !](https://benjamin.kuperberg.fr/chataigne/user/images/github_sponsors.png)](https://github.com/sponsors/benkuper)

<a href="https://www.patreon.com/bePatron?u=23293310"><img src="https://c5.patreon.com/external/logo/become_a_patron_button@2x.png" width="140"></a>

## Star History

[![Star History Chart](https://star-history.dera.page/svg?repos=benkuper/Chataigne&type=Date)](https://star-history.dera.page/#benkuper/Chataigne&Date)
