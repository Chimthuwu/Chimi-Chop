# Security Policy

## Supported versions

Security fixes go into the latest release. Please update to it before reporting.

| Version | Supported |
|---|---|
| Latest release | Yes |
| Older releases | No |

## Reporting a vulnerability

**Please don't open a public issue for security problems.**

Report it privately through GitHub instead:
**[Report a vulnerability](https://github.com/Chimthuwu/Chimi-Chop/security/advisories/new)**

Include what you found, the version, OS and DAW, and the steps or a file that reproduces it.

What to expect:
- We reply within 3 business days.
- We aim to release a fix within 30 days for confirmed issues, sooner for serious ones.
- We credit you in the advisory and release notes, unless you'd rather stay anonymous.
- We'll coordinate with you on when the details are made public.

## What's in scope

ChimiChop runs inside your DAW, so anything that could affect your computer or your projects is in scope, for example:
- A project, saved plug-in state or audio file that crashes the DAW, uses unbounded memory, or runs code when loaded.
- The stem model download: anything that could make the plug-in accept a file other than the published model.
- The Internet Archive metadata and audio downloads: anything that could make the plug-in grab the wrong item or file, or act on a hostile recording or metadata response.
- Problems in the installers or install scripts.
- Release files that don't match this source code or aren't signed as described below.

Audio quality bugs and crashes that need no untrusted input are regular bugs: please open a normal issue.

## What ChimiChop does and doesn't do

- **Network requests, only when you ask for it.** ChimiChop makes no connection at start-up, during
  playback, or when a project or sample loads, and there is no background activity of any kind: no
  telemetry, no analytics, no account or licence check, and no auto-update. (Project paths on other
  machines are never opened automatically.) Two features connect, each only on a user action:
  - **Stem model download.** When you press SEPARATE STEMS and the model isn't on your computer yet,
    ChimiChop downloads `https://github.com/FlayrLabs/flayr-chop/releases/download/model-htdemucs-4s-v1/ggml-model-htdemucs-4s-f16.bin`
    over HTTPS (GitHub redirects release downloads to its own file servers; at most 8 redirects are
    followed). The asset is still hosted under the project's former FlayrLabs repository; the plug-in
    refuses anything that isn't exactly the expected size and keeps the file only if its SHA-256
    matches the value pinned in the source (`Source/stems/Stems.cpp`), and the model is checked
    against that SHA-256 again every time it's loaded — so the file is verified by content, wherever
    it is served from. It is stored with the other ChimChops data (`ChimChops/models`, below).
  - **Internet Archive browsing and grabbing.** Pressing ARCHIVE opens an embedded browser on
    `https://archive.org/details/audio`. That page is the Internet Archive's own web content:
    archive.org sees the usual browser request (your IP address and user agent) and may load its own
    sub-resources and cookies under its own privacy policy; ChimiChop does not proxy, log or add
    anything to those requests. When you pick an item, ChimiChop itself then makes two direct HTTPS
    requests to `archive.org`: `GET /metadata/<item id>` to list the item's files, and
    `GET /download/<item id>/<file>` for the first audio file. The only data sent is the item id in
    the URL path and a generic user-agent header; there is no account, token or identifier of yours.
    The downloaded audio is decoded to WAV in the browser and saved to
    `Music/ChimChops/Internet Archive/` (see below), then loaded like any other sample.
  Everything else — loading samples or projects, playback, analysis — is local and never connects.
  The plug-in declares no sandbox entitlements or resource-usage grants of its own; it runs with
  your DAW's permissions.
- **Files it reads:** the audio file you load (projects store its path and its library copy's path,
  not the audio).
- **Files it writes:** a copy of each sample you load in `Music/ChimChops/Samples` (so projects
  reopen in sandboxed hosts; see the README for clearing it); the stem model
  (`ChimChops/models` in `%APPDATA%` on Windows, `~/.local/share` on Linux) and a per-track stem
  cache (`ChimChops/stems` in `%APPDATA%`, or `~/.config` on Linux); WAV files you export; slices
  you drag out of the plug-in, saved in `Music/ChimChops/Slices`; and recordings grabbed from the
  Internet Archive, saved as WAV in `Music/ChimChops/Internet Archive`. Deleting any of these
  ChimiChop folders is always safe.
- **No elevated privileges.** The plug-in runs with your DAW's permissions. The installers only copy the plug-in into the standard plug-in folders.
- Saved state from a project is size-limited, and every value is range-checked before use.

## Verifying your download

GitHub records a SHA-256 digest for every release asset. Check your file against it:

```sh
certutil -hashfile ChimiChop-*-Windows-Setup.exe SHA256  # Windows
sha256sum ChimiChop-*-Linux-x64.tar.gz                   # Linux
```

**Windows and Linux:** these files are built from the tagged source by GitHub Actions, in public, and carry a signed build provenance attestation. With the [GitHub CLI](https://cli.github.com):

```sh
gh attestation verify ChimiChop-*-Windows-Setup.exe --repo Chimthuwu/Chimi-Chop
```

The Windows installer isn't Authenticode-signed yet, so Windows SmartScreen may warn about it.
