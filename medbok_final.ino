// MedBok (Medical Bobok) - Vortex E - Universitas Indonesia
// Sketch gabungan hardware asli:
//   model prediksi (MedbokModel.h) + profil buzzer + Wi-Fi/MQTT (log dashboard) + Blynk (konfirmasi app)
//   + perintah tes serial (hanya aktif kalau TES_MODEL didefinisikan)
//
// Library: Blynk (Volodymyr Shymanskyy), PubSubClient, U8g2, RTClib
// File lain di folder sketch: secrets.h, MedbokModel.h (isi = MedbokModel_Final.h, class_weight=balanced)

#include "secrets.h"
#define BLYNK_PRINT Serial      // optional: tampilkan status Blynk di Serial
#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <RTClib.h>
#include <Preferences.h>
#include "MedbokModel_Final.h"

// ============================ MODE / FLAG ============================
// MODE NORMAL (hardware asli): biarkan SET_WAKTU_SEKARANG, TES_SET_WAKTU, TES_MODEL ter-comment.
//
// SET_WAKTU_SEKARANG: set RTC ke waktu compile SETIAP BOOT. Nyalakan HANYA untuk 1x upload
// (set jam), lalu comment lagi dan upload ulang. Kalau dibiarkan aktif, jam mundur tiap restart.
// #define SET_WAKTU_SEKARANG
//
// MODE TES: aktifkan TES_SET_WAKTU + TES_MODEL. Tiap boot: jam dikunci, riwayat model & status dosis
// dikosongkan, dan event TIDAK dikirim ke dashboard (supaya log asli tidak tercemar jam palsu).
#define TES_SET_WAKTU
#define TES_MODEL // perintah serial buat tes model & buzzer (ketik "bantuan" di Serial Monitor)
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

// Sensor buka/tutup (KY-024). GPIO 34 & 35 INPUT-ONLY: cocok untuk sensor, TIDAK bisa untuk LED.
const int PIN_BUKA[JUMLAH_RUANG] = {33, 34, 35};   // pagi, siang, malam
// LED harus di pin yang bisa output (bukan 34/35)
const int PIN_LED[JUMLAH_RUANG]  = {27, 32, 5};

bool terbuka[JUMLAH_RUANG]        = {false, false, false};
bool bukaSebelumnya[JUMLAH_RUANG] = {HIGH, HIGH, HIGH};
bool tombolSebelumnya = false;

// debounce sensor KY-024
const unsigned long DEBOUNCE_MS = 50;
bool bacaMentah[JUMLAH_RUANG] = {false, false, false};
unsigned long tUbahMentah[JUMLAH_RUANG] = {0, 0, 0};

// [HARDCODED - CELINE]
int pil[JUMLAH_RUANG][JUMLAH_SUB] = {
  {50, 50, 0, 0, 0},   // Pagi
  {50,  50, 0, 0, 0},   // Siang
  {50,  50, 50, 50, 50}    // Malam
};

const char* namaRuang[JUMLAH_RUANG] = {"Pagi", "Siang", "Malam"};
const char* namaMqtt[JUMLAH_RUANG]  = {"pagi", "siang", "malam"};   // nama ruang untuk MQTT (huruf kecil)

// [HARDCODED - CELINE]
// Jadwal obat di pagi, siang, malam (08.00, 12.00, 18.00) - samakan dengan SCHEDULE di dashboard
int jadwalJam[JUMLAH_RUANG] = {8, 12, 18};
int jadwalMenit[JUMLAH_RUANG] = {0, 0, 0};

bool rtcOk = false;
bool oledOk= false;

const long DETIK_SEHARI = 86400L;
const long DETIK_SEBELUM = 5L * 60; // 5 menit sebelum jadwal (fase wajah)
const long DETIK_TUNGGU = 10L * 60; // lewat 10 menit --> MARAH
const long DETIK_BATAS_TELAT = 2L * 3600;

