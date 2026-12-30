# Security

## Report a problem

Don't open a public issue. On GitHub, go to this repository's Security tab and choose "Report a vulnerability". Only the maintainers can read what you send.

Include the version, your system, the steps to reproduce it and what someone could do with it. Please give us time to release a fix before you publish details.

Only the latest version gets fixes.

## What's expected behavior

Code cards run real programs with your user's permissions, without a sandbox, when you press Run or G. Read code you didn't write before you run it. HTML cards and websites run their own scripts.

Things we do treat as vulnerabilities include:

- code running without the person asking for it
- an HTML card or website reaching your files or other boards
- an agent recording or deleting a board without the answer in the app, or running code
- another user on the same computer reaching the agent socket
