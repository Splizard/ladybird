# Ladybird + app mode

This is a fork of [LadybirdBrowser/ladybird](https://github.com/LadybirdBrowser/ladybird). Its `release` branch is
upstream `master` plus the changes below, and is otherwise the same browser — the same alpha software, with the same
multi-process architecture and the same libraries from SerenityOS, and everything else upstream's README,
[documentation](Documentation/) and [CONTRIBUTING.md](CONTRIBUTING.md) describe still applies.

## Websites as apps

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

## Media keys on Linux

While a page plays media, the browser is an [MPRIS](https://specifications.freedesktop.org/mpris-spec/latest/) player
on the session bus, so the play, pause, next and previous keys of keyboards and headsets control it, as do desktop
media widgets and `playerctl`. Upstream only shows the media session to the system on macOS.

## Hardware decoded video on AMD GPUs

Video decoded through VA-API played with sound and no picture with Mesa's RADV driver. Importing its frames into
Vulkan now works there, which takes a patch to Skia, in `Meta/CMake/vcpkg/overlay-ports/skia`. RADV offers no linear
filtering for these frames, so they are scaled without it; `--disable-features=vaapi_video` decodes on the CPU instead.

## Voice and video calls

Calls on sites such as Discord dropped the audio of the people in them:

- Through a Bluetooth headset, or any output that takes longer than about 100ms to play what it is given, a call went
  silent after its first moments. Live audio is now played late through such an output, rather than not at all.
- The start of what someone said after a pause was cut off, for longer the longer the pause.
- When a sender's clock fell behind, or the page was busy, received audio could go silent for minutes at a time.

## Screen sharing

Pages can share a screen or window with `navigator.mediaDevices.getDisplayMedia()`, which Discord's Share Your Screen
uses. On Linux the desktop's screen cast portal asks which screen or window to share, and the CameraServer streams it
from PipeWire.

A page that asks for the screen's audio too, as Discord does, gets what every other program plays: each program's
playback is recorded on its own and mixed, and Ladybird's own is left out, so the people in a call don't hear themselves
back. Only programs that play through PulseAudio or PipeWire are heard, and all of them are, not only the one whose
window is shared. Other Ladybird tabs aren't heard either.

The CameraServer's sandbox also lets it load the system's PipeWire modules and plugins, and run on musl, so cameras work
in builds against the system's PipeWire.

## License

Ladybird is licensed under a 2-clause BSD license.
