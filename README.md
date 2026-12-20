# Macro panel - stage 2 (JC8012P4A1C, ESP32-P4, ESP-IDF 6.1.x)

USB HID macro pad on the Guition JC8012P4A1 / JC8012P4A1C_I_W_Y with **Wi-Fi (via the on-board C6) and a web editor**.

- Display: JD9365 800x1280 landscape, **V2 panel (batch 2624+)** - set `PANEL_V2 0` in `board.h` for older batches
- Touch: GSL3680; USB: TinyUSB HID keyboard + media keys on the high-speed USB-C port
- Wi-Fi: ESP-Hosted over SDIO to the ESP32-C6 (works with the stock v0.0.6 slave firmware)
- Web editor: edit up to 12 buttons (shortcut / media key / typed text / colour), saved to flash

## Using it
1. Flash, power up. The header shows how to reach the panel.
2. **First time:** the panel opens a Wi-Fi hotspot `MacroPanel-XXXX`. Join it (password = the web password shown on the panel),
   open `http://192.168.4.1`, log in (user `admin`), enter your home Wi-Fi in the Wi-Fi section and press *Save & connect*.
3. When it joins your network the header shows `http://<ip>`. Open that address from any device on the network.
4. Edit buttons, *Save buttons*; the panel updates immediately. *Test* sends a button to the PC.

## Screen orientation and panel buttons
The screen can run landscape (4 x 3 buttons), portrait (3 x 4), or either one flipped upside-down. Set it in *Time, widgets and data*,
or give a slot the type **panel action** and pick *Rotate screen* / *Flip screen* - tapping it changes the orientation at once and it is remembered.
Other panel actions: next/previous page, cycle brightness, start Bluetooth pairing. Touch calibration stays valid in every orientation.

## Bluetooth keyboard
The panel can type into a PC or phone over Bluetooth LE as well as USB (*Send keys over*: automatic = USB if plugged in, else Bluetooth).
1. Press the *Start pairing* button on the web page (or a panel action button). The panel is discoverable for 2 minutes.
2. On the computer/phone open Bluetooth settings and add the device named as set in the page (default "Macro Panel").
3. Paired hosts reconnect by themselves. Outside the 2-minute window the panel refuses new devices, because buttons can type text.
Bluetooth runs on the C6 co-processor over the same link as Wi-Fi. If the C6's firmware has no Bluetooth the page says so and everything else still works.
Turning Bluetooth on/off or renaming the device needs a restart (button on the page).

## Pages and widgets
Up to **8 pages** of 12 slots each. With more than one page, tabs appear along the bottom of the panel.
Slots can be **widgets** that show live information (tap one to refresh it):
- **clock** - NTP time in any time zone (12/24 h, optional seconds). The header always shows the clock too.
- **weather** - temperature and conditions from Open-Meteo (no key). Search a city in the web page.
- **currency** - exchange rate/amount conversion from Frankfurter (European Central Bank rates, no key).
- **stock** - Finnhub (free API key from finnhub.io, reliable) or Stooq (no key, may stop working).
NTP servers, the default time zone and the stock source are set in *Time, widgets and data*.

## Button types
shortcut (modifiers + key), media key, type text (optionally then Enter), and **launch program**: opens a Run/Spotlight
prompt on the PC (Windows Win+R or Start search, Linux Alt+F2 or Super, macOS Spotlight), types the program name and presses Enter.

## Network address
The page has a *Network address* section: automatic (DHCP) or a fixed IP with netmask, gateway and DNS.
The same settings are available from scripts, see below.

## Touch
If taps land in the wrong place, press *Calibrate touch on the panel* in the web page. The panel shows four crosshairs;
tap each one. The mapping is saved. *Reset to default* undoes it.

## Using it from scripts / other programs
    curl -u admin:PASSWORD -X POST http://<ip>/api/press -d '{"label":"Copy"}'      # or {"page":0,"index":0}
    curl -u admin:PASSWORD -X POST http://<ip>/api/page -d '{"page":1}'             # switch the panel to page 2
    curl -u admin:PASSWORD -X POST http://<ip>/api/refresh -d '{}'                  # refresh widget data
    curl -u admin:PASSWORD http://<ip>/api/state
    curl -u admin:PASSWORD -X POST http://<ip>/api/ip -d '{"mode":"static","ip":"192.168.1.50","mask":"255.255.255.0","gateway":"192.168.1.1","dns":"192.168.1.1"}'
    curl -u admin:PASSWORD -X POST http://<ip>/api/ip -d '{"mode":"dhcp"}'
    curl -u admin:PASSWORD -X POST http://<ip>/api/calibrate -d '{"action":"start"}'   # or "reset"

The web password is generated on first boot and kept in flash. The page can make the panel type on your PC, so keep it private.

## Updating without losing settings
Flashing the *full* image (offset 0x0) erases saved Wi-Fi, password, layout and touch calibration. To keep them, flash only the
app image: `esptool.py --chip esp32p4 -p /dev/ttyUSB0 write_flash 0x20000 macropanel-stage3-app.bin`.

## Build
    . $HOME/esp/esp-idf/export.sh        # ESP-IDF 6.1.x
    tools/setup_vendor.sh                 # fetch + port vendor LCD/touch drivers
    idf.py set-target esp32p4
    idf.py build
