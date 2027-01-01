# AirportRtWlan

Native macOS AirPort Wi-Fi driver for Ralink RT3290 (`1814:3290`) PCIe wireless cards on macOS Sequoia (15.2 – 15.8+) — no OpenCore Legacy Patcher (OCLP) root patches required.

Built as an `ItlHalService` hardware backend (`ItlRt3290`) on top of `AirportItlwm` (`IO80211Family` / `IOSkywalkFamily`), `AirportRtWlan` integrates directly with macOS Control Center Wi-Fi, System Settings, Keychain auto-join, and Private Wi-Fi Address.

## Supported Hardware

| Card / Module | PCI ID | Status | Notes |
| :--- | :--- | :--- | :--- |
| Ralink RT3290 | `1814:3290` | ✅ Working (macOS Sequoia 15.8) | 802.11b/g/n (2.4 GHz, 20/40 MHz), WPA2-PSK, Private Wi-Fi Address |

## Verified Features & Capabilities

* **Native AirPort Integration:** Works directly in Control Center, System Settings, and Keychain auto-join without OCLP root patches.
* **Sleep & Wake:** Clean sleep/wake handling with connection recovery and no connection drops.
* **Apple Account & Continuity Services:** Verified working with Apple ID sign-in, FaceTime, iMessage, AirPlay, Apple Music, and Apple Mail.
* **802.11n HT20/HT40 & Rate Adaptation:** Supports 20 MHz and 40 MHz channel bonding, A-MPDU Block Ack, and dynamic MCS 0–7 rate scaling.
* **Private Wi-Fi Address:** Automatically detects macOS MAC randomization changes (`writeAddresses`) and re-associates cleanly without kernel panics.
* **Security:** WPA2 Personal (WPA2-PSK) and WEP/RSN via `net80211`.
* **Tested Real-World Speed:** ~19.61 Mbps down / ~3.29 Mbps up on 2.4 GHz 802.11n.

## Installation & OpenCore Setup

* **Note on Bundle Name:** The prebuilt `.kext` in the Releases archive is packaged under the filename `AirportItlwm.kext`. Remove any genuine Intel `AirportItlwm.kext` before installing so they do not conflict.
* **Map USB Ports First (Required):** The RT3290 is a PCIe Wi-Fi + USB Bluetooth combo card. On many laptops (especially HP models), the Wi-Fi radio will remain gated off until USB ports are mapped (`USBMap.kext` / `UTBMap.kext`) with the internal RT3290 USB port enabled (Type 255).
* **Configure OpenCore Quirks:** Set `Kernel -> Quirks -> DisableIoMapper = true` in `config.plist` so the card's 32-bit physical DMA rings work without AppleVTD remapping issues.
* **Inject Kext via OpenCore:** Download the archive from **Releases**, copy `AirportItlwm.kext` from the release zip into `EFI/OC/Kexts/`, and add it under `Kernel -> Add` in `config.plist`:
  * `BundlePath`: `AirportItlwm.kext`
  * `ExecutablePath`: `Contents/MacOS/AirportItlwm`
  * `PlistPath`: `Contents/Info.plist`
  * Do not install into `/Library/Extensions/`.

## Building from Source

You only need full Xcode, `git`, Python 3, and an internet connection. The build script automatically clones `laobamac/itlwm` and `acidanthera/MacKernelSDK`, injects the RT3290 HAL files, patches the PCI ID (`0x32901814`), and builds the Sequoia kext:

```bash
chmod +x build.sh
./build.sh
