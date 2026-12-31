---
title: HTML, code and terminals
---
## HTML cards

An HTML card is drawn edge to edge from raw HTML: CSS, SVG, canvas, scripts and animation all work. Press E to start from the example, paste HTML from anywhere, or drop an `.html` file. The styles, pictures and scripts it points to in its own folder are copied with it.

Double-click the card to edit. The source opens in its own window, the card follows as you type, and Escape closes it. The window stays out of the app's recordings.

A card is 1280 by 720 points until you resize it. Playfair Display and Figtree are ready to use if you leave out `<html>`, `<head>` and `<body>`. CSS animations play again every time you arrive. If your script should start over too, listen for the `arrive` event on `window`.

## Code cards

![A Python code card with its output underneath](media/code.png)

Press I, or paste or drop some code. It gets colors and line numbers, and the text is as large as the card allows. The bar above the card changes the language and background.

Click **Run**, or press G, and the output appears under the code while the program is still running. Results are hidden when you start presenting, so the audience sees them when you run the code.

JavaScript, SQL and shell work on any Mac. Elsewhere they need Node, SQLite and, on Windows, Bash. Python, Blood, TypeScript, Swift, C, C++, Go, Rust, Ruby, Java, Kotlin, C# and PHP use the tools you've installed.

**Code you run is not sandboxed.** It can do anything you could do in a terminal, so read code you didn't write before you run it. Each run starts in an empty temporary folder, stops after 30 seconds and can't ask for typed input.

## Markdown pages

Press M for a page with headings, lists, quotes, links and fenced code. Tables work too, and a dropped CSV file becomes one.

## Terminals

Click **Terminal** to put your own shell on the board. Fly to the card and click it to type. It keeps running while you move around, and ends when you delete the card, switch boards or quit.

The keyboard belongs to the shell, Escape included, so press Shift Escape to leave. Copy and paste are Cmd C and Cmd V on a Mac, Ctrl Shift C and Ctrl Shift V on Linux. Nothing from a terminal is saved with the board, but whatever is on screen appears in your recordings.
