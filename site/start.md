---
title: Install
---
Get the file for your computer from the [latest release]({{ site.repo }}/releases/latest).

| Computer | File |
|---|---|
| Mac, macOS 15 or later (Apple silicon and Intel) | `…-mac.dmg` |
| Windows 10 2004 or later, x64 | `…-windows-x64-setup.exe`, or the `.zip` |
| Ubuntu 24.04 or newer | `…_amd64.deb`, or `_arm64.deb` |
| Fedora 39 or newer | `….x86_64.rpm`, or `.aarch64.rpm` |
| Other Linux | `….tar.gz` |

## Mac

Open the `.dmg` and drag infinitZoom into Applications. The app isn't signed with an Apple Developer ID, so the first time, try to open it once, then go to System Settings, Privacy & Security, and click **Open Anyway**.

## Linux

```
sudo apt install ./infinitzoom_*.deb
sudo dnf install ./infinitzoom-*.rpm
```

Use the line for your system. Recording needs an H.264 encoder: `gstreamer1.0-plugins-ugly` on Ubuntu, `gstreamer1-plugin-openh264` on Fedora. Going live also needs `gstreamer1.0-plugins-bad`, `gstreamer1.0-libav` and `glib-networking`.

The `.tar.gz` runs from wherever you unpack it, but you have to install GTK 3, WebKitGTK 4.1 and GStreamer yourself. It needs glibc 2.38. On a Wayland desktop the app runs through XWayland.

## Windows

Run the setup file. It isn't signed, so choose **More info**, then **Run anyway**.

Windows has had much less testing than the other two. The camera, sound and recording haven't been checked there, and going live isn't available.

## What differs off the Mac

Use Ctrl wherever these pages say Cmd, and Alt for Option. Background blur and captions rely on Apple's frameworks, so they're left out on Linux and Windows.

## Build it yourself

The [README]({{ site.repo }}#run-it) has the build steps for each system.
