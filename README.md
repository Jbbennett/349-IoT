# Solar tracker: STM32 + ESP32

The STM32F401RE runs the local light-sensor and servo tracking loop in
`ReactiveOriantationAdjuster.s`. The ESP32-WROOM-32 runs the ESP-IDF C
application in `main/`: it receives telemetry over UART, joins the local
Wi-Fi network, and forwards telemetry to Netlify over HTTPS. Netlify hosts the
dashboard; the ESP32 does not serve a webpage. MQTT publishing is optional.
The dashboard's HTML, CSS, and JavaScript are separate files in
`netlify/site/`.

These are two different microcontrollers and require two build/flash steps:
Keil µVision builds and flashes the STM32; ESP-IDF builds and flashes the
ESP32. They can live in one folder/repository, but cannot be built as one Keil
target. The Netlify dashboard is available at your deployed site's URL.

## What the dashboard shows

- The four raw ADC readings, in R4/PA4, R5/PA6, R6/PA7, R7/PB0 order
  (0-4095), with each value shown as a percentage of the ADC range, plus the
  mean and max-to-min channel spread. These are raw sensor counts, not
  calibrated lux values.
- A live sensor-response map that shows the relative ADC balance across the
  four quadrants and highlights the strongest response. Its marker is not a
  calibrated light direction.
- Elevation and azimuth **commanded-angle estimates**. The STM32 reports each
  servo command as 0-1000, which the page scales to 0-180 degrees. SG90 servos
  do not report their actual shaft angle; actual feedback requires additional
  position sensors and calibration.
- A rolling one-minute graph of the sensor readings, sample count, ESP32
  uptime, and telemetry freshness.

## Wiring

| STM32F401RE | ESP32-WROOM-32 | Purpose |
| --- | --- | --- |
| USART1 TX, PB6 (AF7) | GPIO16 / UART2 RX | STM32 telemetry |
| GND | GND | Common signal ground |

UART is **115200 baud, 8 data bits, no parity, 1 stop bit**, 3.3 V logic.
ESP32 UART TX (GPIO17) is unused for this telemetry-only setup. Verify PB6 is
available on your board and not used by another peripheral.

Connect both SG90 signal wires to the STM32 TIM2 outputs (PA0/CH1 and
PA1/CH2). Power the servos from a suitable separate 5 V supply; connect its
ground to both controller grounds. Do not power the servos from an MCU GPIO or
the ESP32 3.3 V pin.

Connect the photoresistor divider outputs as follows: R4 to PA4, R5 to PA6,
R6 to PA7, and R7 to PB0. These pins use ADC1 channels 4, 6, 7, and 8.
Telemetry reports the four readings in that same order. Keep each analog input
biased by its divider; an unplugged input will float.

The assembly uses the STM32's default 16 MHz HSI clock, TIM2 prescaler 15 and
ARR 19999 to produce 50 Hz PWM, with 1.0-2.0 ms pulses as a conservative
starting range for SG90 servos. Servo travel and pulse endpoints vary between
SG90 clones. Test with the mechanism unloaded, and adjust/calibrate endpoints
if needed to avoid driving the linkage into its stops.

## STM32 firmware: Keil µVision

The assembly source uses Keil/ARMASM syntax. This workspace does not currently
contain a Keil `.uvprojx` project file. In µVision, create a project for
**STM32F401RETx / Cortex-M4**, select the STM32F4 device pack and its startup
files, then add `ReactiveOriantationAdjuster.s` to the project. Select an
ARMASM-compatible toolchain (typically ARM Compiler 5 for this source) and
build. The startup file must initialize the stack and call `SystemInit` before
`__main`; leave the system clock at the default 16 MHz HSI because the UART
baud and timer prescaler in this assembly assume it.

In µVision, connect the Nucleo/ST-LINK, choose the ST-LINK debug adapter, then
use **Download** to program the STM32. Verify the build targets the
STM32F401RE and that PA0/PA1/PA4/PA6/PA7/PB0 and PB6 match your wiring.

The assembly sends one telemetry line after each tracking update:

```text
<PA4>,<PA6>,<PA7>,<PB0>,<elevation_position>,<azimuth_position>\n
```

The first four fields are ADC counts (R4/PA4, R5/PA6, R6/PA7, R7/PB0;
0-4095); the last two are servo command counts (0-1000). Example:

```text
1234,1200,1150,1180,500,620
```

## ESP32 firmware: ESP-IDF

For the ESP-IDF 5.4.2 installation on this Mac, activate the environment in
each new terminal:

```sh
source "$HOME/.espressif/tools/activate_idf_v5.4.2.sh"
```

From this project directory, configure and build:

```sh
idf.py set-target esp32
idf.py menuconfig
```

In **Solar Tracker IoT**, set the Wi-Fi SSID and password, the Netlify
telemetry endpoint, and the same telemetry secret configured on Netlify. MQTT
settings are optional. Then:

```sh
idf.py build
idf.py -p PORT flash monitor
```

Replace `PORT` with the ESP32 serial port. Once connected to Wi-Fi, the ESP32
forwards each telemetry sample to Netlify. Open your deployed Netlify site to
view the dashboard; it polls the Netlify telemetry API four times per second.

If MQTT is configured, telemetry is also published to the configured topic as
JSON, including sensor readings, estimated servo angles, sample count, uptime,
and data freshness. This MQTT client does not configure TLS; use a trusted
local broker or add TLS before connecting to an untrusted network.

### Testing without the STM32

In `idf.py menuconfig`, enable **Solar Tracker IoT → Generate synthetic
telemetry (no STM32 required)**, then build and flash the ESP32 as usual. The
ESP32 generates changing sample values four times per second and sends them
through the normal Netlify/MQTT publishing path. The STM32 UART receiver is
disabled, and the dashboard header labels the readings **SIMULATED TEST DATA**.
Wi-Fi, the Netlify endpoint, and the matching Netlify secret are still
required.

Disable the test option and rebuild/reflash before returning to normal
STM32-driven operation.

## System startup

1. Flash the STM32 using Keil.
2. Flash the ESP32 using ESP-IDF.
3. Power both boards and the separate servo supply; connect grounds together.
4. Open the deployed Netlify site to view telemetry forwarded by the ESP32.

## Netlify dashboard

The ESP32 publishes telemetry to the Netlify site. Netlify Functions store
the latest reading using Netlify Blobs, and the webpage reads it through the
site's API endpoint.

1. Create or link a Netlify site for this repository.
2. In Netlify environment variables, set `SOLAR_NETLIFY_SECRET` to a strong
   secret.
3. In ESP-IDF `menuconfig`, set the same secret under
   **Solar Tracker IoT → Netlify telemetry secret**.
4. Set **Solar Tracker IoT → Netlify telemetry endpoint** to:

   ```text
   https://YOUR-SITE.netlify.app/.netlify/functions/telemetry
   ```

Install dependencies and preview locally:

```sh
npm install
npx netlify dev
```

Deploy the dashboard:

```sh
npx netlify deploy --prod
```

The dashboard requests `/api/status` four times per second. The ESP32 can
publish up to four signed HTTPS `POST` requests per second; a one-item queue
keeps UART reception responsive and replaces queued readings with the latest
sample if network requests fall behind. New dashboard values still depend on
how often the STM32 supplies UART samples. The ESP32 payload is JSON, and its
`Authorization: Bearer <secret>` header prevents unauthorized telemetry
updates. The website itself remains publicly readable.
