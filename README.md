# Rain Cover Control Center

| Layer           | Technology                          |
|-----------------|-------------------------------------|
| Frontend        | HTML, CSS, JavaScript               |
| Backend         | Python (Django)                     |
| Database        | SQLite                              |
| Hosting         | PythonAnywhere                      |
| Version control | Git, GitHub                         |
| Device          | ESP32 (Arduino C++)                 |

## How it works

The ESP32 can't be reached from the internet, so it calls the website instead:

```
Browser  <->  Django (PythonAnywhere + SQLite)  <->  ESP32
                                      every 5 s: ESP32 POSTs readings,
                                      Django replies with a waiting command
```

* The website stores devices in SQLite (no more browser localStorage).
* Each device gets its own **API key**; the ESP32 sends it as `X-API-Key`.
* Clicking **Close cover / Open cover** queues a command; the ESP32 picks it up
  within about 5 seconds. Commands older than 5 min are dropped.
* The website needs a login (Django user). Only the ESP32 endpoint uses the API key.

## What is new (add-ons)

Nothing in the existing wiring was moved or changed. The new parts use **new pins only**
(diagram: `wiring/Esp32FullWiring.svg` = your old project + the new add-ons together, powered by a power bank; your original `Esp32ArduinoIoTFinal.svg` is untouched).

| Add-on | Parts | ESP32 pins | Power |
|---|---|---|---|
| Online / offline LEDs | green LED + red LED, one 220 ohm resistor each | green **D27**, red **D13** (LED long leg on the resistor side, short leg to GND) | n/a |
| Online / offline on a screen | Bare 16x2 LCD (1602, 16 pins, no backpack) | RS **D21**, E **D22**, D4 **D23**, D5 **D17**, D6 **D16**, D7 **D4** | VDD to 5 V, GND / RW / K to GND, A to 5 V through 220 ohm, V0 to the middle pin of a 10k pot (pot ends to 5 V and GND) |
| Power (runs the whole rack) | Any 5 V 2 A power bank, a USB cable, an ON/OFF switch rated 3 A or more in the cable's red wire | no extra pins | ESP32 USB-C port |

**What the new parts show**

* **Green LED** = the website is answering (online). **Red LED** = offline. **Red blinking** = setup mode (DryingRack-Setup is open).
* **LCD** line 1: `ONLINE` / `OFFLINE` and the cover position. Line 2: rain and light readings
  (`R1234 L2345 USB`; with a battery build it shows `B87%` and `LOW!` under 20 %). When offline, line 2 says why:
  `NO WIFI`, `CONNECTING...`, `WRONG API KEY` or `NO SERVER`. In setup mode it shows `SETUP MODE` and `192.168.4.1`.
* `SETUP MODE` appears on the LCD while the setup network is open.
* The LCD driver is inside the sketch. **No new Arduino libraries to install** (only ESP32Servo, as before).
  If the LCD is not plugged in, the sketch simply keeps running.

**Power: a power bank (no battery to wire)**

```
power bank (USB-A out) -> USB cable with an ON/OFF switch in the RED wire -> ESP32 USB-C port
ESP32 VIN pin -> red 5 V rail -> servo red wire          (same as your original wiring)
```

1. Pick a power bank with a **5 V 2 A (or 2.1 A)** output on a normal USB-A port, 5,000-10,000 mAh. Avoid tiny 1 A "lipstick" banks: the servo needs a surge of current when the cover moves.
2. **ON/OFF switch:** take a spare USB cable (USB-A on one end, the plug your ESP32 needs on the other). Cut **only the red wire**, strip both ends and solder them to the switch (middle pin + one outer pin). Never cut the black wire. Use a switch rated **3 A or more** (rocker or toggle). Or buy a ready-made "USB cable with on/off switch". Test with a multimeter: about 5 V between red and black with the switch on, 0 V off.
3. **Test it:** connect the whole rack and open and close the cover about ten times. If the ESP32 resets or the LCD blanks when the servo moves, use a shorter / thicker cable or a stronger power bank, and add a 1000 uF capacitor across the 5 V rail and ground near the servo.
4. Some cheap power banks switch themselves off when the load is small. Run the rack for an hour or two before the demo. Charge the power bank fully first.
5. **Battery sensing is off** (`BATTERY_SENSE_ENABLED 0` in the sketch), so pin VP is ignored. The website shows "USB power (no battery)" and the LCD shows `USB`.

**If you build on the expansion board** (`wiring/Esp32FullWiring_ExpansionBoard`), the board has its own power parts, so wire it this way:

