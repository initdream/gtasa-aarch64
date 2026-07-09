# gtasa-aarch64

Port of Grand Theft Auto: San Andreas (Android aarch64) to Linux aarch64

## Requirements

- An aarch64 environment
- Game files from a legitimate Android copy of Grand Theft Auto: San Andreas (including the 64-bit `libGTASA.so` and `obb`/data files)

## Build

```bash
mkdir build
cd build
cmake ..
make
```

## Run

```bash
./gtasa
```

## Credits

* **[gtasa_vita](https://github.com/TheOfficialFloW/gtasa_vita)** by [@TheOfficialFloW](https://github.com/TheOfficialFloW)
  * For the original JNI driver, ARM memory patches, and game-specific stubs that made this port possible.

* **[nextos_ports_android](https://github.com/felc18-blip/nextos_ports_android)** by [@felc18-blip](https://github.com/felc18-blip)
  * For the aarch64 version of this port.

## Legal

You must own a legitimate copy of the game to use this port.
