// ============================================================================
// Nemo v2.0 - Compact Parametric 3D Shell (OpenSCAD)
// Compatible with existing n20_bracket.stl (Z=[-3.5, 8.0]) & sensor_clamp.stl
// Adjusted for:
//   - IPS TFT 1.3" ST7789 240x240 HORIZONTAL (PCB 39.5 x 27.0 mm, active 23 x 23 mm)
//   - Speaker 3W 4 Ohm (Ø20.0 x 7.5 mm round driver, concentric round grille)
//   - INMP441 MEMS Mic (acoustic port on lid)
//   - TTP223 Touch Sensor (1.0 mm thin capacitive zone on lid)
//   - Mini Rocker Switch KCD11 (13.5 x 9.0 mm on lid) + USB-C Charging Port
// ============================================================================

$fn = 48;

// Pilih part yang mau di-export: "body" | "lid" | "both"
PART = "both";

// --- Dimensi Utama (compact + ruang ekstra untuk kabel) ---
BODY_W       = 54.0;   // Lebar luar (X: -27..+27) — sama dengan body.stl asli
BODY_D       = 74.0;   // Panjang luar (Y: -67..+7) — +2 mm dari asli untuk lega kabel
BODY_H       = 36.0;   // Tinggi luar (Z: 8..44) — turun 8 mm dari versi vertikal (44 mm)
WALL         = 2.2;    // Tebal dinding standar
CORNER_R     = 5.0;    // Radius sudut casing
BASE_Z       = 8.0;    // Dudukan atas n20_bracket.stl asli
LID_H        = 2.0;    // Tebal tutup (sama dengan lid.stl asli)

// --- Layar IPS 1.3" ST7789 (EasyWare.ID, DIPASANG HORIZONTAL) ---
IPS_ACT_W    = 24.4;   // Area aktif 23 mm + toleransi 0.7 mm/sisi
IPS_ACT_H    = 24.4;
IPS_PCB_W    = 40.3;   // Panjang PCB 39.5 mm + clearance 0.8 mm (mendatar sepanjang X)
IPS_PCB_H    = 27.8;   // Lebar PCB 27.0 mm + clearance 0.8 mm (tinggi sepanjang Z)
IPS_POCKET_D = 1.6;    // Kedalaman cekungan bezel depan untuk PCB

// --- Speaker 3W 4 Ohm (ukuran terukur: Ø20.0 x 7.5 mm) ---
SPK_DIA      = 20.6;   // Ø20.0 mm + toleransi 0.6 mm
SPK_DEPTH    = 7.5;    // Tebal/tinggi speaker 7.5 mm
SPK_RING_OD  = 24.4;   // Ring penahan magnet/baffle dalam
SPK_RING_H   = 7.8;    // Sedikit lebih dalam dari 7.5 mm agar speaker duduk mantap
SPK_Z_OFFSET = 14.8;   // Jarak pusat speaker dari atas body (aman dari USB-C & bibir lid)

// --- Port & Sensor ---
MIC_PORT_DIA = 3.5;    // Lubang akustik INMP441
TOUCH_THIN_H = 1.0;    // Tebal dinding atas di area TTP223 agar responsif
SW_W         = 13.5;   // Cutout Mini Rocker Switch (KCD11, di tutup atas/lid)
SW_H         = 9.0;    // Ubah sesuai ukuran terukur switch jika berbeda
USBC_W       = 10.5;   // Cutout port charge USB-C
USBC_H       = 4.8;

module rounded_box(w, d, h, r) {
    hull() {
        for (sx = [-1, 1], sy = [-1, 1]) {
            translate([sx * (w/2 - r), sy * (d/2 - r), 0])
                cylinder(r = r, h = h);
        }
    }
}

module speaker_grille_2d(hole_r = 1.15) {
    // Pola lingkaran konsentris agar kisi-kisi terlihat bulat rapi
    circle(r = hole_r, $fn = 64);
    for (i = [0 : 5]) {
        rotate([0, 0, i * 60])
            translate([3.4, 0]) circle(r = hole_r, $fn = 64);
    }
    for (i = [0 : 11]) {
        rotate([0, 0, i * 30])
            translate([6.8, 0]) circle(r = hole_r, $fn = 64);
    }
}

module body_v2() {
    y_center = -BODY_D/2 + 7.0; // sejajar referensi Y belakang body.stl asli (Y=+7)

