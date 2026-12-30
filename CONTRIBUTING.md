# Contributing to infinitZoom

Bug reports, fixes and small features are welcome. For anything large, open an issue first so we can agree on the shape before you write it.

## Set up

You need [Blood 0.0.27](https://github.com/anomalyco/blood/releases/tag/v0.0.27), the version named in `package.blood`. The [README](README.md#run-it) has the build steps for each system, and its [code section](README.md#the-code) says which file does what.

Run the tests before you send anything:

```
blood test
```

## Rules for changes

- Keep one topic per pull request.
- Rules and decisions go in `src/`, where they can be tested. `native/` is for what only the operating system can do. A change to a rule needs a test.
- A change in one of `native/`, `native/linux` or `native/windows` often needs its counterpart in the others. If you couldn't do or try one of them, say so in the pull request.
- The C and Objective-C build with `-Wall -Wextra`. Don't add warnings.
- Say which systems you tried the change on. Windows has never run on a real PC, so reports from one are especially useful.
- If you change what people see or press, update the README. If you change what agents can do, update [docs/agent-led/PLAN.md](docs/agent-led/PLAN.md).
- Recording and deleting a board must keep waiting for the person's answer in the app, and no agent tool may run code.
- Don't raise the version number. A maintainer does that at release time.

## What must stay out

Never commit passwords, tokens, signing certificates or notarization profiles. Check screenshots, sample boards and logs for names, addresses and file paths before you attach or commit them.

Only add code, fonts, icons or pictures that you have the right to share under a license compatible with MIT. Put the license text in `assets/licenses`.

## Reporting bugs

Include your system and its version, the app version, what you did, what you expected and what happened. Security problems go through [SECURITY.md](SECURITY.md), not the public issue list.

## License

By sending a contribution you agree to release it under the [MIT License](LICENSE).

Everyone taking part follows the [code of conduct](CODE_OF_CONDUCT.md).
