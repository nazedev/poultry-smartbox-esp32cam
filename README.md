# POULTRY SMARTBOX — ESP32-CAM Firmware

Firmware **ESP32-CAM (AI-Thinker OV2640)** untuk pemantauan visual kandang ayam secara nirkabel. Modul ini menyediakan *MJPEG live stream* (port `81`), *snapshot JPEG* (`/foto`), kontrol lampu flash otomatis (timer 3 detik), sinkronisasi registrasi otomatis ke **ESP32 Utama** via mDNS, serta konfigurasi Wi-Fi persisten melalui NVS (`Preferences`) dan perintah Serial.

> [!NOTE]
> Repositori ini merupakan bagian dari ekosistem **POULTRY SMARTBOX**:
> - **ESP32 Utama (`poultry-smartbox-esp32`)** — Akuisisi sensor, Edge AI, OLED, alarm, dan Web Telemetry API.
> - **ESP32-CAM (`poultry-smartbox-esp32cam`)** — Live MJPEG stream, snapshot JPEG, dan kontrol lampu flash.
> - **AI & Dashboard (`poultry-smartbox-ai-dashboard`)** — Dashboard Streamlit, pelatihan model ML, integrasi LLM, dan notifikasi Telegram.

---

## Fitur Utama

- **Dual HTTP Server:** Web server utama pada port `80` untuk snapshot (`/foto`), status JSON (`/status`), kontrol lampu (`/lampu/nyala`, `/lampu/mati`), dan konfigurasi Wi-Fi (`/wifi`), serta server stream khusus pada port `81` (`/stream`) menggunakan `esp_http_server`.
- **Thread-Safe Camera Access:** Pengambilan frame kamera dilindungi oleh FreeRTOS mutex (`camMutex`) dengan jeda 90 ms antar-frame pada stream agar permintaan snapshot `/foto` tetap responsif tanpa tabrakan.
- **Auto-Discovery & Registrasi Otomatis:** Menggunakan mDNS (`poultry-cam.local`) dan secara otomatis mencari `poultry-esp.local` (atau gateway `192.168.8.1`) untuk mendaftarkan IP kamera ke endpoint `/cam_register` milik ESP32 Utama.
- **Dual-Mode Wi-Fi & Penyimpanan NVS:** Berjalan pada mode `WIFI_AP_STA` dengan Access Point bawaan `SMARTBOX-TEST` (`192.168.4.1`) untuk setup awal, serta mendukung IP statis otomatis `192.168.8.2` saat terhubung ke AP `Poultry-Smartbox`.
- **Konfigurasi Kamera Teroptimasi:** Menggunakan `FRAMESIZE_QVGA` (320x240), `PIXFORMAT_JPEG`, kualitas JPEG `15`, dan alokasi buffer di DRAM (`CAMERA_FB_IN_DRAM`, `fb_count = 1`) untuk stabilitas tinggi.

---

## Struktur Repositori

```text
poultry-smartbox-esp32cam/
├── arduino_ide/
│   └── poultry_cam_stage3_arduino.ino
├── platformio/
│   ├── src/
│   │   └── main.cpp
│   └── platformio.ini
├── .gitignore
└── README.md
```

---

## Konfigurasi Pin Hardware (AI-Thinker ESP32-CAM)

| Fungsi | Pin ESP32-CAM | Keterangan |
| :--- | :--- | :--- |
| **Flash LED** | `GPIO 4` | LED flash onboard (aktif `HIGH`) |
| **Kamera XCLK / PCLK** | `GPIO 0` / `GPIO 22` | Clock kamera OV2640 (`20 MHz`) |
| **Kamera SCCB (I2C)** | `GPIO 26` (SDA), `GPIO 27` (SCL) | Antarmuka kontrol sensor OV2640 |
| **Kamera VSYNC / HREF** | `GPIO 25` / `GPIO 23` | Sinkronisasi frame |
| **Kamera Data (`D0`–`D7`)** | `GPIO 5, 18, 19, 21, 36, 39, 34, 35` | Bus data paralel 8-bit |
| **Kamera PWDN** | `GPIO 32` | Power down (`RESET` tidak digunakan / `-1`) |

> [!WARNING]
> Board ESP32-CAM tidak memiliki port USB-to-Serial bawaan. Gunakan modul **USB-to-TTL (FTDI)** atau **ESP32-CAM-MB**, dan pastikan pin **`GPIO 0` terhubung ke `GND`** saat proses *flashing* berlangsung, lalu lepas jumper tersebut sebelum menekan tombol **RST**.

---

## Konfigurasi Wi-Fi

> [!IMPORTANT]
> Sebelum melakukan kompilasi, ubah kredensial Wi-Fi bawaan pada [`main.cpp`](platformio/src/main.cpp) atau [`poultry_cam_stage3_arduino.ino`](arduino_ide/poultry_cam_stage3_arduino.ino) agar berada dalam jaringan yang sama dengan ESP32 Utama:
> ```cpp
> #define DEFAULT_STA_SSID "YOUR_WIFI_SSID"
> #define DEFAULT_STA_PASS "YOUR_WIFI_PASSWORD"
> ```
> Kredensial juga dapat diubah kapan saja tanpa *re-flash* melalui portal web AP `SMARTBOX-TEST` (`http://192.168.4.1`) atau perintah Serial `SET_WIFI`.

