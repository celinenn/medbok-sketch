/*
 * MedbokModel.h  -  klasifikasi ketepatan minum obat (3 kelas) untuk ESP32
 *
 * Dihasilkan dari medbok_notebook_v6.ipynb (regresi logistik multinomial, 23 fitur,
 * StandardScaler + LogisticRegression, data latih SIMULASI 400 user, class_weight=balanced).
 *
 * Kelas (urutan sama dengan model.classes_ di sklearn):
 *   0 = tepat_waktu  (konfirmasi < 10 menit setelah jadwal)
 *   1 = terlambat    (10 menit - 2 jam)
 *   2 = terlewat     (>= 2 jam atau tidak diminum)
 *
 * Pakai: cukup 1 file ini (header-only, tanpa library tambahan, tanpa alokasi dinamis).
 * Keadaan riwayat (MedbokState) adalah struct biasa, jadi bisa disimpan ke NVS / Preferences
 * sebagai blob supaya tidak hilang saat restart.
 *
 * CATATAN: bobot dilatih dari data simulasi; skor pada data asli (31 dosis) masih rendah.
 */
#ifndef MEDBOK_MODEL_H
#define MEDBOK_MODEL_H

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace medbok {

// ------------------------------------------------------------------ konstanta
constexpr int N_FITUR = 23;
constexpr int N_KELAS = 3;
constexpr int N_RUANG = 3;                 // 0 = pagi (08:00), 1 = siang (12:00), 2 = malam (18:00)
constexpr int RIWAYAT = 6;                 // jumlah dosis terakhir yang diingat (semua kompartemen)
constexpr int RIWAYAT_RUANG = 3;           // jumlah dosis terakhir per kompartemen
constexpr float CAP_MENIT = 180.0f;        // delay dipotong 180 menit; tidak diminum dianggap 180
constexpr float BATAS_TEPAT_MENIT = 10.0f; // < 10 menit    -> tepat waktu
constexpr float BATAS_TELAT_MENIT = 120.0f;// 10-120 menit  -> terlambat, selebihnya terlewat

enum Kelas : uint8_t { TEPAT_WAKTU = 0, TERLAMBAT = 1, TERLEWAT = 2 };
enum Ruang : uint8_t { PAGI = 0, SIANG = 1, MALAM = 2 };

inline const char* namaKelas(int k) {
  static const char* const n[N_KELAS] = { "tepat_waktu", "terlambat", "terlewat" };
  return (k >= 0 && k < N_KELAS) ? n[k] : "?";
}

// ------------------------------------------------------------------ parameter model
// Urutan fitur:
//  0 f_tepat 1 f_telat 2 f_terlewat 3 l0 4 l1 5 l2 6 r_pagi 7 r_siang 8 r_malam 9 d_rata3 10 d_prev
//  11 weekend 12 u_nt_all 13 u_tw_all 14 u_d_all 15 r_nt_all 16 r_d_all 17 nt_6 18 d_6
//  19 hari_ini_d 20 hari_ini_n 21 d_2hari 22 streak
// >>> MEDBOK_PARAM_BEGIN (diganti otomatis oleh sel generator di notebook, jangan edit manual)
// FITUR: f_tepat,f_telat,f_terlewat,l0,l1,l2,r_pagi,r_siang,r_malam,d_rata3,d_prev,weekend,u_nt_all,u_tw_all,u_d_all,r_nt_all,r_d_all,nt_6,d_6,hari_ini_d,hari_ini_n,d_2hari,streak
constexpr float MEAN[N_FITUR]  = { 0.344017857f, 0.393333333f, 0.26264881f, 0.333690476f, 0.390357143f, 0.275952381f, 0.333333333f, 0.333333333f, 0.333333333f, 0.359316458f, 0.370485929f, 0.285714286f, 0.640173756f, 0.256889446f, 0.351641196f, 0.625037838f, 0.351029238f, 0.66115377f, 0.364605136f, 0.353639086f, 1.0f, 0.364605136f, 0.533710317f };
constexpr float SCALE[N_FITUR] = { 0.425862719f, 0.360772246f, 0.343551799f, 0.471530638f, 0.487830343f, 0.446992913f, 0.471404521f, 0.471404521f, 0.471404521f, 0.306059143f, 0.374828177f, 0.451753951f, 0.357793178f, 0.243124337f, 0.250732617f, 0.34243665f, 0.282306056f, 0.397606074f, 0.273615964f, 0.318406924f, 0.816496581f, 0.273615964f, 0.451681006f };
constexpr float COEF[N_KELAS][N_FITUR] = {
    { 0.0444802184f, 0.0802726996f, -0.139433498f, 0.469363773f, -0.308520029f, -0.158423021f, 0.0112877371f, 0.00935240803f, -0.0206401451f, 0.185584651f, -0.164309853f, -0.0969857906f, 0.474085429f, -0.304336916f, 0.245567151f, -1.32577635f, -0.344324237f, -0.3934143f, -0.11185758f, 0.0509341511f, -0.0184335714f, -0.11185758f, 0.18133054f },
    { 0.0778998218f, -0.0692267394f, -0.0238669792f, 0.0196072306f, 0.0419856108f, -0.0665050027f, 0.0136869515f, -0.0136770406f, -9.91093428e-06f, -0.00934083329f, 0.10934815f, -0.00383823323f, 0.108419009f, -0.0153416603f, -0.240865515f, 0.333343452f, 0.0240135553f, 0.172971019f, 0.0199598253f, -0.0156318868f, -0.00790788724f, 0.0199598253f, -0.0580607162f },
    { -0.12238004f, -0.0110459601f, 0.163300477f, -0.488971004f, 0.266534418f, 0.224928023f, -0.0249746886f, 0.00432463258f, 0.020650056f, -0.176243818f, 0.0549617029f, 0.100824024f, -0.582504438f, 0.319678576f, -0.00470163608f, 0.992432897f, 0.320310682f, 0.220443281f, 0.0918977545f, -0.0353022643f, 0.0263414586f, 0.0918977545f, -0.123269824f }
};
constexpr float INTERCEPT[N_KELAS] = { -0.227544407f, 0.630492608f, -0.402948201f };
// <<< MEDBOK_PARAM_END

// ------------------------------------------------------------------ riwayat
struct Dosis {            // satu dosis yang sudah selesai (sudah diminum / sudah terlewat)
  int32_t slot;           // hari*3 + ruang
  int32_t hari;           // hari ke-n sejak 1 Jan 1970 (waktu lokal)
  float   dc;             // delay terpotong, 0..1  (min(delay,180)/180; tidak diminum = 1)
  uint8_t label;          // Kelas
  uint8_t ruang;          // Ruang
};

struct MedbokState {
  Dosis    terakhir[RIWAYAT];                    // urut dari yang paling lama ke terbaru
  uint8_t  nTerakhir;                            // 0..RIWAYAT
  Dosis    ruang[N_RUANG][RIWAYAT_RUANG];        // 3 dosis terakhir tiap kompartemen
  uint8_t  nRuang[N_RUANG];                      // 0..RIWAYAT_RUANG
  uint32_t nTotal;                               // jumlah dosis tercatat (semua kompartemen)
  uint32_t nTidakTepatTotal, nTerlewatTotal;
  float    sumDcTotal;
  uint32_t nRuangTotal[N_RUANG], nTidakTepatRuang[N_RUANG];
  float    sumDcRuang[N_RUANG];
};

struct Hasil {
  bool  valid;                  // false = riwayat belum cukup / tidak berurutan (lihat catatan predict)
  float proba[N_KELAS];         // [tepat_waktu, terlambat, terlewat]
  uint8_t kelas;                // argmax proba
  float peluangTidakTepat;      // proba[1] + proba[2]  (berguna untuk ambang buzzer)
};

inline void reset(MedbokState& s) { memset(&s, 0, sizeof(s)); }

// ------------------------------------------------------------------ utilitas waktu
// Hari ke-n sejak 1970-01-01 dari tanggal sipil (waktu lokal, mis. dari RTC/NTP+WIB).
inline int32_t hariDariTanggal(int y, int m, int d) {
  y -= m <= 2;
  const int32_t era = (y >= 0 ? y : y - 399) / 400;
  const int32_t yoe = y - era * 400;
  const int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
// 0 = Senin ... 6 = Minggu (sama seperti Python weekday()). 1 Jan 1970 = Kamis.
inline int hariKeMinggu(int32_t hari) { return (int)(((hari + 3) % 7 + 7) % 7); }

// Label dari delay konfirmasi (menit). NAN atau negatif-besar tidak dipakai: NAN = tidak diminum.
inline uint8_t labelDariDelay(float delayMenit) {
  if ((delayMenit != delayMenit)) return TERLEWAT;
  if (delayMenit < BATAS_TEPAT_MENIT) return TEPAT_WAKTU;
  if (delayMenit < BATAS_TELAT_MENIT) return TERLAMBAT;
  return TERLEWAT;
}

// ------------------------------------------------------------------ mencatat dosis
// Panggil SETELAH dosis selesai (dikonfirmasi, atau batas 2 jam lewat tanpa konfirmasi).
// delayMenit = (waktu konfirmasi - waktu jadwal) dalam menit; NAN jika tidak pernah diminum.
// Dosis harus dicatat berurutan waktu (pagi -> siang -> malam -> besoknya).
inline uint8_t catatDosis(MedbokState& s, int32_t hari, uint8_t ruang, float delayMenit) {
  Dosis d;
  d.hari = hari;
  d.ruang = ruang;
  d.slot = hari * 3 + ruang;
  d.label = labelDariDelay(delayMenit);
  d.dc = (delayMenit != delayMenit) ? 1.0f : fminf(delayMenit, CAP_MENIT) / CAP_MENIT;

  if (s.nTerakhir == RIWAYAT) {
    memmove(&s.terakhir[0], &s.terakhir[1], sizeof(Dosis) * (RIWAYAT - 1));
    s.nTerakhir = RIWAYAT - 1;
  }
  s.terakhir[s.nTerakhir++] = d;

  uint8_t& n = s.nRuang[ruang];
  if (n == RIWAYAT_RUANG) {
    memmove(&s.ruang[ruang][0], &s.ruang[ruang][1], sizeof(Dosis) * (RIWAYAT_RUANG - 1));
    n = RIWAYAT_RUANG - 1;
  }
  s.ruang[ruang][n++] = d;

  const bool nt = d.label != TEPAT_WAKTU;
  s.nTotal++;
  s.nTidakTepatTotal += nt;
  s.nTerlewatTotal += (d.label == TERLEWAT);
  s.sumDcTotal += d.dc;
  s.nRuangTotal[ruang]++;
  s.nTidakTepatRuang[ruang] += nt;
  s.sumDcRuang[ruang] += d.dc;
  return d.label;
}

// ------------------------------------------------------------------ fitur
// Mengisi x[N_FITUR] untuk dosis (hari, ruang) yang AKAN datang. Return false kalau tidak bisa:
//  - belum ada riwayat sama sekali, atau kompartemen ini belum punya riwayat
//  - dosis sebelumnya bukan slot persis sebelum slot ini (ada dosis yang tidak tercatat)
// (aturan yang sama dengan buat_fitur di notebook, jadi baris seperti itu juga tidak dilatih.)
inline bool hitungFitur(const MedbokState& s, int32_t hari, uint8_t ruang, float x[N_FITUR]) {
  if (s.nTotal == 0 || s.nTerakhir == 0 || s.nRuang[ruang] == 0) return false;
  const int32_t slot = hari * 3 + ruang;
  const Dosis& prev = s.terakhir[s.nTerakhir - 1];
  if (prev.slot != slot - 1) return false;

  const int nr = s.nRuang[ruang];
  float fk[N_KELAS] = {0, 0, 0};
  float dsum3 = 0;
  for (int j = 0; j < nr; j++) { fk[s.ruang[ruang][j].label] += 1.0f; dsum3 += s.ruang[ruang][j].dc; }

  int k = 0;
  x[k++] = fk[0] / nr; x[k++] = fk[1] / nr; x[k++] = fk[2] / nr;           // f_tepat, f_telat, f_terlewat
  x[k++] = prev.label == TEPAT_WAKTU; x[k++] = prev.label == TERLAMBAT; x[k++] = prev.label == TERLEWAT;  // l0..l2
  x[k++] = ruang == PAGI; x[k++] = ruang == SIANG; x[k++] = ruang == MALAM; // r_*
  x[k++] = dsum3 / nr;                                                     // d_rata3
  x[k++] = prev.dc;                                                        // d_prev
  x[k++] = hariKeMinggu(hari) >= 5;                                        // weekend

  const float n = (float)s.nTotal;
  x[k++] = ((float)s.nTidakTepatTotal + 0.5f) / (n + 1.0f);                // u_nt_all
  x[k++] = ((float)s.nTerlewatTotal + 0.3f) / (n + 1.0f);                  // u_tw_all
  x[k++] = s.sumDcTotal / n;                                               // u_d_all
  const float nrt = (float)s.nRuangTotal[ruang];
  x[k++] = ((float)s.nTidakTepatRuang[ruang] + 0.5f) / (nrt + 1.0f);       // r_nt_all
  x[k++] = s.sumDcRuang[ruang] / nrt;                                      // r_d_all

  float nt6 = 0, d6 = 0;                                                   // nt_6, d_6 (<= 6 dosis terakhir)
  for (int j = 0; j < s.nTerakhir; j++) { nt6 += (s.terakhir[j].label != TEPAT_WAKTU); d6 += s.terakhir[j].dc; }
  nt6 /= s.nTerakhir; d6 /= s.nTerakhir;
  x[k++] = nt6;
  x[k++] = d6;

  float dh = 0; int nh = 0, n2 = 0; float d2 = 0;                          // hari_ini_*, d_2hari
  for (int j = 0; j < s.nTerakhir; j++) {
    const Dosis& d = s.terakhir[j];
    if (d.hari == hari) { dh += d.dc; nh++; }
    if (d.slot >= slot - 6) { d2 += d.dc; n2++; }
  }
  x[k++] = nh ? dh / nh : d6;                                              // hari_ini_d
  x[k++] = (float)nh;                                                      // hari_ini_n
  x[k++] = n2 ? d2 / n2 : d6;                                              // d_2hari

  int streak = 0;                                                          // streak (maks 6)
  for (int j = s.nTerakhir - 1; j >= 0 && s.terakhir[j].label != TEPAT_WAKTU; j--) streak++;
  x[k++] = (float)(streak > 6 ? 6 : streak) / 6.0f;
  return true;
}

// ------------------------------------------------------------------ prediksi
// Dari fitur mentah (belum di-scale) -> probabilitas 3 kelas (softmax multinomial).
inline void prediksiDariFitur(const float x[N_FITUR], float proba[N_KELAS]) {
  float z[N_KELAS];
  for (int c = 0; c < N_KELAS; c++) {
    float a = INTERCEPT[c];
    for (int i = 0; i < N_FITUR; i++) a += ((x[i] - MEAN[i]) / SCALE[i]) * COEF[c][i];
    z[c] = a;
  }
  float zmax = z[0];
  for (int c = 1; c < N_KELAS; c++) if (z[c] > zmax) zmax = z[c];
  float sum = 0;
  for (int c = 0; c < N_KELAS; c++) { z[c] = expf(z[c] - zmax); sum += z[c]; }
  for (int c = 0; c < N_KELAS; c++) proba[c] = z[c] / sum;
}

// Prediksi untuk dosis (hari, ruang) yang belum terjadi, dari riwayat di `s`.
inline Hasil prediksi(const MedbokState& s, int32_t hari, uint8_t ruang) {
  Hasil h;
  memset(&h, 0, sizeof(h));
  float x[N_FITUR];
  if (ruang >= N_RUANG || !hitungFitur(s, hari, ruang, x)) return h;
  prediksiDariFitur(x, h.proba);
  h.kelas = 0;
  for (int c = 1; c < N_KELAS; c++) if (h.proba[c] > h.proba[h.kelas]) h.kelas = c;
  h.peluangTidakTepat = h.proba[1] + h.proba[2];
  h.valid = true;
  return h;
}

}  // namespace medbok
#endif  // MEDBOK_MODEL_H
