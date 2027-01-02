# infinitZoom

Make videos and live streams from one big board. Put your images, videos, PDFs, websites, HTML designs, code, terminals and notes on a canvas, then click anything to fly to it while you record or stream. The camera moves, the title cards and the broadcast happen in the same app.

It's for people who make content on a screen: tutorials, explainers, product demos, reviews, talks, courses and live shows.

![infinitZoom in use: writing a note, running code on a card, opening the record and go live panels, then presenting](site/media/demo.png)

[Website and documentation](https://gakwayaremy.github.io/infinitZoom/) · [Download](https://github.com/gakwayaremy/infinitZoom/releases/latest)

| | |
|---|---|
| ![A board with a drawing, notes, a code card and a table](site/media/board.png) Lay the whole video out on one board | ![A code card with its output underneath](site/media/code.png) Run code where it sits |
| ![Recording, with the outline only the presenter sees](site/media/presenting.png) An outline only you see | ![The Go live panel](site/media/live.png) Go live from the same board |

It's written in [Blood](https://github.com/anomalyco/blood) and runs on macOS 15 or later and on Linux. It also builds for Windows, which has had much less testing; see [Windows](#windows).

## Run it

### Mac

```
scripts/make-app.sh
open dist/infinitZoom.app
```

The script builds `dist/infinitZoom.app` for both Apple silicon and Intel Macs, and a `.dmg` next to it that you can send to someone. Drag the app into Applications if you want to keep it there. Read [Share the Mac app](#share-the-mac-app) before you send it.

### Linux

```
scripts/make-linux.sh
```

You need Docker, and the script works from a Mac too. It puts a `.deb`, an `.rpm` and a `.tar.gz` in `dist/linux`, built for the processor you're on. Add `x86_64` or `arm64` to choose one.

```
sudo apt install ./dist/linux/infinitzoom_0.0.28_amd64.deb
sudo dnf install ./dist/linux/infinitzoom-0.0.28-1.x86_64.rpm
```

It needs glibc 2.38, so Ubuntu 24.04, Fedora 39 or anything newer. The archive runs from wherever you unpack it, but you have to install GTK 3, WebKitGTK 4.1 and GStreamer yourself. Recording needs an H.264 encoder: `gstreamer1.0-plugins-ugly` on Ubuntu, `gstreamer1-plugin-openh264` on Fedora. On a Wayland desktop the app runs through XWayland.

### Windows

On a Windows 10 (2004 or later) or Windows 11 PC, install Blood 0.0.27 and Visual Studio's C++ build tools with the Windows SDK and the Clang component. Then run:

```
powershell -ExecutionPolicy Bypass -File packaging/windows/build.ps1
```

This writes a zip to `dist`. If Inno Setup's `ISCC.exe` is on your PATH you get an installer as well. Add `-Arch arm64` for an ARM PC.

Windows is the least tested version. It has been built and started on a Windows 10 PC, but the camera, sound and recording have never been tried there. On a graphics card too old to draw the board, the app restarts itself and draws in software, which is slower.

### What's different off the Mac

Use Ctrl wherever this page says Cmd, and Alt for Option.

Going live works on a Mac and on Linux, not yet on Windows. Background blur and captions rely on Apple's own frameworks. They're left out on Linux and Windows, along with their controls and the B key.

When you include other apps in a recording on Linux, the small recording controls show up in the video, and so do the script and the outline if they're open. The sound of every app is recorded there too, because it can't be limited to the board. Titles in Chinese, Japanese or Korean may show as boxes in the list on the left, though they're fine on the cards.

## Use it

Drop files onto the board, or paste a link, picture or text. Double-click empty space to write a note. The first line of a note is its heading, and lines starting with `- ` become bullets.

Click a card to fly to it. A video starts playing when you land and pauses when you leave. A website goes live when you land, so you can scroll it and click links.

The list on the left is your running order. Click a row to fly there, and use the arrows on the selected row to move it. Present hides every control, goes full screen and steps through that list.

While you present, a small outline floats over the board. It marks the card on screen and shows how much time is left. Click a card to jump to it, drag the outline by its top to move it, and press O to hide it or bring it back. Its buttons turn on your camera, open your script, record and end the presentation. R records too, and stopping a recording leaves you presenting. Right-clicking an empty part of the board gives you the same controls.

The bar along the bottom shows which card you're on, how long the video runs, what you still have to add, and whether your work is saved. Zoom is on its right side. The title bar has the name of the board.

## Design it with HTML, code and Markdown

An HTML card is drawn edge to edge from raw HTML, so anything you can build for a browser can be a card: CSS, SVG, canvas, scripts, animation. There are three ways to add one:

- press E and start from the example
- paste HTML from anywhere
- drop an `.html` file; the styles, pictures and scripts it points to in its own folder are copied along with it

Double-click the card to edit it. The source opens in its own window, the card follows as you type, and Escape closes the window. That window stays out of the app's own recordings.

A card has 1280 by 720 points until you resize it. Playfair Display and Figtree are ready to use if you leave out `<html>`, `<head>` and `<body>`; a full document is shown exactly as you wrote it. CSS animations play again every time you arrive at the card. If your own script should start over too, listen for the `arrive` event on `window`.

Press I for a code card, or paste or drop some code. It gets colors and line numbers, and the text is made as large as the card allows. The bar above the card changes the language and the background.

### Run the code

Click Run on a code card, or press G, and what the program prints appears under the code while it's still running. In the source window it's Cmd Return. Results are hidden when you start presenting, so the audience sees them only when you run the code. Changing the code clears the old result.

JavaScript, SQL and shell work on any Mac. Elsewhere they need Node, SQLite and, on Windows, Bash. Blood, Python, TypeScript, Swift, C, C++, Go, Rust, Ruby, Java, Kotlin, C# and PHP use the tools you've installed, found the same way your terminal finds them. If one is missing, the card says so. Pick a language while the example is still in the card and the example changes to that language.

Each run starts in an empty temporary folder and stops after 30 seconds, or when it prints too much. Programs can't ask for typed input. They aren't sandboxed: they can do anything you could do in a terminal, so read code you didn't write before you run it. AI agents can write code cards but have no tool to run them.

Press M for a Markdown page with headings, lists, quotes, links and fenced code. Tables work too, and a dropped CSV file turns into one. The HTML button in the toolbar has all of these.

## Use a terminal

Click Terminal in the toolbar to put a shell on the board. It's your own shell, started in your home folder, so your usual programs and settings are there. Fly to the card and click it to type. Each card is a separate session.

The shell keeps running while you move around the board. It ends when you delete the card, switch boards or quit. After `exit`, press Return for a new one.

The keyboard belongs to the shell, Escape included. Press Shift Escape to leave. While you present, Page Up and Page Down still step between cards. Copy with Cmd C and paste with Cmd V on a Mac; on Linux use Ctrl Shift C and Ctrl Shift V.

Nothing from a terminal is saved with the board, so a card you've flown away from shows only its name. Commands can do anything you could do in any other terminal, and whatever is on screen appears in your recordings. AI agents have no tool to type in it.

## Plan it

Write what the video is about under the board's name. The list on the left groups cards by section, and the bar at the bottom adds up the running time from your scripts.

A dashed circle in the list is a planned card: a placeholder for something you still have to supply. Drop the file on the card and it takes the card's place, title and script.

To show a note's bullets one at a time, select the note and click the bullet button. While you present, Right shows the next bullet before it moves to the next card.

## Ask without leaving the app

If you have [Claude Code](https://claude.com/claude-code) installed and signed in, press A, or click Ask in the bottom left corner or above a card. A window opens beside the board. Say what you want, "make this interactive" for example, and watch it happen on the card. Reply in the same window and it remembers what you were talking about. Stop ends a request that's running.

It uses your own Claude Code and its plan, with your skills and connected tools. It works on your boards without asking. Before anything that Claude Code would ask about in a terminal, such as running a command or changing a file, a question appears in the app: allow it once, allow it for this chat, or refuse. The window is hidden while you present.

## Work with an AI agent in a terminal

To drive the app from a terminal or another app that speaks MCP, open the window, click the terminal icon at its top, copy the setup and paste it there. For Claude Code it's one command:

```
claude mcp add --scope user infinitzoom -- "/path/to/infinitZoom.app/Contents/MacOS/infinitZoom" mcp
```

Then ask for what you want: "Plan a six minute video on lighting a talking head", "Write a script for every card", "What do I still need to film?", "Design an animated opening card in HTML", "Go to the next card". In Claude Code there's also a ready-made prompt, `/mcp__infinitzoom__plan_video`.

The agent works on the board you have open and you see each change as it happens. Cmd Z takes a change back. An agent can undo its own last change and never yours. Recording and deleting a board always wait for your answer in the app. You can turn agent access off in the same panel.

The same tools work from a terminal:

```
infinitZoom get_board
infinitZoom go_to '{"step":"next"}'
infinitZoom help add_cards
infinitZoom tools
```

On a Mac the program is inside the app, at `infinitZoom.app/Contents/MacOS/infinitZoom`. The Linux packages install it as `infinitzoom`, and on Windows it's in the app's folder. It opens the app if it's closed. `look` saves its picture next to your boards and prints where.

Agents reach the app through a private socket on your computer that only your user account can open, so agents that run on a website can't. Every call is written to `agent-log.jsonl`, next to your boards. [docs/agent-led/PLAN.md](docs/agent-led/PLAN.md) lists what an agent may do alone and what needs you.

## Record it

Press R or click Record. Choose whether to include your camera, your microphone, your mouse pointer and other apps, then start. After a three-second count the board goes full screen and records itself, with the sound of the videos you play. Small controls float on top and stay out of the video. Recordings are MP4 files in `Movies/infinitZoom`, or `Videos/infinitZoom` on Linux and Windows.

Pause with K. If you fluff a line, press J: it throws away everything since the current card came on screen, counts to three and records the card again. When a recording has more than one take, saving it takes a little longer because the takes are joined.

A recording that shows at least two cards for ten seconds or more gets a `chapters.txt` file you can paste into a YouTube description. If you recorded your voice, on a Mac you also get an `.srt` caption file. Captions are made on your Mac and your voice isn't sent anywhere.

"Include other apps" records the whole screen instead, and your camera floats above whatever you're showing. macOS asks for permission the first time, and so do Wayland desktops. You can also skip the recorder and capture the infinitZoom window from OBS, ScreenFlow or a call: the camera, laser and drawings are part of the window.

The camera has five layouts: a circle or a square you can drag, a side panel (the board moves over to make room), full screen for when you're the main focus, and full screen with card. Click it or press C to go through them, or press 1 to 5 to pick one. Pressing 4 or 5 again, or Escape, puts it back the way it was.

Full screen with card fills the screen with your camera and shows the current card on top of it. Drag the camera to put the card wherever it doesn't cover you, and drag a corner of the card, or press [ and ], to change its size. Arrows, the outline and the list move through your cards in that same spot, each in its own shape. The place and size are remembered. In this layout, clicking the camera does nothing, so press C to move on.

If the card is only there to remind you, right-click the camera and turn on "Card only you see". You keep the card, now with a blue edge, and the recording or stream gets just your camera. Your voice and the sound of a playing video are still recorded. Anything you draw or point at while it's on stays out of the video too. The same switch is in the "Adjust look..." panel, and the choice is remembered. Another recorder or a call that shares your screen will still show the card.

Right-click the camera for its menu. It has the layouts, eight looks, background blur and mirroring. "Adjust look..." opens sliders for light, color, skin smoothing, background blur, framing, size and outline. The menu and the sliders stay out of the app's own recordings, and your settings are kept for next time.

The script panel is a note for each card. The script panel and the presenter outline stay out of the app's own recordings, but another recorder or a call that shares your whole screen will show them.

To play part of a video, pause at the right moment and use the two arrow buttons in the player to set where the clip starts and ends.

The camera and microphone are your system's default ones. To use others, press R and click the device name under Camera or Microphone. The choice is remembered, and if that device is unplugged the app goes back to the default.

## Open and close it

Turn on Opener or Closing where you start a recording. Each one adds a card to the board: a title card made from the board's name and the line under it, and a "Thanks for watching" card. Double-click a card to change what it says and how it looks.

A recording then starts on the opener, holds it for four seconds and flies to your first card. A card with its own planned time holds that long, and a video plays to its end. When you press Stop, the app flies to the closing, holds it and ends. Press Stop again to end at once. Arrow keys skip both cards while they're switched on.

## Go live

On a Mac or Linux, press R and click Go live. Pick YouTube, Twitch, Facebook, Kick or Other, paste the stream key from that site, and click Go live. LinkedIn, X, TikTok and other sites that show a server URL and a key go under Other. The key is saved on your computer, in `live.json` next to your boards, so you paste it once. Anyone who has it can stream to your channel.

Viewers see what a recording would show, at up to 1080p and 30 frames a second, with your camera, voice and the sound of your videos. Plan on about 8 Mbps of upload. A copy is saved with your recordings. A live stream can't be paused or retaken. If the connection drops, the app says so and keeps what was recorded up to then.

Some sites also want you to press a start button on their own page before viewers see anything.

On Linux this needs `gstreamer1.0-plugins-bad`, `gstreamer1.0-libav` and `glib-networking`, which the `.deb` and `.rpm` suggest.

## Shortcuts

| Key | What it does |
|---|---|
| N, F, W, S | New note, media file, website, section |
| E, I, M | New HTML design, code, Markdown page |
| G | Run the code on a card, or stop it |
| A | Ask Claude Code |
| Left, Right, Page Up, Page Down | Previous or next item |
| Space, Return | Play or pause a video, edit a note, HTML, code or Markdown |
| Escape | Finish editing, or go back to the whole board |
| 0 | Show the whole board |
| + and - | Zoom |
| P | Start or stop presenting |
| O | Show or hide the list, or the presenter outline while you present |
| R | Open the recorder, or stop recording |
| K, J | Pause or resume, retake the current card |
| L, D, H | Laser pointer, draw, spotlight |
| X | Clear drawings |
| Z | Zoom in on the pointer, and back out |
| C, Shift C | Change the camera layout, camera on or off |
| 1, 2, 3, 4, 5 | Camera as a circle, square, side panel, full screen, full screen with card |
| [ and ] | Smaller or bigger camera, or card |
| V, Shift V | Next camera look, open the look sliders |
| B | Blur what's behind you |
| T | Show or hide your script |
| Option Up, Option Down | Move the item earlier or later |
| Cmd V, Cmd D, Cmd Z, Shift Cmd Z | Paste, duplicate, undo, redo |
| Delete | Remove the selected item |

Two fingers pan, a pinch zooms, and so does Cmd with scroll or a mouse wheel. If you've clicked inside a website, the keyboard belongs to the page: use Cmd Left and Cmd Right to step, or Escape to leave. While you present, the plain arrow keys still step from inside an HTML card.

## Where your work lives

Boards save by themselves to `~/Library/Application Support/infinitZoom/boards` on a Mac, `~/.local/share/infinitZoom/boards` on Linux and `%APPDATA%\infinitZoom\boards` on Windows. Files you add are copied there, so moving or deleting the original doesn't break a board. Set `INFINITZOOM_HOME` to use another folder.

## Share the Mac app

macOS blocks apps from developers it doesn't know. Without an Apple Developer ID, whoever gets the `.dmg` has to try to open the app once, then go to System Settings, Privacy & Security, and click Open Anyway.

If you have a Developer ID certificate, sign and notarize it and that step goes away:

```
xcrun notarytool store-credentials infinitzoom
SIGN_IDENTITY="Developer ID Application: ..." NOTARY_PROFILE=infinitzoom scripts/make-app.sh
```

The version number for every package comes from `VERSION` in `src/wire.blood`.

## The code

- `src/camera.blood`, `board.blood`, `link.blood` and `library.blood` hold the rules, with tests in `core_tests.blood`
- `src/face.blood` holds the camera's layouts, looks and controls, with tests in `face_tests.blood`
- `src/content.blood` recognizes pasted HTML, code and Markdown and turns them into pages, with tests in `content_tests.blood`
- `src/runner.blood` knows how to run each language, with tests in `runner_tests.blood`; `native/run.m` starts and stops the programs
- `src/app.blood` holds the state and decides what each action does
- `src/canvas_view.blood` and `chrome_view.blood` draw it
- `native/stage.m` does what only macOS can: web pages, video frames, image decoding, the note editor
- `native/studio.m` holds the camera, recorder, laser, pen, spotlight and script panel
- `src/guide.blood` decides what the presenter outline shows, and `native/guide.m` draws it on a Mac
- `native/grade.m` crops and colors each camera frame, `native/controls.m` shows the menus, the sliders and the source editor
- `native/shared/term.c` runs the shell behind a terminal card, and `assets/terminal` draws it with [xterm.js](https://xtermjs.org)
- `native/join.m` joins takes, `native/captions.m` listens to your voice, `native/bridge.m` is the socket agents use
- `native/linux` and `native/windows` do the same jobs as the Mac files above, and `native/shared` has the C code both of them use
- `src/host.blood` decides what each system can do and what it calls things, with tests in `host_tests.blood`
- `src/icons.blood` and `assets/fonts/Icons.ttf` are the toolbar icons for Linux and Windows, made by `scripts/make-icons.py` from [Phosphor](https://phosphoricons.com)
- `packaging` holds the build files for each system, and `assets/licenses` the licences that ship with the app
- `src/look.blood` has every color of the interface; the native panels repeat them
- `src/outline.blood` and `src/timeline.blood` hold the rules for plans, layout, chapters and captions
- `src/ask.blood` builds what the Ask window sends to Claude Code and reads what comes back, with tests in `ask_tests.blood`
- `src/live.blood` knows the streaming sites and makes the opener and closing cards, with tests in `live_tests.blood`; `native/live.m` streams on a Mac through `native/shared/rtmp.c`, and `native/linux/record.c` streams on Linux
- `site/` is the website and documentation, published to GitHub Pages by `.github/workflows/pages.yml`
- `src/tools.blood` lists the agent tools, `src/wire.blood` is the MCP server and command line, `src/agent.blood` carries out the calls

Run the tests with `blood test`.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security problems as described in [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE). The bundled fonts, icons and libraries keep their own licenses, in `assets/licenses`, `assets/fonts` and `native/windows/vendor`.