bool alarmAktif = false;
int tanggalAlarm[JUMLAH_RUANG] = {-1, -1, -1};
int tanggalSelesai[JUMLAH_RUANG] = {-1, -1, -1};
int tanggalDue[JUMLAH_RUANG] = {-1, -1, -1};      // kapan schedule_due terakhir dikirim
int alarmKe[JUMLAH_RUANG] = {-1, -1, -1};
unsigned long alarmMulaiMs = 0;

// ======================= MODEL MEDBOK + PROFIL BUZZER =======================
medbok::MedbokState modelState;       // riwayat dosis (disimpan di NVS, bertahan saat restart)
medbok::Hasil prediksiDosis;          // prediksi utk dosis berikutnya
int32_t slotPrediksi = -1;            // slot (hari*3+ruang) yg sedang diprediksi; -1 = hitung ulang
int hariLoopSebelumnya = -1;
const long DETIK_TOLERANSI_CATAT = 120; // "terlewat" hanya dicatat kalau batasnya lewat SAAT alat menyala

// Profil buzzer mengikuti KELAS hasil prediksi: 0 tepat_waktu, 1 telat, 2 terlewat
enum PolaBuzzer : uint8_t { POLA_NORMAL = 0, POLA_SEDANG = 1, POLA_MENDESAK = 2 };

struct ProfilAlarm {
  const char* nama;
  long sebelumDetik;         // peringatan pertama sekian detik SEBELUM jadwal
  long ulangDetik;           // jarak alarm ulang sesudah jadwal
  unsigned long maksMs;      // lama satu alarm berbunyi
  uint8_t pola;              // pola alarm utama (setelah jadwal)
  int praFrek;               // frekuensi peringatan sebelum jadwal (Hz)
};
const ProfilAlarm PROFIL[3] = {
  // nama           awal(dtk) ulang  durasi    pola            frek
  {"tepat_waktu",    600,     600,  120000UL, POLA_NORMAL,    2000},  // 1x: H-10
  {"telat",         1200,     300,  120000UL, POLA_SEDANG,    2500},  // 2x: H-20, H-10
  {"terlewat",      1800,     180,   90000UL, POLA_MENDESAK,  3000}   // 3x: H-30, H-20, H-10
};
const long INTERVAL_PRA = 600;        // jarak antar peringatan: 10 menit
int risikoPaksa = -1;                 // -1 = ikut model; 0..2 = kelas dipaksa (buat tes bunyi)

uint8_t polaAktif = POLA_NORMAL;      // pola yang dipakai alarm yang sedang bunyi
unsigned long maksAktifMs = 120000UL;
bool praAktif = false;                // peringatan awal sedang bunyi
unsigned long praMulaiMs = 0;
int32_t slotPraBunyi = -1;            // dosis yang sedang dihitung peringatannya
int praKe = 0;                        // jumlah jendela peringatan yang sudah dilewati/dibunyikan
int praFrekAktif = 2500;              // frekuensi peringatan yang sedang bunyi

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

//Nampilin hardcoded stok ke serial println (buat debugging) - Regina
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
// Event: schedule_due, box_opened, box_closed, dose_confirmed, dose_missed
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
#ifdef TES_MODEL
  Serial.printf("[EVENT - tidak dikirim, mode tes] %s\n", buf);   // jam tes palsu: jangan cemari dashboard
#else
  Serial.printf("[EVENT] %s\n", buf);
  antrianTambah(buf);
#endif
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

// ---------------------------------------------------------------- fungsi model
int32_t hariModel(const DateTime& t) {   // hari ke-n sejak 1970 (format yg diminta MedbokModel.h)
  return medbok::hariDariTanggal(t.year(), t.month(), t.day());
}

void simpanModel() {
  pref.putBytes("mdl", &modelState, sizeof(modelState));
}

void muatModel() {
  medbok::reset(modelState);
  size_t n = pref.getBytesLength("mdl");
  if (n == sizeof(modelState)) {
    pref.getBytes("mdl", &modelState, sizeof(modelState));
    if (modelState.nTerakhir > medbok::RIWAYAT) medbok::reset(modelState);   // blob rusak
  } else if (n != 0) {
    Serial.println("Model: ukuran blob beda (header berubah?), riwayat direset.");
  }
  Serial.print("Model: ");
  Serial.print(modelState.nTotal);
  Serial.println(" dosis tercatat.");
}

