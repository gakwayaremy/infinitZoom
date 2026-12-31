# What agents can do in infinitZoom

| Action | Tools | Who decides |
|---|---|---|
| Read boards, scripts, status and recordings, look at the window | `get_board`, `list_boards`, `get_status`, `get_recording`, `look` | Agent |
| Plan a lesson | `create_lesson` | Agent. It makes a new board and leaves the old one alone |
| Add, change, move and remove cards and sections | `add_section`, `add_cards`, `update_card`, `move_card`, `remove_cards`, `update_board`, `tidy_board` | Agent. Cmd Z takes each one back |
| Undo | `undo` | Agent, for its own last change only |
| Run the board | `open_board`, `go_to`, `present`, `play_video` | Agent. It can't switch boards while you present or record |
| Start a recording | `start_recording` | You, in the app. The question closes after a minute without an answer |
| Pause, resume, retake, stop | `control_recording` | Agent, once you've allowed the recording |
| Delete a board | `delete_board` | You, in the app. It goes to the Trash |
| Grant camera, microphone and screen access | None | You, in your system's settings |

## Asking from inside the app

The Ask window runs Claude Code on your computer for you, with your skills and connected tools. The tools above run without asking. Anything else that needs permission is put to you in the app through an `approve` tool that only this window's server lists. The same questions come up before a recording or a deleted board. One request can run for 15 minutes.

## How a lesson gets made

1. You ask your agent for a lesson on a topic. It calls `create_lesson`, and the board fills in while you watch.
2. The agent calls `look` to check the layout, then tells you the running time and what you still need to film.
3. You drop your clips on the planned cards. The agent can also fill them if you give it a file path, or by writing the card itself as HTML, code or Markdown.
4. You ask to record. The app shows who's asking and whether the camera and microphone will be on, and you click Start recording.
5. After you stop, the agent reads the chapters and transcript with `get_recording` and can write the video description.

## Limits

Agents have to run on the same computer as the app. A web agent would need a public server with accounts and keys, and the app has neither.
