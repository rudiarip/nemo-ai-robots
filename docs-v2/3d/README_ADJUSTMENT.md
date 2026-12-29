# Adjustment File 3D Print — Nemo v2.0

File STL asli (`body.stl`, `lid.stl`, `n20_bracket.stl`, `sensor_clamp.stl`) tetap dipertahankan utuh di folder ini (tidak ditimpa). Karena file asli berupa mesh biner hasil export (`STLB ATF 14.24.0.0`) tanpa source CAD, penyesuaian casing dibuat ulang secara parametrik yang rapi di **`nemo_v2_shell_adjusted.scad`**.

## Perbandingan Dimensi

| Part | Asli (`.stl`) | Revisi (`nemo_v2_shell_adjusted.scad`) | Alasan Perubahan |
|---|---|---|---|
| **Lebar Body (`X`)** | `54,0 mm` | **`54,0 mm`** *(tetap)* | Kompatibel dengan dudukan `n20_bracket.stl` |
| **Panjang Body (`Y`)** | `72,0 mm` | **`74,0 mm`** *(+2 mm)* | Ruang ekstra untuk kabel & speaker belakang Ø20 × 7,5 mm |
| **Tinggi Body (`Z`)** | `32,0 mm` (`Z=8..40`) | **`36,0 mm`** (`Z=8..44`, *-8 mm dari versi vertikal*) | PCB **IPS 1,3" ST7789** diputar **horizontal (`39,5 × 27,0 mm`)**, tetap lega untuk kabel & bibir *snap-fit* lid |
| **Jendela Layar** | Cutout lama | **`24,4 × 24,4 mm`** + pocket **`40,3 × 27,8 mm`** | Orientasi **horizontal** dengan 4 tiang baut M2 & sisa ±4,6 mm kiri-kanan untuk kabel/pin |
| **Speaker 3W 4Ω** | Belum ada | **Grille belakang bulat konsentris + ring Ø20,6 × 7,8 mm** | Dudukan pas untuk speaker terukur **Ø20 × 7,5 mm** (19 lubang bulat konsentris, `$fn=64`) |
| **Switch Daya** | Tidak ada / samping kanan | **Mini Rocker `13,5 × 9,0 mm` di tutup atas (`lid_v2`)** | Dipindah ke belakang-kanan lid, aman dari roda N20, TTP223 & ring speaker |
| **Lid (`lid_v2`)** | `54 × 72 × 2 mm` | **`54 × 74 × 2 mm`** + snap-fit lip | Area tipis **1,0 mm** untuk **TTP223** + lubang mic **Ø3,5 mm** + slot mini switch |
| **`n20_bracket.stl`** | `17,3 × 26,5 × 11,5 mm` | **Dipakai ulang 1:1** | Tidak perlu diubah |
| **`sensor_clamp.stl`** | `20,0 × 10,0 × 3,4 mm` | **Dipakai ulang 1:1** | Opsional / tidak perlu diubah |

## Cara Export ke STL (OpenSCAD)
Buka **`nemo_v2_shell_adjusted.scad`** di OpenSCAD (atau lewat CLI):

```powershell
# Export body baru
openscad -D 'PART="body"' -o body_v2.stl nemo_v2_shell_adjusted.scad

# Export lid baru
openscad -D 'PART="lid"' -o lid_v2.stl nemo_v2_shell_adjusted.scad
```

## Rekomendasi Cetak 3D (FDM)
- **Material:** PLA+ / PETG, layer height **`0.2 mm`**, infill **`20%`**, wall line **`3`**.
- **Orientasi:** Cetak `body_v2.stl` berdiri normal (bukaan lid di atas), `lid_v2.stl` rata di bed.
- **Support:** *Touching buildplate* saja untuk area cutout switch/USB-C jika diperlukan.
