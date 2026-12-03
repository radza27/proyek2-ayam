<?php

namespace App\Console\Commands;

use App\Models\Aktuator;
use App\Models\Alat;
use App\Models\SensorLog;
use App\Services\MqttService;
use App\Services\StatusKandang;
use Illuminate\Console\Command;
use Illuminate\Support\Facades\DB;
use Illuminate\Support\Facades\Log;
use Throwable;

class MqttListen extends Command
{
    protected $signature = 'mqtt:listen';
    protected $description = 'Dengarkan data ESP32 dari broker MQTT dan simpan ke database';

    public function handle(MqttService $mqtt, StatusKandang $status): int
    {
        $prefix = config('mqtt.topic_prefix');

        while (true) {
            try {
                $client = $mqtt->makeClient();
                $client->connect($mqtt->settings(), true);
                $this->info('Terhubung ke broker MQTT');

                // Berhenti dengan rapi saat Ctrl+C / supervisor stop (tidak tersedia di Windows)
                if (function_exists('pcntl_signal')) {
                    pcntl_async_signals(true);
                    pcntl_signal(SIGINT, fn () => $client->interrupt());
                    pcntl_signal(SIGTERM, fn () => $client->interrupt());
                }

                $client->subscribe("{$prefix}/+/sensor", function ($t, $msg, $retained, $w) use ($status) {
                    $this->safely(fn () => $this->onSensor((int) $w[0], $msg, $status));
                }, 0);

                $client->subscribe("{$prefix}/+/status", function ($t, $msg, $retained, $w) {
                    $this->safely(fn () => $this->onStatus((int) $w[0], $msg));
                }, 1);

                $client->subscribe("{$prefix}/+/availability", function ($t, $msg, $retained, $w) {
                    $this->safely(fn () => $this->onAvailability((int) $w[0], $msg));
                }, 1);

                $client->loop(true);   // blocking, keluar hanya saat interrupt()
                $client->disconnect();

                return self::SUCCESS;
            } catch (Throwable $e) {
                $this->error('MQTT error: ' . $e->getMessage() . ' (coba lagi 5 detik)');
                Log::error('MQTT listener: ' . $e->getMessage());
                sleep(5);
            }
        }
    }

    /** Satu pesan rusak tidak boleh mematikan listener; koneksi DB ditutup agar tidak "gone away". */
    private function safely(callable $fn): void
    {
        try {
            $fn();
        } catch (Throwable $e) {
            Log::error('MQTT handler: ' . $e->getMessage());
            $this->error($e->getMessage());
        } finally {
            DB::disconnect();
        }
    }

    private function decode(string $msg): ?array
    {
        $d = json_decode($msg, true);

        return is_array($d) ? $d : null;
    }

    private function onSensor(int $idAlat, string $msg, StatusKandang $status): void
    {
        $d = $this->decode($msg);
        $alat = Alat::find($idAlat);
        if (! $d || ! $alat) {
            $this->warn("Sensor dari alat #{$idAlat} diabaikan (payload/alat tidak valid)");

            return;
        }

        $alat->forceFill(['status' => true, 'last_seen_at' => now()])->save();

        // suhu & amonia wajib ada (kolom NOT NULL). Kalau DHT11/MQ135 gagal baca, ESP32 tidak mengirimnya.
        if (! is_numeric($d['temp'] ?? null) || ! is_numeric($d['nh3'] ?? null)) {
            $this->warn("Alat #{$idAlat}: pembacaan sensor tidak lengkap");

            return;
        }

        $suhu   = (float) $d['temp'];
        $amonia = (float) $d['nh3'];
        $level  = $status->hitung($suhu, $amonia, $alat->batasAmbang);

        $last = SensorLog::where('id_alat', $idAlat)->latest('created_at')->first();
        $umur = $last ? now()->getTimestamp() - $last->created_at->getTimestamp() : PHP_INT_MAX;

        // simpan tiap log_interval detik, atau lebih cepat (min 15 dtk) bila status berubah
        $simpan = $umur >= config('mqtt.log_interval')
            || ($umur >= 15 && $last->status !== $level);

        if (! $simpan) {
            return;
        }

        SensorLog::create([
            'id_alat'    => $idAlat,
            'suhu'       => $suhu,
            'amonia'     => $amonia,
            'kelembapan' => is_numeric($d['hum'] ?? null) ? (float) $d['hum'] : null,
            'status'     => $level,
        ]);
        $this->line(sprintf('[%s] alat #%d  %.1f°C  %.1f ppm  %s', now()->format('H:i:s'), $idAlat, $suhu, $amonia, $level));
    }

    /** ESP32 adalah sumber kebenaran status aktuator & mode auto/manual. */
    private function onStatus(int $idAlat, string $msg): void
    {
        $d = $this->decode($msg);
        if (! $d) {
            return;
        }

        foreach (['fan', 'lamp', 'roof'] as $kunci) {
            $akt = Aktuator::where('id_alat', $idAlat)->where('kunci', $kunci)->first();
            if (! $akt) {
                continue;
            }

            $ubah = [];
            if (isset($d[$kunci])) {
                $ubah['status'] = (bool) $d[$kunci];
            }
            if (isset($d['auto'][$kunci])) {
                $ubah['otomatisasi'] = (bool) $d['auto'][$kunci];
            }
            if ($ubah) {
                $akt->update($ubah);
            }
        }
    }

    private function onAvailability(int $idAlat, string $msg): void
    {
        Alat::where('id_alat', $idAlat)->update(['status' => trim($msg) === 'online']);
        $this->line("Alat #{$idAlat}: " . trim($msg));
    }
}
