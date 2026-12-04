// MedBok (Medical Bobok) - Vortex E - Universitas Indonesia
// Versi hardware asli: Wi-Fi + MQTT (log ke dashboard) + Blynk (konfirmasi dari app)
//
// Library: Blynk (Volodymyr Shymanskyy), PubSubClient, U8g2, RTClib

#include "secrets.h"
#define BLYNK_PRINT Serial      // optional: tampilkan status Blynk di Serial
#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <RTClib.h>
#include <Preferences.h>

#define SET_WAKTU_SEKARANG
// #define TES_SET_WAKTU // untuk testing
#define MODE_SENSOR

// ===================== MQTT =====================
const char* MQTT_HOST = "broker.emqx.io";   // HiveMQ diblokir di jaringan kami
const int   MQTT_PORT = 1883;
#define T_STATUS "vortexe-ui-2026/medbok/status"
#define T_EVENT  "vortexe-ui-2026/medbok/event"

WiFiClient espClient;
PubSubClient mqtt(espClient);
unsigned long tMqttRetry = 0;
unsigned long tBlynkRetry = 0;
unsigned long seqEvent = 0;

// Antrian event: kalau Wi-Fi/MQTT putus, event ditahan lalu dikirim saat tersambung lagi
const int ANTRIAN_MAKS = 30;
const int PANJANG_EVENT = 144;
char antrian[ANTRIAN_MAKS][PANJANG_EVENT];
int qHead = 0, qCount = 0;

// ===================== PIN & KONSTANTA =====================
const int LEVEL_TERBUKA = HIGH;

const int PIN_TOMBOL = 4; // konfirmasi udah minum obat
const int PIN_BUZZER = 25; // buzzer alarm

const int JUMLAH_RUANG = 3; // Pagi, siang, malam
const int JUMLAH_SUB   = 5; // 5 Ruangan Jenis Obat gitu

const int PIN_BUKA[JUMLAH_RUANG] = {33, 34, 35};   // pagi, siang, malam
const int PIN_LED[JUMLAH_RUANG]  = {27, 32, 5};

bool terbuka[JUMLAH_RUANG]        = {false, false, false};
bool bukaSebelumnya[JUMLAH_RUANG] = {HIGH, HIGH, HIGH};
bool tombolSebelumnya = false;

// debounce sensor KY-024
const unsigned long DEBOUNCE_MS = 50;
bool bacaMentah[JUMLAH_RUANG] = {false, false, false};
unsigned long tUbahMentah[JUMLAH_RUANG] = {0, 0, 0};

// [HARDCODED]
int pil[JUMLAH_RUANG][JUMLAH_SUB] = {
  {50, 50, 0, 0, 0},   // Pagi
  {50,  50, 0, 0, 0},   // Siang
  {50,  50, 50, 50, 50}    // Malam
};

const char* namaRuang[JUMLAH_RUANG] = {"Pagi", "Siang", "Malam"};
const char* namaMqtt[JUMLAH_RUANG]  = {"pagi", "siang", "malam"};   // nama ruang untuk MQTT (huruf kecil)

// Jadwal obat di pagi, siang, malam (08.00, 12.00, 18.00) - samakan dengan SCHEDULE di dashboard
int jadwalJam[JUMLAH_RUANG] = {8, 12, 18};
int jadwalMenit[JUMLAH_RUANG] = {0, 0, 0};

bool rtcOk = false;
bool oledOk= false;

const long DETIK_SEHARI = 86400L;
const long DETIK_SEBELUM = 5L * 60; // 5 menit sebelum jadwal
const long DETIK_TUNGGU = 10L * 60; // lewat 10 menit --> MARAH
const long DETIK_ULANG = 10L * 60; // snooze per 10 menit
const long DETIK_BATAS_TELAT = 2L * 3600;
const unsigned long ALARM_MAKS_MS = 120000UL;

bool alarmAktif = false;
int tanggalAlarm[JUMLAH_RUANG] = {-1, -1, -1};
int tanggalSelesai[JUMLAH_RUANG] = {-1, -1, -1};
int tanggalDue[JUMLAH_RUANG] = {-1, -1, -1};      // kapan schedule_due terakhir dikirim
int alarmKe[JUMLAH_RUANG] = {-1, -1, -1};
unsigned long alarmMulaiMs = 0;

