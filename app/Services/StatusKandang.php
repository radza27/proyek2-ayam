<?php

namespace App\Services;

use App\Models\BatasAmbang;

/**
 * Aturan status yang sama dengan PrimaFarmSeeder dan halaman dashboard/riwayat.
 */
class StatusKandang
{
    public function hitung(float $suhu, float $amonia, ?BatasAmbang $ambang): string
    {
        $suhuMin   = $ambang->suhuMin   ?? 24;
        $suhuMax   = $ambang->suhuMax   ?? 32;
        $amoniaMax = $ambang->amoniaMax ?? 20;

        if ($suhu > $suhuMax || $suhu < $suhuMin || $amonia > $amoniaMax) {
            return 'Kritis';
        }

        if ($suhu >= $suhuMax - 2 || $suhu <= $suhuMin + 1 || $amonia >= $amoniaMax * 0.75) {
            return 'Peringatan';
        }

        return 'Aman';
    }
}
