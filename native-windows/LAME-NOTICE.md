# MP3 encoder and relinking
NTK Recorder's optional MP3 function uses [LAME 3.100](https://lame.sourceforge.io/) by the LAME project, licensed under the GNU Lesser General Public License version 2.1 or later. See LAME's COPYING and source for the license and copyright notices. No warranty. The existing recording engine does not use LAME when WAV is selected.
When this binary is distributed, provide the LAME source archive, license, and complete corresponding Recorder source at the release tag alongside it. The Recorder code and build scripts allow recipients to rebuild and relink with their own modified library. Distribution of this combination permits modification for personal use and reverse engineering for debugging modifications to LAME.
## Relink
Use Windows x64 Visual Studio 2022 with C++ desktop tools. Extract the Recorder source at the release tag. Keep the LAME archive next to it. In the x64 Native Tools command prompt, change to `native-windows` and run:
```cmd
set "NTK_LAME_SOURCE=C:\your\lame-3.100.tar.gz"
set "NTK_LAME_ENABLED=1"
build.cmd
```
The source archive is expected to have a top-level directory `lame-3.100`. The same steps accept your explicitly selected locally modified archive; CI accepts only the pinned original source. The one file needed to run Recorder is `build\NTK Recorder Native.exe`.
