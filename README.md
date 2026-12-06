# mccleaner.cpp

A C++ desktop companion to [Chunk Cleaner for Minecraft](https://tools.indifferentbroccoli.com/minecraft/chunkcleaner/).
It compacts dead space inside Minecraft Java Edition region files, trims frontier protochunks, or deletes unused chunks in a local world folder or on a remote game server over SFTP.

The window is drawn natively with Dear ImGui on SDL3, with no browser engine inside. It uses the same C++20 region engine (`core/`) that powers the browser WebAssembly build:

- **Pass 1 (header peek):** reads only the first 8 KiB of each `.mca` file (up to 24 concurrent SFTP range reads) to map populated chunks, dead space, and 0-byte stubs.
- **Pass 2 (deep scan):** decodes chunk NBT metadata (`InhabitedTime`, `Status`/`status`, `block_entities`, `entities/`, `poi/`, and external `.mcc` chunks) and renders top-down `MapColor` tiles, slicing the Nether below the bedrock ceiling (`y < 122`).
- **Raw-sector copy compaction:** keeps surviving chunks byte-for-byte without re-serializing NBT, preserving Paper Starlight tags, modded keys, mixed compression (`GZIP`, `ZLIB`, `NONE`, `LZ4Block`, custom `127`, `.mcc`), and original timestamps.
- **Safety guards:** checks `session.lock` and `level.dat` mtime before cleaning, fails closed on unparsed/corrupt/custom-compressed chunks, backs up modified files to `_chunkcleaner_trash/` before overwriting, and uses `posix-rename@openssh.com` for atomic SFTP replacement.

Stop the game or server before cleaning, and keep a backup.

## Download

Builds are attached to GitHub releases: `mccleaner-windows-amd64.exe`, `mccleaner-x86_64.AppImage` for Linux (make it executable, then run it), and `mccleaner-macos.zip` (Intel and Apple silicon, unsigned: right-click the app and choose Open the first time). `SHA256SUMS.txt` lists each file's checksum. Pushing a `v*` tag builds them into a draft release (`.github/workflows/release.yml`). To publish it, download the draft's `SHA256SUMS.txt`, sign it with the release key (`openssl dgst -sha256 -sign release-signing.key -out SHA256SUMS.txt.sig SHA256SUMS.txt`), upload `SHA256SUMS.txt.sig` to the draft and publish. The apps refuse to update from a release without a valid signature.

## Updates

On start, mccleaner asks GitHub for the latest release of `indifferentketchup/mccleaner.cpp`. If it is newer, a bar offers Update, What's new and Later; nothing is downloaded until Update is pressed. Update downloads this platform's file from the release, checks that the release's `SHA256SUMS.txt` is signed by the release key built into the app (`SHA256SUMS.txt.sig`), checks the file against it and puts it in place of the running copy (the AppImage file, the `.exe`, or `mccleaner.app`), then offers to restart. A copy that can't replace itself, for example one in a folder it can't write to or a Mac app run straight from Downloads, links to the release page instead. Builds without a release version (`dev`, the default for local builds) never check. CI stamps the version from the tag with `-DMCCLEANER_VERSION`.

## Build

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

To also build and run the core test suite:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMCCLEANER_BUILD_TESTS=ON
cmake --build build
./build/core/mccleaner_tests
```

Linux needs CMake 3.24+, a C++20 compiler, Ninja, and the X11, Wayland, EGL/OpenGL, and D-Bus development headers.

NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.