RTC_DS3231 rtc;
Preferences pref;
U8G2_SSD1306_128X64_NONAME_F_HW_I2C display(U8G2_R0, U8X8_PIN_NONE, 22, 21);

// [HARDCODED - CELINE]
bool isiObat = false;
bool stokMenipis[JUMLAH_RUANG] = {false, false, false};

enum Fase { LAMA, SEBELUM, MENUNGGU, MARAH, SENANG };
Fase fase = LAMA;

unsigned long waktuSenang = 0;
const int MATA_Y = 22;

// Fungsi untuk gambar mata (normal)
void gambarMata(int cx, int cy, int geserX, bool kedip) {
  if (kedip) {
    display.drawHLine(cx - 17, cy, 35); // mata tertutup
  } else {
    display.drawCircle(cx, cy, 17); // bola mata
    display.drawCircle(cx, cy, 16); // tebalkan garis tepi
    display.drawDisc(cx + geserX, cy, 7); // pupil
  }
}

// Fungsi gambar mata senang
void gambarMataTawa(int cx, int cy, int s) {
  for (int r = 12; r <= 14; r++) {
    display.drawCircle(cx, cy + 6, r, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
  }
}

// Fungsi gambar kelopak mata ngamuk
void gambarKelopakMarah(int cx, int cy, int s) {
  int ox = cx - s * 16, oy = cy - 10; // ujung luar (lebih tinggi)
  int ix = cx + s * 18, iy = cy + 3; // ujung dalam (lebih rendah)

  display.setDrawColor(0); // hapus bagian atas mata
  display.drawTriangle(ox, oy, ix, iy, ix, cy - 22);
  display.drawTriangle(ox, oy, ix, cy - 22, ox, cy - 22);

  display.setDrawColor(1); // garis kelopak tebal
  display.drawLine(ox, oy,     ix, iy);
  display.drawLine(ox, oy - 1, ix, iy - 1);
  display.drawLine(ox, oy + 1, ix, iy + 1);
}

// Fungsi gambar mulut
// 0 senyum tipis | 1 "o" | 2 senyum lebar | 3 cemberut | 4 tertawa
void gambarMulut(int jenis, int dx, int dy) {
  int x = 64 + dx;
  switch (jenis) {
    case 0:
      display.drawCircle(x, 41 + dy, 6, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      display.drawCircle(x, 41 + dy, 5, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
    case 1:
      display.drawCircle(x, 45 + dy, 3, U8G2_DRAW_ALL);
      break;
    case 2:
      display.drawDisc(x, 41 + dy, 7, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
    case 3:
      display.drawCircle(x, 49 + dy, 6, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
      display.drawCircle(x, 49 + dy, 5, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
      break;
    case 4:
      display.drawDisc(x, 40 + dy, 9, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
  }
}

//Fungsi tampilan state OLED pas lagi isi obat
void tampilIsiObat() {
  display.clearBuffer();
  display.setDrawColor(1);

  display.drawRFrame(44, 20, 40, 26, 4);
  display.drawHLine(44, 28, 40);

  int bob = ((millis() / 400) % 2) * 3;
  display.drawVLine(64, 1 + bob, 10);
  display.drawTriangle(58, 11 + bob, 70, 11 + bob, 64, 17 + bob);

  const char* teks = "Sedang isi obat!";
  display.setFont(u8g2_font_helvB10_tf);
  display.drawStr((128 - display.getStrWidth(teks)) / 2, 62, teks);
  display.sendBuffer();
}

//Cek status apakah ada obat yang menipis (di kompartmen mana)
bool adaStokMenipis() {
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (stokMenipis[i]) return true;
  }
  return false;
}

//Fungsi tampilan state OLED pas stok abis per kompartmen (pagi, siang, malem)
void tampilStokMenipis() {
  int daftar[JUMLAH_RUANG];
  int n = 0;
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (stokMenipis[i]) daftar[n++] = i;
  }
  if (n == 0) return;

  int ruang = daftar[(millis() / 2000) % n];

  display.clearBuffer();
  display.setDrawColor(1);

  display.drawBox(54, 6, 20, 6);
  display.drawRFrame(50, 12, 28, 34, 3);
  display.drawBox(53, 38, 22, 5);

  if ((millis() / 500) % 2 == 0) {
    display.drawBox(94, 14, 5, 18);
    display.drawBox(94, 36, 5, 5);
  }

  char teks[28];
  snprintf(teks, sizeof(teks), "Obat %s menipis!", namaRuang[ruang]);
  display.setFont(u8g2_font_helvB08_tf);
  display.drawStr((128 - display.getStrWidth(teks)) / 2, 62, teks);
  display.sendBuffer();
}

//Nampilin stok ke serial println (buat debugging) - Regina
void cetakStok() {
  for (int r = 0; r < JUMLAH_RUANG; r++) {
    Serial.print(namaRuang[r]);
    Serial.print(": ");
    for (int s = 0; s < JUMLAH_SUB; s++) {
      Serial.print(pil[r][s]);
      if (s < JUMLAH_SUB - 1) Serial.print(", ");
    }
    Serial.println();
  }
  Serial.println();
}

void kurangiPil(int idx) {
  for (int s = 0; s < JUMLAH_SUB; s++) {
    if (pil[idx][s] > 0) pil[idx][s]--;
  }

  Serial.print("Obat ");
  Serial.print(namaRuang[idx]);
  Serial.println(" sudah diminum!");
  cetakStok();
}

long detikHariIni(const DateTime& t) {
  return t.hour() * 3600L + t.minute() * 60L + t.second();
}

long detikJadwal(int i) {
  return jadwalJam[i] * 3600L + jadwalMenit[i] * 60L;
}

int kodeTanggal(const DateTime& t) {
  return t.year() * 10000 + t.month() * 100 + t.day();
}

int cariJadwal(const DateTime& waktu, long &sisa) {
  long sekarang = detikHariIni(waktu);
  int hari = kodeTanggal(waktu);

  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (tanggalSelesai[i] == hari) continue;
    // batas/tenggat dosis setiap jadwal: pagi --> siang, siang --> malam, malam --> akhir hari
    long batas = (i < JUMLAH_RUANG - 1) ? detikJadwal(i + 1) : DETIK_SEHARI;
    if (sekarang >= batas) {
      // tandai dosis terlewat
      tanggalSelesai[i] = hari;
      Serial.print("Dosis ");
      Serial.print(namaRuang[i]);
      Serial.println(" terlewat.");
    }
  }

  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (tanggalSelesai[i] != hari) { // ambil jadwal dosis pertama yg belum selesai
      sisa = detikJadwal(i) - sekarang;
      return i;
    }
  }

  // semua dosis obat sudah selesai/lewat --> jadikan jadwal pagi di besok hari sebagai target berikutnya
  sisa = DETIK_SEHARI - sekarang + detikJadwal(0);
  return 0;
}

void buzzerOn() {
  tone(PIN_BUZZER, 2000);
}

void buzzerOff() {
  noTone(PIN_BUZZER);
}

void cekAlarm(int idx, long sisa, int hari, unsigned long ms) {
  if (sisa <= 0 && (-sisa) < DETIK_BATAS_TELAT) {
    int ke = (int)((-sisa) / DETIK_ULANG); 
    bool belumBunyi = (tanggalAlarm[idx] != hari) || (alarmKe[idx] != ke);

    if (!alarmAktif && belumBunyi) {
      alarmAktif = true;
      alarmMulaiMs = ms;
      tanggalAlarm[idx] = hari;
      alarmKe[idx] = ke;
      Serial.print("WAKTUNYA MINUM OBAT! (ke-");
      Serial.print(ke + 1);
      Serial.println(")");
    }
  }
  if (alarmAktif && (ms - alarmMulaiMs > ALARM_MAKS_MS)) {
    alarmAktif = false;
    Serial.println("Alarm berhenti");
  }
}

void alarmBuzzer() {
  static int frekSekarang = 0;
  int frek = 0;

  if (alarmAktif) {
    unsigned long t = millis() % 700;
    if (t < 250) frek = 3000;
    else if (t < 500) frek = 4000;
  }

  if (frek != frekSekarang) {
    if (frek == 0) buzzerOff();
    else tone(PIN_BUZZER, frek);
    frekSekarang = frek;
  }
}


void simpanSelesai(int i) {
  char k[8];
  snprintf(k, sizeof(k), "sel%d", i);
  pref.putInt(k, tanggalSelesai[i]);
}

// ===================== MQTT: ANTRIAN, EVENT, MAINTAIN =====================
void antrianTambah(const char* s) {
  if (qCount == ANTRIAN_MAKS) {            // penuh -> buang yang paling lama
    qHead = (qHead + 1) % ANTRIAN_MAKS;
    qCount--;
  }
  int tail = (qHead + qCount) % ANTRIAN_MAKS;
  strlcpy(antrian[tail], s, PANJANG_EVENT);
  qCount++;
}

void antrianKirim() {
  int n = 0;
  while (qCount > 0 && n < 5 && mqtt.connected()) {
    if (!mqtt.publish(T_EVENT, antrian[qHead])) break;
    qHead = (qHead + 1) % ANTRIAN_MAKS;
    qCount--;
    n++;
  }
}

// Buat event dengan timestamp dari RTC lalu masukkan ke antrian.
// source hanya untuk dose_confirmed ("button" / "blynk"); selain itu isi nullptr.
void kirimEvent(const char* event, int idx, const DateTime& t, const char* source) {
  char ts[24];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02dT%02d:%02d:%02d",
           t.year(), t.month(), t.day(), t.hour(), t.minute(), t.second());
  char buf[PANJANG_EVENT];
  seqEvent++;
  if (source) {
    snprintf(buf, sizeof(buf),
             "{\"event\":\"%s\",\"ruang\":\"%s\",\"ts\":\"%s\",\"seq\":%lu,\"source\":\"%s\"}",
             event, namaMqtt[idx], ts, seqEvent, source);
  } else {
    snprintf(buf, sizeof(buf),
             "{\"event\":\"%s\",\"ruang\":\"%s\",\"ts\":\"%s\",\"seq\":%lu}",
             event, namaMqtt[idx], ts, seqEvent);
  }
  Serial.printf("[EVENT] %s\n", buf);
  antrianTambah(buf);
}

// Tidak memblokir lama: mencoba konek tiap 10 detik. Logika obat tetap jalan walau MQTT putus.
void mqttMaintain() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqtt.connected()) {
    mqtt.loop();
    antrianKirim();
    return;
  }
  if (tMqttRetry && millis() - tMqttRetry < 10000UL) return;
  tMqttRetry = millis();

  String clientId = "medbok-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("Menghubungkan MQTT... ");
  // Last Will: broker mempublikasikan "offline" kalau ESP32 putus mendadak
  if (mqtt.connect(clientId.c_str(), nullptr, nullptr, T_STATUS, 1, true, "offline")) {
    Serial.println("MQTT connected");
    mqtt.publish(T_STATUS, "online", true);
  } else {
    Serial.printf("gagal, rc=%d\n", mqtt.state());
  }
}

