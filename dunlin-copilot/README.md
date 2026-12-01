# Dunlin Copilot

The GUI and device clients of **Dunlin C**.

- `macos/`: SwiftUI and directly openable `DunlinCopilot.xcodeproj`.
- `esp32/`: the existing compact device branch; the board project is `esp32/esp32/`, with sibling Agent, Python and serial adapters.
- `linux/` contains the GTK 3 Ubuntu client, with Xorg and Wayland launchers and package instructions in its README.
- `windows/` is reserved for the Windows client.
- `assets/`: shared transparent icon master and macOS icon container.

Shared C desktop orchestration remains in `../desktop/`, reusable independent modules in `../modules/`, isolated DSH/Python hosts in `../hosts/` and compatibility contracts in `../compat/`. They do not depend on SwiftUI. User state, credentials and build outputs are not moved with source directories.
