---
title: Work with Claude and agents
---
## Ask inside the app

With [Claude Code](https://claude.com/claude-code) installed and signed in, press A or click **Ask**. Say what you want, "make this interactive" for example, and watch it happen on the card. Reply in the same window and it remembers the conversation.

It uses your own Claude Code and its plan, with your skills and connected tools. It works on your boards without asking. Before anything Claude Code would ask about in a terminal, such as running a command or changing a file, a question appears in the app. The window is hidden while you present.

## Drive it from a terminal or another app

Open the Ask window, click the terminal icon at its top, copy the setup and paste it into your agent. For Claude Code it's one command:

```
claude mcp add --scope user infinitzoom -- "/path/to/infinitZoom" mcp
```

Then ask for what you want: "Plan a six minute lesson on lighting a talking head", "Write a script for every card", "What do I still need to film?"

The agent works on the board you have open and you see each change. Cmd Z takes a change back. Recording and deleting a board always wait for your answer in the app, and agents have no tool to run code or type in a terminal. You can turn agent access off in the same panel.

The same tools work as commands:

```
infinitZoom get_board
infinitZoom go_to '{"step":"next"}'
infinitZoom tools
```

On a Mac the program is at `infinitZoom.app/Contents/MacOS/infinitZoom`. The Linux packages install it as `infinitzoom`.