// Indeks profil = kelas prediksi (0 tepat_waktu, 1 telat, 2 terlewat)
int risikoSekarang() {
  if (risikoPaksa >= 0) return risikoPaksa;
  if (!prediksiDosis.valid) return 0;       // riwayat belum cukup -> tepat_waktu
  return prediksiDosis.kelas;
}

// Catat 1 dosis yang sudah selesai. delayMenit = NAN kalau tidak diminum.
// Aman dipanggil dua kali untuk slot yang sama (yang kedua diabaikan).
void catatSelesai(int idx, int32_t hm, float delayMenit) {
  int32_t slot = hm * 3 + idx;
  if (modelState.nTerakhir > 0 && modelState.terakhir[modelState.nTerakhir - 1].slot >= slot) return;
  uint8_t label = medbok::catatDosis(modelState, hm, (uint8_t)idx, delayMenit);
  simpanModel();
  slotPrediksi = -1;
  Serial.print("Model: dosis ");
  Serial.print(namaRuang[idx]);
  Serial.print(" dicatat = ");
  Serial.print(medbok::namaKelas(label));
  if (delayMenit == delayMenit) { Serial.print(" (delay "); Serial.print(delayMenit, 1); Serial.println(" mnt)"); }
  else Serial.println(" (tidak diminum)");
}

void cetakPrediksi(int idx, int32_t hm) {
  Serial.print("Prediksi ");
  Serial.print(namaRuang[idx]);
  if (!prediksiDosis.valid) {
    Serial.println(": belum valid (riwayat kurang/tidak berurutan) -> profil tepat_waktu");
  } else {
    Serial.printf(": P(tepat)=%.3f P(telat)=%.3f P(lewat)=%.3f | P(tdk tepat)=%.3f -> %s | profil %s\n",
                  prediksiDosis.proba[0], prediksiDosis.proba[1], prediksiDosis.proba[2],
                  prediksiDosis.peluangTidakTepat, medbok::namaKelas(prediksiDosis.kelas),
                  PROFIL[risikoSekarang()].nama);
  }
#ifdef TES_MODEL
  float x[medbok::N_FITUR];
  if (medbok::hitungFitur(modelState, hm, (uint8_t)idx, x)) {   // buat dibandingkan dgn sklearn
    Serial.print("  x = [");
    for (int i = 0; i < medbok::N_FITUR; i++) { Serial.print(x[i], 6); if (i < medbok::N_FITUR - 1) Serial.print(", "); }
    Serial.println("]");
  }
#endif
}

// Hitung ulang prediksi hanya saat dosis target berganti / ada dosis baru dicatat.
void perbaruiPrediksi(int idx, bool besok, const DateTime& waktu) {
  int32_t hm = hariModel(waktu) + (besok ? 1 : 0);
  int32_t slot = hm * 3 + idx;
  if (slot == slotPrediksi) return;
  slotPrediksi = slot;
  prediksiDosis = medbok::prediksi(modelState, hm, (uint8_t)idx);
  cetakPrediksi(idx, hm);
}