// Blynk: hanya jalan saat Wi-Fi ada; percobaan konek ulang dibatasi tiap 30 detik
void blynkMaintain() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (Blynk.connected()) {
    Blynk.run();
    return;
  }
  if (tBlynkRetry && millis() - tBlynkRetry < 30000UL) return;
  tBlynkRetry = millis();
  Blynk.connect(3000);
}

// ===================== KONFIRMASI MINUM (tombol & Blynk) =====================
// wajibTerbuka = true untuk push button (kompartemen harus sedang terbuka),
// false untuk Blynk (user mungkin konfirmasi setelah tutup kotak).
bool konfirmasiMinum(const char* source, bool wajibTerbuka) {
  if (!rtcOk) return false;
  DateTime waktu = rtc.now();
  int hari = kodeTanggal(waktu);
  long sisa;
  int idx = cariJadwal(waktu, sisa);

  if (fase == LAMA || fase == SENANG) {
    Serial.println("Belum waktunya konfirmasi / sudah dikonfirmasi.");
    return false;
  }
  if (wajibTerbuka && !terbuka[idx]) {
    Serial.print("Buka ruang ");
    Serial.print(namaRuang[idx]);
    Serial.println(" dulu!");
    return false;
  }

  tanggalSelesai[idx] = hari;
  simpanSelesai(idx);
  kurangiPil(idx);
  alarmAktif = false;
  fase = SENANG;
  waktuSenang = millis();
  kirimEvent("dose_confirmed", idx, waktu, source);
  return true;
}

