## SAMSUDIN BATCH 8: STAGE 3
### Team: Vortex E
### Ketua: Celine Nafisa Setiawan
### Anggota:
1. Regina Gunadi
2. Husainah Syamsiah
3. Syakira Aqilah Amru
#### Mahasiswa - Universitas Indonesia

# MedBok Firmware (`medbok-sketch`)

Embedded ESP32 firmware for **MedBok**, a smart medication box with on-device adaptive reminders, developed by **Team Vortex E (Universitas Indonesia)** for Samsung Innovation Campus Batch 8.

## Overview
`medbok-sketch` controls the hardware and scheduling logic of the MedBok prototype. Using a DS3231 RTC module as its single source of truth for time, three KY-024 magnetic Hall-effect sensors for compartment detection, an SSD1306 OLED display, a buzzer, status LEDs, and dual confirmation inputs (physical push button + Blynk app), the firmware tracks daily medication adherence (`pagi`, `siang`, `malam`) and adapts pre-alarm reminders to the user's habits.

## Key Features
- **3-Compartment Magnetic Sensing (KY-024):** Detects when the morning (`08:00`), afternoon (`12:00`), or evening (`18:00`) compartments are opened or closed, toggling per-compartment indicator LEDs and silencing active alarms when the scheduled compartment is opened.
- **RTC-Driven Scheduling (DS3231):** Calculates active doses, remaining time, confirmation delays, and missed-dose deadlines accurately across device restarts.
- **Expressive OLED Feedback (SSD1306 / U8g2):** Displays dynamic animations and status messages across adherence phases (`LAMA`, `SEBELUM`, `MENUNGGU`, `MARAH`, `SENANG`), refill mode, and low-stock alerts.
- **Dual Dose Confirmation:** Supports manual confirmation via a physical push button (validated only when the matching compartment is open and the dose window is active) as well as remote confirmation via the **Blynk** mobile app, automatically decrementing pill stock.
- **Adaptive Pre-Alarm Buzzer (On-Device ML Integration):** Adjusts early warning reminders based on predicted adherence profiles—1 pre-alert (`10 min` prior) for `tepat_waktu`, 2 pre-alerts (`20` & `10 min` prior) for `terlambat`, and 3 pre-alerts (`30`, `20`, & `10 min` prior) for `terlewat`—alongside snooze-enabled main alarms.
- **IoT Telemetry (MQTT & Blynk):** Publishes compartment events, confirmations, stock updates, and device status over Wi-Fi via MQTT while syncing confirmation states with Blynk.
