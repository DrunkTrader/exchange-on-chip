# Build and run

Three parts, and each one works without the next: the tests, the relay with a simulated chip, and the real board.

## 1. The engine and its tests

You need CMake 3.20 and a C++20 compiler (tried: MSVC 2022, GCC 13). There is nothing to install besides.

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux the programs are in `build/`, on Windows in `build/Release/`. Useful by hand:

| Command | What it does |
|---|---|
| `engine_test 10000000` | compares the engine with a slow second one on 10,000,000 random commands |
| `protocol_test` | relay and chip talk over a connection that keeps breaking |
| `replay 1000000 1` | prints the event hash that the chip must reach too |

Add `-DEXCHANGE_ASAN=ON` to find memory mistakes. With GCC and Clang it also checks for undefined behaviour. On Windows use the "x64 Native Tools" prompt and `--config RelWithDebInfo`.

## 2. The relay and the page, without a board

### With Docker

```sh
python tools/make_secrets.py
docker build -t exchange-relay .
docker run --rm --network host --user "$(id -u):$(id -g)" -v "$PWD/secrets:/secrets:ro" exchange-relay /secrets --sim
```

Open http://127.0.0.1:8080. The first build takes a while because it compiles OpenSSL. Host networking needs Linux, or a Docker Desktop with that feature switched on.

### Without Docker

You need [vcpkg](https://vcpkg.io), which builds the libraries in `vcpkg.json`, and `openssl` on the PATH.

```sh
python tools/make_secrets.py
cmake -S . -B build-relay -DEXCHANGE_RELAY=ON -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build-relay --config Release --target relay
build-relay/Release/relay secrets --sim
```

Start the relay in the project folder, because it reads `web/` there. It reads the files once, so restart it after a change.

| Option | Meaning |
|---|---|
| `--sim` | run the chip's code inside the relay |
| `--load N` | send N random commands to a freshly started board and check every answer |
| `--lan ADDRESS` | also serve browsers on this address, for phones at home |
| `--port N` | port for browsers, 8080 if not given |
| `--chip-host ADDRESS` | wait for the chip on this address only |

The end-to-end tests need Node 22, and `page_test` needs Chrome or Edge. They run against whatever relay is running, with or without a board:

```sh
node tests/relay_test.mjs
node tests/page_test.mjs
```

If vcpkg on Windows stops with "being used by another process", a virus scanner is probably holding the folder it just made. Extract the folder it names yourself with `git archive` and run it again.

## 3. The board

You need an ESP32-S3 with 16 MB of flash, a USB cable, [ESP-IDF v5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/) and 2.4 GHz Wi-Fi. The ESP32-S3 has no 5 GHz radio. This was built with v5.5.7 for an ESP32-S3-N16R8 board. Other boards are not tried.

Use the ESP-IDF shell and start in `firmware/`. `COM4` is the board's port, on Linux something like `/dev/ttyACM0`.

```sh
idf.py -B build -D SDKCONFIG=build/sdkconfig build
python check_bootloader_fix.py
idf.py -B build -D SDKCONFIG=build/sdkconfig -p COM4 flash
```

Go on only if the check prints `PASS`. It is about the XMC flash chip on this board, which ESP-IDF does not know. Boards with other flash chips take ESP-IDF's usual path. Delete `build/sdkconfig` after changing `sdkconfig.defaults`, or the old settings win.

Then store the Wi-Fi name, its password, and where the relay is. Two lines on stdin, so the password shows up in no command line and no file:

```sh
python provision.py COM4 192.168.137.1            # your own network: the relay's port 8443
python provision.py COM4 exchange.example.com:443 # behind a proxy, see DEPLOY.md
```

The script also copies `secrets/cert.pem` and `secrets/chip_token` to the board. After new secrets, run it again. See what the board says with `python read_report.py COM4 30`.

### If your router has no 2.4 GHz

A Windows PC can help out. The firewall commands need an administrator PowerShell:

```powershell
powershell.exe -File tools\firewall.ps1 allow          # the board may reach the relay on this PC
powershell.exe -File tools\firewall.ps1 allow-phones   # so may phones at home, see --lan
powershell.exe -File tools\hotspot.ps1 start
powershell.exe -File tools\hotspot.ps1 credentials | python firmware\provision.py COM4 192.168.137.1
```

`hotspot.ps1 stop` and `firewall.ps1 remove` undo it. Windows turns the hotspot off after a few minutes without a device.

### The benchmark

It replays 1,000,000 fixed commands without Wi-Fi, compares the result with the PC and prints the latency table.

```sh
idf.py -B build-bench -D SDKCONFIG=build-bench/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.bench" build
python check_bootloader_fix.py build-bench/bootloader/bootloader.elf
idf.py -B build-bench -D SDKCONFIG=build-bench/sdkconfig -p COM4 flash
python read_report.py COM4
```
