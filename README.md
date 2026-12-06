# Ladybird

[Ladybird](https://ladybird.org) is a truly independent web browser, using a novel engine based on web standards.

> [!IMPORTANT]
> Ladybird is alpha software, so some websites won’t work, and it will crash sometimes.
> When that happens, tell us! You can report a broken site from inside the browser.
> After a crash, you can read the crash report and decide whether to send it.
> Our [privacy policy](https://ladybird.org/privacy/) has the details.

## This fork: Ladybird + app mode

This is a fork of [LadybirdBrowser/ladybird](https://github.com/LadybirdBrowser/ladybird). Its `release` branch is
upstream `master` plus the changes below, and is otherwise the same browser.

### Websites as apps

A website can be opened as an app, in the way of a site-specific browser, kiosk window or installed PWA:

```
ladybird --profile=app-example-com --app=https://example.com/ --app-id=org.ladybird.Ladybird.app.example-com
```

- `--app=<url>` opens the site in a window of its own, with a native title bar and no tab bar, menu bar or bookmarks.
  The window is named after the page and uses its favicon as its icon.
- Links to other sites open in the default browser, whether they would have opened in the same tab or a new one, and
  the app stays where it was. Links within the site stay in the app; those that ask for a new tab get a window.
- `--app-id=<id>` names the app's desktop file, without its extension, so that the desktop groups the window under
  the app's launcher and not under the browser's.
- Each app is meant to have a profile of its own (`--profile`), which keeps its logins apart from the browser's and
  from other apps'. Starting an app that is already running raises its window.

On Linux, **Install Site as App…** in the Ladybird menu does this for the current site: it writes a launcher to
`~/.local/share/applications` and the page's favicon to `~/.local/share/icons`, with a profile named after the
site's host. To have a second app for the same site, such as for another account, copy the launcher and give the
copy another name, profile and app id.

### Media keys on Linux

While a page plays media, the browser is an [MPRIS](https://specifications.freedesktop.org/mpris-spec/latest/) player
on the session bus, so the play, pause, next and previous keys of keyboards and headsets control it, as do desktop
media widgets and `playerctl`. Upstream only shows the media session to the system on macOS.

### Hardware decoded video on AMD GPUs

Video decoded through VA-API played with sound and no picture with Mesa's RADV driver. Importing its frames into
Vulkan now works there, which takes a patch to Skia, in `Meta/CMake/vcpkg/overlay-ports/skia`. RADV offers no linear
filtering for these frames, so they are scaled without it; `--disable-features=vaapi_video` decodes on the CPU instead.

## Features

We aim to build a complete, usable browser for the modern web.

Ladybird uses a [multi-process architecture](Documentation/ProcessArchitecture.md) with a main UI process,
WebContent renderer processes, and helper processes for tasks such as networking, image decoding, compositing and media.

Documents from different sites run in separate renderer processes, each sandboxed from the rest of the system.
Image decoding and network connections are done out of process, separately for each site, to be more robust against
malicious content.

At the moment, many core library support components are inherited from SerenityOS:

- LibWeb: Web rendering engine
- LibJS: JavaScript engine
- LibWasm: WebAssembly implementation
- LibCrypto/LibTLS: Cryptography primitives and Transport Layer Security
- LibHTTP: HTTP/1.1 client
- LibGfx: 2D Graphics Library, Image Decoding and Rendering
- LibUnicode: Unicode and locale support
- LibMedia: Audio and video playback
- LibCore: Event loop, OS abstraction layer
- LibIPC: Inter-process communication

## How do I run this?

Download the alpha release for Linux or macOS from [ladybird.org](https://ladybird.org/download/).

To build it yourself, see the [build instructions](Documentation/BuildInstructionsLadybird.md).

Ladybird runs on Linux, macOS, Windows (with WSL2), and many other \*Nixes.

## How do I read the documentation?

Code-related documentation can be found in the [documentation](Documentation/) folder.

## Get in touch and participate!

Join [our Discord server](https://discord.gg/nvfjVJ4Svh) to participate in issue and development discussions.

Please read [Getting involved with Ladybird](Documentation/GettingStartedContributing.md) if you're new to Ladybird and want to help.

Before opening an issue, please see the [issue policy](CONTRIBUTING.md#issue-policy) and the [detailed issue-reporting guidelines](ISSUES.md).

The project participation guidelines can be found in [`CONTRIBUTING.md`](CONTRIBUTING.md).

## License

Ladybird is licensed under a 2-clause BSD license.
