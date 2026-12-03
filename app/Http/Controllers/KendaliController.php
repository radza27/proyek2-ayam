<?php

namespace App\Http\Controllers;

use App\Models\Aktuator;
use App\Services\MqttService;

class KendaliController extends Controller
{
    public function index() {
        $aktuators = Aktuator::all();
        return view('aktuator', compact('aktuators'));
    }

    /**
     * Saklar ON/OFF = kendali manual untuk aktuator itu.
     * ESP32 berhenti memakai logika otomatis untuk aktuator tersebut sampai dikembalikan ke auto.
     */
    public function toggle($id, MqttService $mqtt) {
        $aktuator = Aktuator::findOrFail($id);
        $baru = ! $aktuator->status;

        if (! $this->kirim($aktuator, $baru ? 1 : 0, $mqtt)) {
            return back()->with('error', 'Perintah gagal dikirim ke perangkat. Status tidak diubah.');
        }

        // optimistis; status sebenarnya dikoreksi oleh pesan kandang/{id}/status dari ESP32
        $aktuator->update(['status' => $baru, 'otomatisasi' => false]);

        return back()->with('success', "{$aktuator->nama} diubah ke " . ($baru ? 'ON' : 'OFF') . ' (mode manual).');
    }

    public function otomatis($id, MqttService $mqtt) {
        $aktuator = Aktuator::findOrFail($id);

        if (! $this->kirim($aktuator, 'auto', $mqtt)) {
            return back()->with('error', 'Perintah gagal dikirim ke perangkat.');
        }

        $aktuator->update(['otomatisasi' => true]);

        return back()->with('success', "{$aktuator->nama} dikembalikan ke mode otomatis.");
    }

    private function kirim(Aktuator $aktuator, int|string $nilai, MqttService $mqtt): bool {
        if (! $aktuator->kunci) {
            return false;
        }

        // tidak retained: perintah lama tidak boleh dieksekusi ulang saat ESP32 reconnect
        return $mqtt->publish($mqtt->topic($aktuator->id_alat, 'cmd'), [$aktuator->kunci => $nilai], false);
    }
}