// Dipanggil saat tombol konfirmasi di app Blynk (datastream V0, mode Push) ditekan
BLYNK_WRITE(V0) {
  if (param.asInt() == 1) {          // abaikan nilai 0 saat tombol dilepas
    konfirmasiMinum("blynk", false);
  }
}


void setup() {
  Serial.begin(115200);

  pref.begin("medbox", false);
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    char k[8];
    snprintf(k, sizeof(k), "sel%d", i);
    tanggalSelesai[i] = pref.getInt(k, -1);
  }

  Serial.println("Banyaknya obat di awal:");
  cetakStok();

  pinMode(PIN_TOMBOL, INPUT_PULLUP);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);

  for (int i = 0; i < JUMLAH_RUANG; i++) { // Pengganti kys-024
#ifdef MODE_SENSOR
    pinMode(PIN_BUKA[i], INPUT);
    // baca kondisi awal supaya tidak muncul event "box_opened" palsu saat boot
    bacaMentah[i] = (digitalRead(PIN_BUKA[i]) == LEVEL_TERBUKA);
    terbuka[i] = bacaMentah[i];
#else
    pinMode(PIN_BUKA[i], INPUT_PULLUP);
#endif
    pinMode(PIN_LED[i], OUTPUT);
    digitalWrite(PIN_LED[i], terbuka[i] ? HIGH : LOW);
  }

  randomSeed(micros());
  noTone(PIN_BUZZER);

  oledOk = Wire.begin(21, 22);
  if (!oledOk) {
    Serial.println("OLED tidak terdeteksi!");
  }
  display.begin();

  rtcOk = rtc.begin();
  if (!rtcOk) {
    Serial.println("RTC tidak terdeteksi!");
  } else if (rtc.lostPower()) {
    // misal baterai RTC habis / baru dipasang --> set ke waktu compile sebagai awalan
    Serial.println("RTC kehilangan daya, set waktu ke waktu compile.");
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

#ifdef SET_WAKTU_SEKARANG
  if (rtcOk) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    Serial.println("RTC diset ke waktu compile (waktu laptop).");
  }