int cariJadwal(const DateTime& waktu, long &sisa, bool &besok) {
  besok = false;
  long sekarang = detikHariIni(waktu);
  int hari = kodeTanggal(waktu);

  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (tanggalSelesai[i] == hari) continue;
    // batas/tenggat dosis setiap jadwal: pagi --> siang, siang --> malam, malam --> akhir hari
    long batas = (i < JUMLAH_RUANG - 1) ? detikJadwal(i + 1) : DETIK_SEHARI;
    long tTerlewat = detikJadwal(i) + DETIK_BATAS_TELAT;
    if (sekarang >= tTerlewat && sekarang - tTerlewat <= DETIK_TOLERANSI_CATAT)
      catatSelesai(i, hariModel(waktu), NAN);
    if (sekarang >= batas) {
      // dosis terlewat: tandai + SIMPAN ke flash (supaya tidak hidup lagi setelah restart)
      tanggalSelesai[i] = hari;
      simpanSelesai(i);
      Serial.print("Dosis ");
      Serial.print(namaRuang[i]);
      Serial.println(" terlewat.");
      // model & dashboard hanya dikabari kalau batasnya terlewati saat alat menyala
      // (kalau alat baru nyala setelah batas, kita tidak tahu apakah obat diminum atau tidak)
      if (sekarang - batas <= DETIK_TOLERANSI_CATAT) {
        catatSelesai(i, hariModel(waktu), NAN);
        kirimEvent("dose_missed", i, waktu, nullptr);
      }
    }
  }

  for (int i = 0; i < JUMLAH_RUANG; i++) {
    if (tanggalSelesai[i] != hari) { // ambil jadwal dosis pertama yg belum selesai
      sisa = detikJadwal(i) - sekarang;
      return i;
    }
  }

  // semua dosis obat sudah selesai/lewat --> jadwal pagi besok jadi target berikutnya
  sisa = DETIK_SEHARI - sekarang + detikJadwal(0);
  besok = true;
  return 0;
}