1. **Power in:** plug the switched USB cable into the USB-C port marked **USB5V** on the expansion board (not into the ESP32's own USB port, and not into the DC jack). Do not plug USB cables into both ports at the same time. To upload code, switch the power bank off and use the ESP32's own USB port.
2. **DC jack:** it is marked 6.5-16 V, so a 5 V power bank cannot use it. Leave it empty.
3. **JUMP jumper:** the yellow jumper chooses the voltage of every **V** pin. Move it to the **5V** side (so it covers the V and 5V pins). The LCD needs 5 V. It ships on 3.3V.
4. **Red 5 V rail:** take it from the **5V pin of the small 5V / 3.3V / GND power header** (it replaces the old wire from the VIN pin; the servo's red wire still hangs off this rail).
5. **LCD:** bare 16-pin module, follow `wiring/Esp32FullWiring_ExpansionBoard_LCD1602_WithPot`. Signal wires go to the **S** pins. The last LCD pin (GND, also called VSS) goes to the GND rail. Solder a header on the LCD pins: loose jumper wires in unsoldered holes leave the LCD showing a row of blocks.
6. **S / V / G rows:** each GPIO has three pins. **S** (outermost) is the signal, **V** the voltage from the jumper, **G** ground. All the wires in the diagram use the S pins.
7. Test as before: open and close the cover about ten times. The shield passes the whole supply through its own diode and traces, so if the ESP32 resets when the servo moves, use a stronger power bank or feed the servo from a second USB cable and join the grounds.

**Moving the rack to another Wi-Fi (a consumer takes it home)**

1. Setup mode opens by itself when the rack cannot join Wi-Fi at power-on, or after 2 minutes offline. Or hold **BOOT** for 3 seconds.
   The LCD shows `SETUP MODE` and `192.168.4.1` and the red LED blinks.
2. On a phone, join the open network **DryingRack-Setup**. The setup page opens (or go to `192.168.4.1`).
3. Pick the home Wi-Fi, type its password, press **Save and restart**.

The page only asks for the Wi-Fi. The **server URL and API key are never shown and cannot be changed from this page**, so a consumer
cannot break the connection by typing the wrong thing, and nobody on the network can read the key. (A brand-new rack with no server or key
saved yet asks for them once, so the installer can finish first-time setup from a phone.)
To let the installer change the server or key later without re-uploading, add `#define INSTALLER_PIN "your-pin"` to `secrets.h`.
A link "Installer settings" then appears and asks for the PIN. Without a PIN, that page is off.
If the website is only on your own computer, a rack at home cannot reach it: use PythonAnywhere (or another online host).

**Website additions**

* **Landing page** at `/` (public). The dashboard is now at **/dashboard/** (log in first).
* **Two user roles, two dashboards**
  * **Admin** (you, the seller): the **Admin console** with all racks, owners, pairing codes, API keys, `secrets.h`, add / edit / delete racks, and the **Users** page.
  * **Consumer** (the buyer): a simple home screen showing the status of their own rack, with Open / Close. They never see API keys, server URL or settings.
  * Superusers (made with `createsuperuser`) are always admins. Everyone who uses **Sign up** is a consumer.
* **Selling a rack**
  1. Admin: **Add device**, put the API key and server URL in the ESP32 (or via the installer PIN page).
  2. Admin: open the rack > Device Settings > **Customer pairing** and write the code (like `K7QM-4XD9`) on the box.
  3. Buyer: opens the website, **Sign up**, **Link my device**, types the code. The rack now shows only in their account.
  4. Buyer only changes Wi-Fi through the rack's `DryingRack-Setup` hotspot (`192.168.4.1`).
  5. Admin can **Unlink from owner** so a new buyer can use the same code.
  * Admins can still add accounts by hand on the **Users** page, and can link a rack to a user from **Users > Edit**.
* The device page shows **Power: USB power (no battery)**. (In a battery build with `BATTERY_SENSE_ENABLED 1`, it shows the charge, and the activity log warns under 20 %.)

**Latest website additions (Dec 12)**

* **Login / Sign up / Reset password pop up** over the landing page (the page stays visible, dimmed, behind it). Close with the X, Esc or a click outside.
* **Forgot password?** needs no email. The buyer types their username, the **pairing code from the box** and a new password. Admin accounts and buyers with no linked rack must ask the admin (Users > Edit > new password).
* **Login limit:** 5 wrong tries lock that username on that connection for 15 minutes (reset form too). It is kept in memory, so restarting / reloading the site clears it. Django's own `/admin/` page is not covered.
* **Show / Hide** button on every password box.
* **Account settings** (side menu): anyone can change their own username and password (current password required).
* **Users > Edit (admin):** rename a user, set a new password, change the role, turn the account off (it can't log in, nothing is deleted), unlink a rack, or **add a rack by typing a pairing code** (an existing one, or your own 8 letters / numbers such as `RAIN-2026`; a new code creates a new rack for that user). Pick codes that are hard to guess.
* **Deleting a buyer no longer deletes their rack.** The rack becomes unlinked and its pairing code works again.
* **Home page** link in the side menu and on the DRYING RACK title.
* **Add to Home screen (PWA):** on the live `https://` site, Android Chrome: menu > Add to Home screen / Install app. iPhone Safari: Share > Add to Home Screen. It opens the dashboard full screen. It still needs internet. (On a local `http://192.168...` test address you may only get a shortcut.)

## Guides (in the `docs` folder)

* `docs/Drying_Rack_Website_Walkthrough.pdf` - the whole website, page by page, with screenshots.
* `docs/Drying_Rack_Clickable_Walkthrough.html` - the same website as a clickable tour (admin tour and consumer tour). Open it in any browser.
* `docs/Drying_Rack_ESP32_Hotspot_Walkthrough.html` - clickable tour of the ESP32 setup hotspot: a consumer changing Wi-Fi, and an admin changing the server URL and API key with the installer PIN.
* `wiring/Esp32FullWiring.svg` / `.png` - the full wiring diagram (your old wiring + the add-ons, power bank powered).
* `wiring/Esp32FullWiring_ExpansionBoard_LCD1602_WithPot.svg` / `.png` - the current wiring: expansion board + bare 1602 LCD with a 10k contrast pot. `..._NoPot` is the same with a 1k resistor from V0 to GND instead of the pot. The older `Esp32FullWiring_ExpansionBoard` files show an old I2C LCD + 7-segment version that is no longer used.

## 1. Run it on your computer first

```bash
python -m venv venv
venv\Scripts\activate          # Windows   (Mac/Linux: source venv/bin/activate)
pip install -r requirements.txt
python manage.py makemigrations devices
python manage.py migrate
python manage.py createsuperuser
python manage.py runserver 0.0.0.0:8000
```

**Already running an older copy?** After copying the new files over, run `python manage.py migrate`
once (adds the battery columns and the roles table). On PythonAnywhere also press **Reload** on the Web tab.
Run the automatic checks any time with `python manage.py test`.

Open http://127.0.0.1:8000 (landing page), press **Log in**, then **Add device**, and copy its API key.

## 2. ESP32

1. Open `arduino/drying_rack_bare_lcd_pot/drying_rack_bare_lcd_pot.ino` in the Arduino IDE (or the Arduino Cloud Editor). To check only the LCD wiring first, use `arduino/lcd_retry_test/lcd_retry_test.ino`.
2. Install the **ESP32Servo** library, select your ESP32 board, upload, open Serial Monitor (115200).
3. `secrets.h` is **optional** (first-time defaults only). Copy `secrets.example.h` to `secrets.h` if you want it.
4. The device card on the website turns **Online** and shows live readings.

### Changing Wi-Fi or server later (no Arduino IDE, no computer)

The ESP32 stores its Wi-Fi, server URL and API key in its own memory.

* If it cannot join Wi-Fi at boot (new house), it starts a Wi-Fi network called **DryingRack-Setup**.
  Also: offline for 2 minutes, or hold the **BOOT** button for 3 seconds.
* Connect your phone to **DryingRack-Setup**. The setup page opens by itself (or go to `192.168.4.1`).
* Pick the Wi-Fi, type its password, set the server:
  * **PythonAnywhere:** type your username, press *Use PythonAnywhere*.
  * **Local computer:** type the PC's IP, press *Use local computer* (PC and ESP32 on the same Wi-Fi).
* Paste the device **API key** from the website you are using (the local site and the
  PythonAnywhere site have different keys). Leave blank to keep the saved one.
* Press **Save and restart**. The ESP32 reboots and joins the new Wi-Fi.

### Putting the website online (PythonAnywhere)

1. Upload the project, make a virtualenv and `pip install -r requirements.txt`.
2. In the Web tab's WSGI file set the environment variables `DEBUG=0`, `SECRET_KEY` (your own long random text), `ALLOWED_HOSTS=YOURUSERNAME.pythonanywhere.com` and `CSRF_TRUSTED_ORIGINS=https://YOURUSERNAME.pythonanywhere.com`.
3. Run `python manage.py migrate`, `python manage.py createsuperuser` and `python manage.py collectstatic`.
4. In the Web tab add a **Static files** entry: URL `/static/` to the project's `staticfiles` folder. Press **Reload**.
5. After every update: copy the new files, run `migrate` and `collectstatic`, press **Reload**.

## 3. Put it on GitHub (no Git needed)

1. On github.com click **+ > New repository**, name it, create it.
2. Click **Add file > Upload files** and drag in the contents of this folder
   (up to 100 files per upload; repeat if needed).
3. Click **Commit changes**.
4. Check that `secrets.h`, `db.sqlite3` and the `venv` folder are **not** in the repo.

Never upload `arduino/drying_rack_bare_lcd_pot/secrets.h`: it holds your Wi-Fi password
and device API key. Use `secrets.example.h` as the template instead.
