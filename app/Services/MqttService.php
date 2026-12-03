<?php

namespace App\Services;

use Illuminate\Support\Facades\Log;
use PhpMqtt\Client\ConnectionSettings;
use PhpMqtt\Client\MqttClient;
use Throwable;

class MqttService
{
    /** Topik per perangkat: kandang/{id_alat}/{sensor|status|config|cmd|availability} */
    public function topic(int $idAlat, string $suffix): string
    {
        return config('mqtt.topic_prefix') . "/{$idAlat}/{$suffix}";
    }

    public function makeClient(string $idSuffix = ''): MqttClient
    {
        return new MqttClient(
            config('mqtt.host'),
            config('mqtt.port'),
            config('mqtt.client_id') . $idSuffix,
            MqttClient::MQTT_3_1_1
        );
    }

    public function settings(): ConnectionSettings
    {
        return (new ConnectionSettings())
            ->setUsername(config('mqtt.username'))
            ->setPassword(config('mqtt.password'))
            ->setUseTls((bool) config('mqtt.use_tls'))
            ->setKeepAliveInterval(30)
            ->setConnectTimeout(5);
    }

    /**
     * Publish singkat dari request web: konek, kirim, putus.
     * Mengembalikan false (tanpa melempar error) kalau broker tidak terjangkau,
     * supaya halaman dashboard tidak crash.
     */
    public function publish(string $topic, array $payload, bool $retain = false): bool
    {
        try {
            // client id harus unik, kalau sama dengan listener, broker akan memutus salah satunya
            $client = $this->makeClient('-pub-' . bin2hex(random_bytes(3)));
            $client->connect($this->settings(), true);
            $client->publish($topic, json_encode($payload), MqttClient::QOS_AT_LEAST_ONCE, $retain);
            $client->loop(true, true, 3);   // tunggu PUBACK maksimal 3 detik
            $client->disconnect();

            return true;
        } catch (Throwable $e) {
            Log::error('MQTT publish gagal: ' . $e->getMessage(), ['topic' => $topic]);

            return false;
        }
    }
}