// ===================== KONFIRMASI MINUM (tombol & Blynk) =====================
// wajibTerbuka = true untuk push button (kompartemen harus sedang terbuka),
// false untuk Blynk (user mungkin konfirmasi setelah tutup kotak).
bool konfirmasiMinum(const char* source, bool wajibTerbuka) {
  if (!rtcOk) return false;
  DateTime waktu = rtc.now();
  int hari = kodeTanggal(waktu);
  long sisa;
  bool besok;
  int idx = cariJadwal(waktu, sisa, besok);

  // hanya berlaku mulai 5 menit sebelum jadwal; setelah dikonfirmasi tidak bisa dua kali
  if (fase == SENANG || besok || sisa > DETIK_SEBELUM) {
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
  praAktif = false;
  float delayMenit = (float)(-sisa) / 60.0f;     // sisa<0 = sudah lewat jadwal
  if (delayMenit < 0) delayMenit = 0;            // konfirmasi sebelum jadwal = 0
  catatSelesai(idx, hariModel(waktu), delayMenit);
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

void buzzerOff() {
  noTone(PIN_BUZZER);
}

// Frekuensi (Hz) pada t ms sejak alarm mulai; 0 = diam. Pola ulang terus selama alarm aktif.
int frekPola(uint8_t pola, unsigned long t) {
  switch (pola) {
    case POLA_SEDANG:                       // 500 ms: 3k - 4k - diam
      t %= 500;
      return t < 150 ? 3000 : (t < 300 ? 4000 : 0);
    case POLA_MENDESAK:                     // 400 ms: 4k - 3k - 4k - diam (cepat)
      t %= 400;
      return t < 100 ? 4000 : (t < 200 ? 3000 : (t < 300 ? 4000 : 0));
    default:                                // 700 ms: 3k - 4k - diam (pola lama)
      t %= 700;
      return t < 250 ? 3000 : (t < 500 ? 4000 : 0);
  }
}

// Peringatan sebelum jadwal. Jendela ke-k (k = 0,1,2...) dimulai pada H-(sebelumDetik - k*10 menit).
// Tepat waktu: 1 jendela (H-10) | Telat: 2 (H-20, H-10) | Terlewat: 3 (H-30, H-20, H-10)
// Tiap jendela membunyikan 2 bip pendek dengan frekuensi profil.
void cekPengingatAwal(int idx, long sisa, int32_t slot, unsigned long ms) {
  const ProfilAlarm& p = PROFIL[risikoSekarang()];
  if (alarmAktif || praAktif || fase == SENANG || terbuka[idx]) return;
  if (sisa <= 0 || sisa > p.sebelumDetik) return;

  if (slotPraBunyi != slot) { slotPraBunyi = slot; praKe = 0; }

  int total = (int)(p.sebelumDetik / INTERVAL_PRA);
  int k = (int)((p.sebelumDetik - sisa) / INTERVAL_PRA);   // jendela yang sedang berlangsung
  if (k >= total) return;

  if (k >= praKe) {                 // bunyi sekali per jendela; jendela yang terlanjur lewat dilewati
    praKe = k + 1;
    praAktif = true;
    praMulaiMs = ms;
    praFrekAktif = p.praFrek;
    Serial.printf("Peringatan %d/%d (%s, %d Hz)\n", k + 1, total, p.nama, p.praFrek);
  }
}

void cekAlarm(int idx, long sisa, int hari, unsigned long ms) {
  const ProfilAlarm& p = PROFIL[risikoSekarang()];
  if (sisa <= 0 && (-sisa) < DETIK_BATAS_TELAT) {
    int ke = (int)((-sisa) / p.ulangDetik);
    bool belumBunyi = (tanggalAlarm[idx] != hari) || (alarmKe[idx] != ke);

    if (!alarmAktif && belumBunyi) {
      alarmAktif = true;
      praAktif = false;
      alarmMulaiMs = ms;
      polaAktif = p.pola;
      maksAktifMs = p.maksMs;
      tanggalAlarm[idx] = hari;
      alarmKe[idx] = ke;
      Serial.print("WAKTUNYA MINUM OBAT! (ke-");
      Serial.print(ke + 1);
      Serial.print(", profil ");
      Serial.print(p.nama);
      Serial.println(")");
    }
  }
  if (alarmAktif && (ms - alarmMulaiMs > maksAktifMs)) {
    alarmAktif = false;
    Serial.println("Alarm berhenti");
  }
}

void alarmBuzzer(unsigned long ms) {
  static int frekSekarang = 0;
  int frek = 0;

  if (alarmAktif) {
    frek = frekPola(polaAktif, ms - alarmMulaiMs);
  } else if (praAktif) {
    unsigned long t = ms - praMulaiMs;      // bip 0-120, diam 120-240, bip 240-360
    if (t >= 360) praAktif = false;
    else if (t < 120 || t >= 240) frek = praFrekAktif;
  }

  if (frek != frekSekarang) {
    if (frek == 0) buzzerOff();
    else tone(PIN_BUZZER, frek);
    frekSekarang = frek;
  }
}


// =====================================================================================
//  PERINTAH SERIAL UNTUK TES  (hanya ada kalau TES_MODEL aktif)
//  Ketik perintah di kotak input Serial Monitor lalu tekan Enter. Ketik "bantuan" untuk daftar.
// =====================================================================================
#ifdef TES_MODEL

String bufPerintah;   // menampung ketikan sampai Enter

// Ambil kata pertama dari s, sisanya tetap di s.
String ambilKata(String& s) {
  s.trim();
  int p = s.indexOf(' ');
  String kata;
  if (p < 0) { kata = s; s = ""; }
  else { kata = s.substring(0, p); s = s.substring(p + 1); s.trim(); }
  return kata;
}

void cetakBantuan() {
  Serial.println("==== PERINTAH TES (akhiri dengan Enter) ====");
  Serial.println("RIWAYAT");
  Serial.println("  riwayat disiplin | telat | campur | lupa   isi riwayat 7 hari dgn pola tertentu");
  Serial.println("  riwayat reset                              kosongkan riwayat");
  Serial.println("  telat-hari <0-7>                           N hari terakhir telat 40 mnt, sisanya tepat");
  Serial.println("  suntik <d1> <d2> ... <dN>                  isi riwayat manual (delay menit; -1 atau lupa = tidak diminum)");
  Serial.println("                                             urut lama -> baru, dosis TERAKHIR = Malam kemarin");
  Serial.println("                                             contoh: suntik 40 2 2 40 2 2 40 2 2");
  Serial.println("PREDIKSI");
  Serial.println("  prediksi                                   hitung & cetak prediksi dosis berikutnya");
  Serial.println("  status                                     jam, profil aktif, isi riwayat");
  Serial.println("  profil tepat | telat | terlewat | auto     paksa profil buzzer (auto = ikut model)");
  Serial.println("WAKTU");
  Serial.println("  jam <jj:mm[:dd]>                           set jam RTC hari ini (contoh: jam 07:29:40)");
  Serial.println("  maju [menit]                               majukan jam RTC (default 10 menit)");
  Serial.println("BUNYI");
  Serial.println("  bunyi peringatan                           dengar satu peringatan sebelum jadwal (profil aktif)");
  Serial.println("  bunyi alarm                                dengar alarm utama 5 detik (profil aktif)");
}

// Isi 7 hari riwayat SEBELUM hari ini dgn persona tertentu (jalankan sebelum dosis pagi hari ini)
void seedRiwayat(char persona, int32_t hmHariIni) {
  medbok::reset(modelState);
  for (int h = 7; h >= 1; h--) {
    for (int r = 0; r < JUMLAH_RUANG; r++) {
      float d;
      if (persona == 'u')      d = 2.0f;                 // disiplin: selalu ~2 menit
      else if (persona == 'l') d = 40.0f;                // selalu telat 40 menit
      else if (persona == 'z') d = NAN;                  // lupa semua -> kelas terlewat
      else                     d = (r == 0) ? NAN : (r == 1 ? 25.0f : 3.0f);  // 'x': lupa pagi, telat siang, tepat malam
      medbok::catatDosis(modelState, hmHariIni - h, (uint8_t)r, d);
    }
  }
  simpanModel();
  slotPrediksi = -1;
  slotPraBunyi = -1;
}

// m hari terakhir telat 40 mnt, hari-hari sebelumnya tepat 2 mnt
void seedTelatHari(int m, int32_t hmHariIni) {
  medbok::reset(modelState);
  for (int h = 7; h >= 1; h--)
    for (int r = 0; r < JUMLAH_RUANG; r++)
      medbok::catatDosis(modelState, hmHariIni - h, (uint8_t)r, h <= m ? 40.0f : 2.0f);
  simpanModel();
  slotPrediksi = -1;
  slotPraBunyi = -1;
}

// Riwayat manual. Dosis terakhir = slot persis sebelum Pagi hari ini (Malam kemarin).
void suntikRiwayat(String args, int32_t hmHariIni) {
  float d[21];
  int n = 0;
  while (args.length() > 0 && n < 21) {
    String t = ambilKata(args);
    if (t == "lupa" || t == "x") d[n++] = -1;
    else d[n++] = t.toFloat();
  }
  if (n == 0) {
    Serial.println("Format: suntik <d1> <d2> ... <dN>   (menit; -1 atau lupa = tidak diminum; dosis terakhir = Malam kemarin)");
    return;
  }
  medbok::reset(modelState);
  int32_t awal = hmHariIni * 3 - n;
  for (int j = 0; j < n; j++) {
    int32_t slot = awal + j;
    medbok::catatDosis(modelState, slot / 3, (uint8_t)(slot % 3), d[j] < 0 ? NAN : d[j]);
  }
  simpanModel();
  slotPrediksi = -1;
  slotPraBunyi = -1;
  Serial.print(n);
  Serial.println(" dosis disuntik. Ketik 'prediksi' untuk melihat hasilnya, 'status' untuk melihat riwayat.");
}

void cetakStatus(const DateTime& waktu) {
  Serial.printf("Jam RTC: %04d-%02d-%02d %02d:%02d:%02d\n", waktu.year(), waktu.month(), waktu.day(),
                waktu.hour(), waktu.minute(), waktu.second());
  Serial.print("Profil aktif: ");
  Serial.print(PROFIL[risikoSekarang()].nama);
  Serial.println(risikoPaksa >= 0 ? " (DIPAKSA)" : " (ikut model)");
  Serial.print("Riwayat: nTotal="); Serial.print(modelState.nTotal);
  Serial.print(" nTerakhir="); Serial.println(modelState.nTerakhir);
  for (int j = 0; j < modelState.nTerakhir; j++) {
    const medbok::Dosis& d = modelState.terakhir[j];
    Serial.printf("  slot=%ld %-5s %-11s dc=%.2f\n", (long)d.slot, namaRuang[d.ruang], medbok::namaKelas(d.label), d.dc);
  }
}

void jalankanPerintah(String s, const DateTime& waktu) {
  s.trim();
  s.toLowerCase();
  String kata = ambilKata(s);
  int32_t hm = hariModel(waktu);

  if (kata == "bantuan" || kata == "help" || kata == "h" || kata == "?") {
    cetakBantuan();

  } else if (kata == "riwayat") {
    String arg = ambilKata(s);
    if (arg == "reset") {
      medbok::reset(modelState); simpanModel(); slotPrediksi = -1; slotPraBunyi = -1;
      Serial.println("Riwayat model dikosongkan.");
    } else if (arg == "disiplin" || arg == "telat" || arg == "campur" || arg == "lupa") {
      char p = (arg == "disiplin") ? 'u' : (arg == "telat") ? 'l' : (arg == "lupa") ? 'z' : 'x';
      seedRiwayat(p, hm);
      Serial.print("Riwayat 7 hari diisi: "); Serial.println(arg);
    } else {
      Serial.println("Pilih: riwayat disiplin | telat | campur | lupa | reset");
    }

  } else if (kata == "telat-hari") {
    int m = constrain(s.toInt(), 0, 7);
    seedTelatHari(m, hm);
    Serial.print("Riwayat diisi: "); Serial.print(m); Serial.println(" hari terakhir telat 40 mnt, sisanya tepat.");

  } else if (kata == "suntik") {
    suntikRiwayat(s, hm);

  } else if (kata == "prediksi") {
    slotPrediksi = -1;   // dihitung ulang & dicetak di loop berikutnya

  } else if (kata == "status") {
    cetakStatus(waktu);

  } else if (kata == "profil") {
    String arg = ambilKata(s);
    if (arg == "tepat" || arg == "tepat_waktu") risikoPaksa = 0;
    else if (arg == "telat") risikoPaksa = 1;
    else if (arg == "terlewat") risikoPaksa = 2;
    else if (arg == "auto") risikoPaksa = -1;
    else { Serial.println("Pilih: profil tepat | telat | terlewat | auto"); return; }
    slotPraBunyi = -1;   // hitung ulang jendela peringatan
    Serial.print("Profil: ");
    if (risikoPaksa >= 0) { Serial.print(PROFIL[risikoPaksa].nama); Serial.println(" (DIPAKSA)"); }
    else Serial.println("ikut model");

  } else if (kata == "jam") {
    int h = -1, mn = -1, dt = 0;
    if (sscanf(s.c_str(), "%d:%d:%d", &h, &mn, &dt) >= 2 && h >= 0 && h < 24 && mn >= 0 && mn < 60 && dt >= 0 && dt < 60) {
      rtc.adjust(DateTime(waktu.year(), waktu.month(), waktu.day(), h, mn, dt));
      for (int i = 0; i < JUMLAH_RUANG; i++) {            // status hari ini dihitung ulang dari jam baru
        tanggalSelesai[i] = -1; simpanSelesai(i);
        tanggalAlarm[i] = -1; alarmKe[i] = -1;
        tanggalDue[i] = -1;
      }
      alarmAktif = false; praAktif = false;
      slotPrediksi = -1; slotPraBunyi = -1; praKe = 0;
      Serial.printf("Jam diset %02d:%02d:%02d\n", h, mn, dt);
    } else {
      Serial.println("Format: jam jj:mm[:dd]   contoh: jam 07:29:40");
    }

  } else if (kata == "maju") {
    int menit = s.length() ? s.toInt() : 10;
    if (menit <= 0) menit = 10;
    DateTime baru = waktu + TimeSpan(0, 0, menit, 0);
    rtc.adjust(baru);
    Serial.printf("Jam maju %d menit -> %02d:%02d:%02d\n", menit, baru.hour(), baru.minute(), baru.second());

  } else if (kata == "bunyi") {
    String arg = ambilKata(s);
    const ProfilAlarm& p = PROFIL[risikoSekarang()];
    if (arg == "peringatan") {
      praAktif = true; praMulaiMs = millis(); praFrekAktif = p.praFrek;
      Serial.printf("Tes peringatan: profil %s, %d Hz\n", p.nama, p.praFrek);
    } else if (arg == "alarm") {
      alarmAktif = true; alarmMulaiMs = millis(); polaAktif = p.pola; maksAktifMs = 5000UL;
      Serial.print("Tes alarm 5 detik: profil "); Serial.println(p.nama);
    } else {
      Serial.println("Pilih: bunyi peringatan | bunyi alarm");
    }

  } else if (kata.length() > 0) {
    Serial.print("Perintah tidak dikenal: "); Serial.println(kata);
    Serial.println("Ketik 'bantuan' untuk daftar perintah.");
  }
}

void tesSerial(const DateTime& waktu) {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (bufPerintah.length() > 0) jalankanPerintah(bufPerintah, waktu);
      bufPerintah = "";
    } else if (bufPerintah.length() < 200) {
      bufPerintah += c;
    }
  }
}
#endif

