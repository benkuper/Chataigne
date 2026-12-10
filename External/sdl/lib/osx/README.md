# macOS SDL2 framework

Both macOS exporters embed `SDL2.framework` from the official [SDL 2.32.10 release](https://github.com/libsdl-org/SDL/releases/tag/release-2.32.10). The `SDL2-2.32.10.dmg` SHA-256 is `4a7ac31640d70214e848f994be8a12849c0f97918a7e6c2e27a40036166d1a7f`.

The framework contains Intel and Apple Silicon slices. Keep its symlinks, headers, binary, and signed resources together when updating it. The Windows SDL library and Linux system package are independent of this framework.
