#include <Wire.h>
#include <RTClib.h>

const int TAHUN = 2026;
const int BULAN = 11;
const int TANGGAL = 29;
const int JAM = 15;
const int MENIT = 24;
const int DETIK = 0;

const int PIN_TOMBOL = 4;

RTC_DS3231 rtc;
bool sudahDiset = false;

void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);
  pinMode(PIN_TOMBOL, INPUT_PULLUP);

  if (!rtc.begin()) {
    Serial.println("RTC tidak terdeteksi!");
    while (true) delay(1000);
  }

  Serial.println("Siap. Tekan push button tepat saat jam asli sama dengan:");
  Serial.printf("%04d-%02d-%02d %02d:%02d:%02d\n", TAHUN, BULAN, TANGGAL, JAM, MENIT, DETIK);
}

void loop() {
  if (!sudahDiset && digitalRead(PIN_TOMBOL) == LOW) {
    rtc.adjust(DateTime(TAHUN, BULAN, TANGGAL, JAM, MENIT, DETIK));
    sudahDiset = true;
    Serial.println("RTC sudah diset.");
  }

  if (sudahDiset) {
    DateTime t = rtc.now();
    Serial.printf("RTC sekarang: %04d-%02d-%02d %02d:%02d:%02d\n",
                  t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second());
    delay(1000);
  }
}