#endif

#ifdef TES_SET_WAKTU
  rtc.adjust(DateTime(2026, 11, 21, 6, 59, 30));
#endif

  // Wi-Fi: tidak menunggu di setup, box tetap jalan walau Wi-Fi belum tersambung
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(256);
  mqtt.setSocketTimeout(3);

  Blynk.config(BLYNK_AUTH_TOKEN);
}


void loop() {
  blynkMaintain();
  mqttMaintain();
  unsigned long ms = millis();

  // validasi RTC
  if (!rtcOk) {
    display.clearBuffer();
    display.setFont(u8g2_font_helvB10_tf);
    display.drawStr(14, 36, "RTC ERROR!");
    display.sendBuffer();
    delay(500);
    return;
  }

  DateTime waktu = rtc.now(); // RTC dibaca sekali
  int hari = kodeTanggal(waktu);
  long sisa;
  int idx = cariJadwal(waktu, sisa);

  // Event schedule_due: sekali per dosis per hari, dalam 2 menit setelah jadwal
  long detikSekarang = detikHariIni(waktu);
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    long selisih = detikSekarang - detikJadwal(i);
    if (tanggalDue[i] != hari && selisih >= 0 && selisih < 120) {
      tanggalDue[i] = hari;
      DateTime tJadwal(waktu.year(), waktu.month(), waktu.day(), jadwalJam[i], jadwalMenit[i], 0);
      kirimEvent("schedule_due", i, tJadwal, nullptr);
    }
  }

  // Sensor buka/tutup per ruang (KY-024)
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    bool b = digitalRead(PIN_BUKA[i]);
    bool statusBaru = terbuka[i];

#ifdef MODE_SENSOR
    bool bacaan = (b == LEVEL_TERBUKA);
    if (bacaan != bacaMentah[i]) {          // debounce: status baru harus stabil >= 50 ms
      bacaMentah[i] = bacaan;
      tUbahMentah[i] = ms;
    }
    if (ms - tUbahMentah[i] >= DEBOUNCE_MS) statusBaru = bacaMentah[i];
#else
    if (bukaSebelumnya[i] == HIGH && b == LOW) {   // just pressed
      statusBaru = !terbuka[i];
    }