void setup() {
  Serial.begin(115200);

  pref.begin("medbox", false);
  for (int i = 0; i < JUMLAH_RUANG; i++) {
    char k[8];
    snprintf(k, sizeof(k), "sel%d", i);
    tanggalSelesai[i] = pref.getInt(k, -1);
  }

  muatModel();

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

// [HARDCODED - CELINE --> remove kalau dah selesai testing]
#ifdef TES_SET_WAKTU
  // format: tahun, bulan, tanggal, jam, menit, detik. Jam bisa diubah saat jalan lewat perintah "jam".
  rtc.adjust(DateTime(2026, 11, 21, 7, 29, 40));
#endif

#ifdef TES_MODEL
  // tanggal RTC dikunci tiap boot, jadi status dosis & riwayat model dikosongkan supaya tes bisa diulang
  for (int i = 0; i < JUMLAH_RUANG; i++) { tanggalSelesai[i] = -1; simpanSelesai(i); }
  medbok::reset(modelState);
  simpanModel();
  Serial.println("TES_MODEL aktif. Ketik 'bantuan' untuk daftar perintah.");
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

  // pergantian hari: malam kemarin yang tidak dikonfirmasi = terlewat
  // (batas malam = akhir hari, jadi tidak tertangkap di cariJadwal)
  if (hariLoopSebelumnya != -1 && hari != hariLoopSebelumnya) {
    if (tanggalSelesai[JUMLAH_RUANG - 1] != hariLoopSebelumnya && detikHariIni(waktu) <= DETIK_TOLERANSI_CATAT) {
      catatSelesai(JUMLAH_RUANG - 1, hariModel(waktu) - 1, NAN);
      kirimEvent("dose_missed", JUMLAH_RUANG - 1, waktu, nullptr);
    }
  }
  hariLoopSebelumnya = hari;

  long sisa;
  bool besok;
  int idx = cariJadwal(waktu, sisa, besok);
  perbaruiPrediksi(idx, besok, waktu);
#ifdef TES_MODEL
  tesSerial(waktu);
#endif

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
      if (terbuka[i] && i == idx && (alarmAktif || praAktif)) {
        alarmAktif = false;
        praAktif = false;
        Serial.println("Alarm berhenti");
      }

      Serial.print("Ruang ");
      Serial.print(namaRuang[i]);
      Serial.println(terbuka[i] ? " dalam keadaan terbuka" : " dalam keadaan tertutup");
      kirimEvent(terbuka[i] ? "box_opened" : "box_closed", i, waktu, nullptr);
    }
  }

  // Alarm + buzzer
  cekPengingatAwal(idx, sisa, hariModel(waktu) * 3 + idx + (besok ? 3 : 0), ms);
  cekAlarm(idx, sisa, hari, ms);
  alarmBuzzer(ms);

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