    difference() {
        // Casing luar solid
        translate([0, y_center, BASE_Z])
            rounded_box(BODY_W, BODY_D, BODY_H, CORNER_R);

        // Rongga dalam (berlubang di atas untuk lid)
        translate([0, y_center, BASE_Z + WALL])
            rounded_box(BODY_W - 2*WALL, BODY_D - 2*WALL, BODY_H + 1.0, max(1.5, CORNER_R - WALL));

        // 1. Cutout jendela layar IPS 240x240 di sisi depan
        translate([0, y_center - BODY_D/2 - 0.5, BASE_Z + BODY_H/2])
            rotate([-90, 0, 0])
                translate([-IPS_ACT_W/2, -IPS_ACT_H/2, 0])
                    cube([IPS_ACT_W, IPS_ACT_H, WALL + 2.0]);

        // Cekungan dalam untuk PCB IPS 39.5 x 27.0 mm (dipasang HORIZONTAL)
        translate([0, y_center - BODY_D/2 + WALL - IPS_POCKET_D, BASE_Z + (BODY_H - IPS_PCB_H)/2])
            translate([-IPS_PCB_W/2, 0, 0])
                cube([IPS_PCB_W, IPS_POCKET_D + 0.5, IPS_PCB_H]);

        // 2. Grille suara Speaker Ø20 x 7.5 mm di sisi belakang (Y = +7)
        translate([0, y_center + BODY_D/2 + 0.5, BASE_Z + BODY_H - SPK_Z_OFFSET])
            rotate([90, 0, 0])
                linear_extrude(height = WALL + 2.0)
                    speaker_grille_2d(hole_r = 1.15);

        // 3. Cutout USB-C Charger di sisi belakang bawah (switch dipindah ke lid atas)
        translate([0, y_center + BODY_D/2 + 0.5, BASE_Z + 5.0])
            rotate([90, 0, 0])
                hull() {
                    translate([-(USBC_W/2 - USBC_H/2), 0, 0]) cylinder(r = USBC_H/2, h = WALL + 2.0);
                    translate([ (USBC_W/2 - USBC_H/2), 0, 0]) cylinder(r = USBC_H/2, h = WALL + 2.0);
                }

        // 4. Slot kabel motor N20 ke bawah (kompatibel n20_bracket.stl)
        for (sx = [-1, 1]) {
            translate([sx * 14.0, y_center + 18.0, BASE_Z - 0.5])
                cylinder(r = 3.2, h = WALL + 1.5);
        }
    }

    // Ring dudukan internal Speaker Ø20 x 7.5 mm di dinding belakang bagian dalam
    translate([0, y_center + BODY_D/2 - WALL - SPK_RING_H, BASE_Z + BODY_H - SPK_Z_OFFSET])
        rotate([-90, 0, 0])
            difference() {
                cylinder(d = SPK_RING_OD, h = SPK_RING_H);
                translate([0, 0, -0.5]) cylinder(d = SPK_DIA, h = SPK_RING_H + 1.0);
            }

    // 4 Tiang penyangga PCB IPS ST7789 (sudut kiri/kanan, orientasi horizontal)
    for (sx = [-1, 1], sz = [-1, 1]) {
        translate([
            sx * (IPS_PCB_W/2 - 2.0),
            y_center - BODY_D/2 + WALL,
            BASE_Z + BODY_H/2 + sz * (IPS_PCB_H/2 - 1.5)
        ])
        rotate([-90, 0, 0])
            difference() {
                cylinder(d = 4.0, h = 3.2);
                translate([0, 0, -0.2]) cylinder(d = 1.6, h = 3.8); // baut self-tapping M1.7/M2
            }
    }
}

module lid_v2() {
    y_center = -BODY_D/2 + 7.0;
    lip_tol = 0.35;

    translate([0, y_center, BASE_Z + BODY_H]) {
        difference() {
            union() {
                // Tutup atas utama
                rounded_box(BODY_W, BODY_D, LID_H, CORNER_R);
                // Bibir snap-fit bagian dalam
                translate([0, 0, -2.0])
                    difference() {
                        rounded_box(BODY_W - 2*WALL - 2*lip_tol, BODY_D - 2*WALL - 2*lip_tol, 2.0, max(1.0, CORNER_R - WALL));
                        translate([0, 0, -0.2])
                            rounded_box(BODY_W - 2*WALL - 2*lip_tol - 2.8, BODY_D - 2*WALL - 2*lip_tol - 2.8, 2.4, max(0.8, CORNER_R - WALL - 1.4));
                    }
            }

            // Area tipis TTP223 (sentuh kapasitif di bagian depan-tengah tutup)
            translate([-9.0, -14.0, -0.1])
                cube([18.0, 14.0, LID_H - TOUCH_THIN_H + 0.1]);

            // Lubang akustik mic INMP441 (depan-kiri tutup)
            translate([-15.0, -22.0, -0.5])
                cylinder(d = MIC_PORT_DIA, h = LID_H + 1.0);

            // Cutout Mini Rocker Switch di belakang-kanan tutup (aman dari TTP223 & speaker)
            translate([12.0, 16.0, -0.5])
                translate([-SW_W/2, -SW_H/2, 0])
                    cube([SW_W, SW_H, LID_H + 1.0]);
        }
    }
}

if (PART == "body") {
    body_v2();
} else if (PART == "lid") {
    lid_v2();
} else {
    body_v2();
    translate([0, 0, 8.0]) lid_v2(); // preview sedikit terangkat
}