---

## Cara Build & Upload

### Opsi A: PlatformIO (Direkomendasikan)

1. Buka folder [`platformio/`](platformio/) di **VS Code** dengan ekstensi PlatformIO IDE, atau jalankan melalui CLI:
   ```bash
   cd platformio
   pio run --target upload
   pio device monitor -b 115200
   ```
2. Konfigurasi board menggunakan `board = esp32cam` dengan framework Arduino ([`platformio.ini`](platformio/platformio.ini)).

### Opsi B: Arduino IDE

1. Buka [`arduino_ide/poultry_cam_stage3_arduino.ino`](arduino_ide/poultry_cam_stage3_arduino.ino).
2. Pilih board **AI Thinker ESP32-CAM** pada menu *Tools > Board > esp32*.
3. Atur Baud Rate Serial Monitor ke `115200`, hubungkan `GPIO 0` ke `GND`, lalu klik **Upload**.

---

## Referensi API & Komunikasi

Kamera dapat diakses melalui IP lokal LAN, `http://poultry-cam.local`, atau `http://192.168.4.1` (mode AP).

| Method | Port | Endpoint | Deskripsi |
| :--- | :--- | :--- | :--- |
| `GET` | `80` | `/` | Halaman utama web kamera & form pengaturan Wi-Fi (khusus klien AP) |
| `GET` | `80` | `/status` | Status inisialisasi kamera, jaringan Wi-Fi, RSSI, dan uptime (JSON) |
| `GET` | `80` | `/foto` | Mengambil satu *snapshot* gambar berformat `image/jpeg` |
| `GET` | `80` | `/stream` | Redirect `302` menuju `http://<host>:81/stream` |
| `GET` | `81` | `/stream` | *Live MJPEG video stream* (`multipart/x-mixed-replace`) |
| `POST` | `80` | `/lampu/nyala` | Menyalakan LED flash selama **3 detik** lalu mati otomatis |
| `POST` | `80` | `/lampu/mati` | Mematikan LED flash secara langsung |
| `POST` | `80` | `/wifi` | Menyimpan SSID & password baru ke NVS (hanya dari AP `SMARTBOX-TEST`) |

### Contoh Request & Response

#### 1. `GET /status`

```bash
curl -s http://poultry-cam.local/status
```

```json
{
  "camera_initialized": true,
  "camera_init_code": 0,
  "snapshot_path": "/foto",
  "stream_port": 81,
  "stream_path": "/stream",
  "ap_ip": "192.168.4.1",
  "sta_connected": true,
  "sta_ip": "192.168.1.50",
  "rssi": -54,
  "uptime_ms": 84210
}
```

#### 2. `GET /foto`

```bash
curl -s http://poultry-cam.local/foto --output snapshot.jpg
```

Mengembalikan respons HTTP `200 OK` dengan `Content-Type: image/jpeg` atau `503 Service Unavailable` (`CAM_INIT_FAIL`, `CAM_BUSY`, atau `JPEG_FAIL`) jika sensor gagal mengambil frame.

#### 3. `POST /lampu/nyala` & `POST /lampu/mati`

```bash
curl -X POST http://poultry-cam.local/lampu/nyala
```

Mengembalikan HTTP `303 See Other` dengan header `Location: /`. Lampu flash pada `GPIO 4` akan menyala selama `3000 ms` menggunakan `esp_timer` lalu padam otomatis.

#### 4. Perintah Serial (115200 baud)

Perangkat mendukung perintah konfigurasi dan diagnostik langsung melalui Serial Monitor:

| Perintah | Deskripsi | Contoh Input |
| :--- | :--- | :--- |
| `STATUS` | Mencetak status JSON kamera & jaringan saat ini | `STATUS` |
| `SET_WIFI:<ssid>,<pass>` | Menyimpan kredensial Wi-Fi ke NVS dan langsung menyambung | `SET_WIFI:MyHotspot,Secret123` |
| `CLEAR_WIFI` | Menghapus kredensial Wi-Fi tersimpan dari NVS dan memutus koneksi | `CLEAR_WIFI` |

Contoh respons `SET_WIFI`:

```json
{"cmd":"SET_WIFI","status":"connecting"}
```

Contoh respons `CLEAR_WIFI`:

```json
{"cmd":"CLEAR_WIFI","status":"ok"}
```

> [!TIP]
> Jika mengakses halaman web kamera melalui Access Point `SMARTBOX-TEST` (`http://192.168.4.1`), form pengaturan Wi-Fi akan muncul otomatis di halaman utama untuk menyambungkan kamera ke router atau ke AP `Poultry-Smartbox` milik ESP32 Utama.

> [!CAUTION]
> Gunakan catu daya **5V minimal 1A–2A** yang stabil pada pin `5V` dan `GND` ESP32-CAM. Tegangan yang kurang stabil saat modul Wi-Fi dan flash LED aktif bersamaan sering menyebabkan *brownout reset* atau error `CAM_INIT_FAIL`.