#endif
    bukaSebelumnya[i] = b;

    if (statusBaru != terbuka[i]) {
      terbuka[i] = statusBaru;
      digitalWrite(PIN_LED[i], terbuka[i] ? HIGH : LOW);

      // alarm stops when the compartment that is due gets opened
      if (terbuka[i] && i == idx && alarmAktif) {
        alarmAktif = false;
        Serial.println("Alarm berhenti");
      }

      Serial.print("Ruang ");
      Serial.print(namaRuang[i]);
      Serial.println(terbuka[i] ? " dalam keadaan terbuka" : " dalam keadaan tertutup");
      kirimEvent(terbuka[i] ? "box_opened" : "box_closed", i, waktu, nullptr);
    }
  }

  // Alarm + buzzer
  cekAlarm(idx, sisa, hari, ms);
  alarmBuzzer();

  // Pupil melirik kiri - tengah - kanan - tengah, ganti tiap 0,8 detik
  const int geser[] = {-6, 0, 6, 0};
  int g = geser[(ms / 800) % 4];

  // Kedip selama 150 ms setiap 3 detik
  bool kedip = (ms % 3000) < 150;

  bool tombol = (digitalRead(PIN_TOMBOL) == LOW);
  bool barusanDitekan = tombol && !tombolSebelumnya;
  tombolSebelumnya = tombol;

  if (fase == SENANG) {
    // Senang 4 detik, lalu dihitung ulang dari RTC
    if (ms - waktuSenang > 4000) {
      fase = LAMA;
    }
  } else {
    if (sisa > DETIK_SEBELUM) fase = LAMA; // masih lama
    else if (sisa > 0) fase = SEBELUM; // 5 menit sebelum
    else if (sisa > -DETIK_TUNGGU) fase = MENUNGGU; // saatnya minum, tunggu 10 menit
    else fase = MARAH; // telat lebih dari 10 menit

    // Tombol hanya berlaku kalau sudah mendekati waktunya
    if (barusanDitekan && fase != LAMA) {
      konfirmasiMinum("button", true);
    }
  }

  if (fase == LAMA && (isiObat || adaStokMenipis())) {
    if (isiObat) tampilIsiObat();
    else tampilStokMenipis();
    delay(50);
    return;
  }

  // Tampilan tulisan di OLEDnya
  char teks[28];

  if (fase == LAMA) {
    snprintf(teks, sizeof(teks), "Obat: %ld jam %ld mnt", sisa / 3600, (sisa % 3600) / 60);
  } else if (fase == SEBELUM) {
    snprintf(teks, sizeof(teks), "Siap! %ld mnt lagi!", (sisa + 59) / 60);
  } else if (fase == MENUNGGU) {
    strcpy(teks, "MINUM OBAT!");
  } else if (fase == MARAH) {
    snprintf(teks, sizeof(teks), "TELAT %ld mnt!", (-sisa) / 60);
  } else {
    strcpy(teks, "Mantap! Sudah minum!");
  }

  // Kirim teks status ke label Blynk (V1) tiap 5 detik
  static unsigned long tBlynkStatus = 0;
  if (Blynk.connected() && ms - tBlynkStatus >= 5000) {
    tBlynkStatus = ms;
    Blynk.virtualWrite(V1, teks);
  }

  // Gemetar kalau ngambek
  int dx = 0, dy = 0;
  if (fase == MARAH) {
    dx = random(-2, 3);
    dy = random(-1, 2);
  }

  // Menggambar wajah di OLED
  display.clearBuffer();
  display.setDrawColor(1);

  if (fase == LAMA) {
    gambarMata(34, MATA_Y, g, kedip);
    gambarMata(94, MATA_Y, g, kedip);
    gambarMulut(0, 0, 0);
  } else if (fase == SEBELUM) {
    gambarMata(34, MATA_Y, g, kedip);
    gambarMata(94, MATA_Y, g, kedip);
    gambarMulut(1, 0, 0);
  } else if (fase == MENUNGGU) {
    gambarMata(34, MATA_Y, g, kedip);
    gambarMata(94, MATA_Y, g, kedip);
    gambarMulut(2, 0, 0);
  } else if (fase == MARAH) {
    gambarMata(34 + dx, MATA_Y + dy, g, false);
    gambarMata(94 + dx, MATA_Y + dy, g, false);
    gambarKelopakMarah(34 + dx, MATA_Y + dy, 1);
    gambarKelopakMarah(94 + dx, MATA_Y + dy, -1);
    gambarMulut(3, dx, dy);
  } else {
    gambarMataTawa(34, MATA_Y, 1);
    gambarMataTawa(94, MATA_Y, -1);
    gambarMulut(4, 0, 0);
  }

  if (fase == MENUNGGU || fase == MARAH) display.setFont(u8g2_font_helvB10_tf);
  else display.setFont(u8g2_font_6x12_tr);

  display.drawStr((128 - display.getStrWidth(teks)) / 2, 62, teks);
  display.setDrawColor(1);
  display.sendBuffer();
  delay(50);
}
