---
title: Files and troubleshooting
---
## Where your work lives

Boards save by themselves. Files you add are copied into the board, so moving or deleting the original doesn't break it.

| System | Boards |
|---|---|
| Mac | `~/Library/Application Support/infinitZoom/boards` |
| Linux | `~/.local/share/infinitZoom/boards` |
| Windows | `%APPDATA%\infinitZoom\boards` |

Set `INFINITZOOM_HOME` to use another folder.

## Recording doesn't start on Linux

Install the encoder plugins: `gstreamer1.0-plugins-ugly` on Ubuntu, `gstreamer1-plugin-openh264` on Fedora. For going live add `gstreamer1.0-plugins-bad`, `gstreamer1.0-libav` and `glib-networking`.

## The stream is refused

Check that you pasted the whole key and picked the right site, then click **Change key** and paste it again. If the site shows its own server URL, choose **Other** and paste both.

## "Include other apps" asks for permission

macOS and Wayland desktops ask the first time. On a Mac it's in System Settings, Privacy & Security, Screen & System Audio Recording.

## Something else

[Open an issue]({{ site.repo }}/issues) and say which system you're on. Report security problems as described in [SECURITY.md]({{ site.repo }}/blob/main/SECURITY.md).
