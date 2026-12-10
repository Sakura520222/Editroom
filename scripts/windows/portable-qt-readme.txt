Editroom Qt for Windows

Extract the whole archive and run Editroom.cmd or bin\editroom_qt.exe. Keep bin, lib and share
together when moving the application. H.264 export uses Windows Media
Foundation. Windows N editions require the Media Feature Pack.

Editroom is distributed under the MIT license in LICENSE.txt. This application
dynamically links to Qt 6 under the GNU Lesser General Public License version 3.
The Qt license texts and third-party notices are in licenses/msys2/qt6-base and
licenses/msys2/qt6-declarative. The matching sources ZIP includes the
corresponding Qt source archives, MSYS2 build recipes and patches. Users can
replace the Qt DLLs and matching platform plugins and QML modules under bin
with compatible shared builds while Editroom is closed.

The LGPL FFmpeg and MLT libraries and Kvazaar are also provided as shared
libraries. Their licenses are in licenses/ and their corresponding sources
and build settings are in the matching sources ZIP. See licenses/README.md,
RELEASE-NOTES.md and BUILD-REVISION.txt for the exact build and known limitations.
The application is not code-signed; do not disable Windows protection to run it.
Whisper CLI and speech models are not bundled. macOS Qt is not part of this release.

Optional: run editroom-shortcut.ps1 in PowerShell to add Editroom Qt to your
current user Start Menu; run it with -Remove to remove only that installation's
shortcut. This is not automatic and needs no administrator access. If you move
the portable directory, remove the old shortcut before moving it and add it again.
