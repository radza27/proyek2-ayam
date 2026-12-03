<?php

namespace App\Http\Controllers;

use App\Models\Alat;
use App\Models\BatasAmbang;
use App\Services\MqttService;
use Illuminate\Http\Request;

class BatasAmbangController extends Controller
{
    public function index() {
        $ambang = BatasAmbang::first();
        return view('pengaturan', compact('ambang'));
    }

    public function update(Request $request, MqttService $mqtt) {
        $data = $request->validate([
            'suhuMin'   => 'required|numeric|between:0,50',   // DHT11 mengukur 0-50 °C
            'suhuMax'   => ['required', 'numeric', 'between:0,50', function ($attr, $val, $fail) use ($request) {
                // jarak minimal agar kipas & lampu tidak bisa aktif bersamaan (hysteresis ESP32 = 1 °C)
                if ((float) $val < (float) $request->suhuMin + 2) {
                    $fail('Suhu maksimum minimal 2 °C di atas suhu minimum.');
                }
            }],
            'amoniaMax' => 'required|numeric|min:1|max:100',
        ]);

        $alat = Alat::first();
        if (! $alat) {
            return back()->withErrors(['alat' => 'Belum ada perangkat terdaftar.']);
        }

        $ambang = BatasAmbang::updateOrCreate(['id_alat' => $alat->id_alat], $data);

        // retained: ESP32 yang baru menyala / reconnect langsung menerima ambang terakhir
        $terkirim = $mqtt->publish($mqtt->topic($alat->id_alat, 'config'), [
            'nh3_max'  => (float) $ambang->amoniaMax,
            'temp_min' => (float) $ambang->suhuMin,
            'temp_max' => (float) $ambang->suhuMax,
        ], true);

        return $terkirim
            ? back()->with('success', 'Ambang batas diperbarui dan dikirim ke perangkat.')
            : back()->with('warning', 'Ambang batas tersimpan, tetapi belum terkirim ke perangkat (broker MQTT tidak terjangkau). Coba simpan ulang.');
    }
}
