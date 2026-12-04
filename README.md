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

Builds are attached to GitHub releases: `mccleaner-windows-amd64.exe`, `mccleaner-x86_64.AppImage` for Linux (make it executable, then run it), and `mccleaner-macos.zip` (Intel and Apple silicon, unsigned: right-click the app and choose Open the first time). `SHA256SUMS.txt` lists each file's checksum. Pushing a `v*` tag builds them via `.github/workflows/release.yml`.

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
