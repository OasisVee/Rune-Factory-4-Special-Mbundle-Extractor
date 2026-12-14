# Rune Factory 4 Special Mbundle Extractor
A simple Extractor for Files with extension .mbundle

## How to use it on Windows

Drag your `.mbundle` file onto the Windows executable. It extracts the files
into a folder named after the bundle in the current working directory.

## How to use it in Termux on Android

The original Windows executable targets .NET Framework and does not run in
Termux. Build the native Android command-line binary in Termux:

```sh
pkg update
pkg install clang libiconv
termux-setup-storage
clang++ -std=c++17 termux/mbundle-extractor.cpp -o mbundle-extractor \
  -L"$PREFIX/lib" -liconv
```

Run it with the path to the bundle as the argument:

```sh
./mbundle-extractor "/sdcard/Download/example.mbundle"
```

The extracted files are written to a folder named after the bundle in the
directory where the command is run. `termux-setup-storage` grants Termux access
to shared storage; Android may ask you to approve that access.

To rebuild a bundle after editing its extracted files, pass the extracted
directory to `--repack`:

```sh
./mbundle-extractor --repack "bundlePatch1"
```

The rebuilt bundle is written as `out/bundlePatch1.mbundle` under the current
working directory. Add `--delete-source` to remove the extracted directory
after the bundle has been written successfully:

```sh
./mbundle-extractor --repack "bundlePatch1" --delete-source
```

This cleanup option is explicit and refuses to remove the current working
directory, a filesystem root, or a directory containing the output folder.

The Termux version reads RF4Special's Muteki binary-plist `.mbundle` format,
including bundles such as `bundlePatch1.mbundle`. The binary is built on-device
so it matches the Android device's architecture.

## Special thanks
The user of Reddit JPANv2 for explaining how binaries are created. https://www.reddit.com/user/JPANv2/
