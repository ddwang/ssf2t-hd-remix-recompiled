# Mac version spec

December 10, 2026

## Goal

A Mac player downloads one app, installs their own game package, and plays the full base game, including online against PC players. They never need Terminal or Homebrew.

The first release supports Apple silicon Macs and game version 0.0.1.3 (the base game).

## Current state

The game runs on a Mac, but the official lobby doesn't work until the player installs OpenSSL through Homebrew. A lobby on the same Mac works without it.

[Apple silicon preview 1](https://github.com/ddwang/ssf2t-hd-remix-recompiled/releases/tag/v0.4.0-mac-preview.1) is the only Mac release so far. Hardware testing covers one match on one Mac, an M4 Max, at about 60 FPS ([test notes](macos-design.md#hardware-results)).

The statuses in this spec come from the code on that date and those notes. Nothing was run on a Mac for this spec.

## Requirements

### Must have for release

| ID | What the Mac version does | Status | Today |
| --- | --- | --- | --- |
| M1 | Keeps game files, saves, settings, and logs in `~/Library/Application Support`, so they work wherever the app is and survive replacing it. | Partial | They go beside the app. Saves, settings, and logs use `~/Library/Application Support/ssf2t_hd_remix` when that folder is read-only, but game files don't. That matters because macOS may run a downloaded app from a [read-only location](https://eclecticlight.co/2023/05/09/what-causes-app-translocation/). |
| M2 | Explains on the download page how to open the app when macOS blocks it. | Missing | Preview 1 doesn't mention it. Players must choose [Open Anyway](https://support.apple.com/en-us/102445) in System Settings. |
| M3 | Includes the license of every component inside the app. | Partial | Only the Node.js license is included. |
| M4 | Holds 60 FPS through Arcade mode on every Apple silicon Mac, starting with the M1. | Untested | Two rounds tested on an M4 Max. |
| M5 | Supports Xbox and PlayStation controllers for one or two local players. | Untested | Only the keyboard has been tested. |
| M6 | Uses Mac shortcuts: Command+Q quits and Control+Command+F switches full screen. | Missing | The launcher shows Alt+F4. Full screen is F11, which macOS can use for Show Desktop. Command+Q is untested. |
| M7 | Connects to the default lobby and sends bug reports without extra software. | Missing | Both need OpenSSL from Homebrew. |
| M8 | Plays online against PC players without the two games drifting apart. | Untested | The lobby already pairs Mac and PC players. No cross-platform match has been tested. |
| M9 | Explains why macOS asks for local network access, and still connects if the player declines. | Untested | macOS [requires permission](https://developer.apple.com/documentation/technotes/tn3179-understanding-local-network-privacy) to reach a player on the same network. The app gives no reason. |
| M10 | Contacts no server until the player turns on Online play or sends a bug report. | Works | The updater is off, and Online play is off by default. |

### Should have

| ID | What the Mac version does | Status | Today |
| --- | --- | --- | --- |
| S1 | Runs Title Update #1 (0.0.2.3), so Mac players can match PC players who use it. | Missing | The Mac build leaves it out. |
| S2 | Shows the game's icon in Finder and the Dock. | Missing | The app has no icon file. |
| S3 | Supports every option on the Graphics page. | Untested | No option has a recorded Mac test. |
| S4 | Builds and runs its tests on every pull request. | Missing | Only Windows has an automated build. |
| S5 | Needs no Fn key for game shortcuts on a MacBook. | Missing | Overlays use F2, F3, F5, and F7. Infinite Time uses F10. |
| S6 | Opens with a double-click, with no trip to System Settings. | Missing | The app isn't notarized. See the first open decision. |

## Out of scope

- Intel Macs, iPhone, and iPad
- The Mac App Store
- Automatic updates
- A native Metal renderer. The game keeps using Vulkan through MoltenVK.
- Evil Ryu and Violent Ken. Their files come from another game, so the app doesn't ship them.
- Any original game files. Players supply their own package.

## Open decisions

| Decision | Recommendation | Why |
| --- | --- | --- |
| Notarize the app? | Not yet | [Notarization](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution) needs a Developer ID certificate. A personal one puts your legal name on an app that contains recompiled game code. |
| How should the app make secure connections? | Use Apple's built-in networking | Bundling OpenSSL means shipping its security fixes. Its license also likely conflicts with this project's GPL-2.0-only license. |
| What is the oldest supported macOS? | 14.4 | The build allows 13.3. Below 14.4 the game uses a slower way to wait for the graphics chip, and no one has tested it. |
| Which app identifier should the app use? | One you own | The app bundle uses `com.tekrantgaming.ssf2t-hd-remix`, and the code uses `io.github.saulob.ssf2t-hd-remix`. Both carry another developer's name. Changing the bundle identifier later can make macOS ask for permissions again. |

## Acceptance tests

The release is ready when every test passes on a packaged app. Test on an M1 and an M4 Max, plus a Windows PC for online play.

- [ ] On a Mac without Homebrew, download the app, follow the download page, install the game, and start a fight. (M2, M7)
- [ ] Install and play with the app in Downloads, then in Applications. Replace the app and confirm that saves and settings remain. (M1)
- [ ] Find the license of every bundled component inside the app. (M3)
- [ ] On the M1, finish Arcade mode with the frame counter between 59 and 61 FPS. (M4)
- [ ] Play a local match with one Xbox controller and one PlayStation controller. (M5)
- [ ] Switch full screen with Control+Command+F and quit with Command+Q. (M6)
- [ ] Send a bug report. (M7)
- [ ] Play 10 online matches against a PC, five hosted by each side, with at least two through the relay. Both logs show `mismatches=0` after every fight. (M8)
- [ ] Deny local network access, then finish a match with a PC on the same network. (M9)
- [ ] With Online play off, play a match and confirm that the app opens no network connections. (M10)

## Build order

1. **Test Mac against PC online (M8).** This needs no code changes if the Mac has Homebrew's OpenSSL. It comes first because a mismatch changes the whole plan.
2. **Replace OpenSSL with Apple's networking (M7).** Online play then works for every player.
3. **Move player files to Application Support (M1).** Copy existing files over from beside the app. The game now moves saves and settings the other way when it can, so reverse that first.
4. **Fix the Mac details (M2, M3, M6, M9, S2).** Add the download instructions, licenses, shortcuts, network permission message, and icon.
5. **Run the acceptance tests and publish preview 2 (M4, M5, M10).**

S1 and S3 to S6 follow preview 2.
