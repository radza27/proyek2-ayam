<?php

return [
    'host'         => env('MQTT_HOST', '127.0.0.1'),
    'port'         => (int) env('MQTT_PORT', 8883),
    'username'     => env('MQTT_USERNAME'),
    'password'     => env('MQTT_PASSWORD'),
    'use_tls'      => (bool) env('MQTT_USE_TLS', true),
    'client_id'    => env('MQTT_CLIENT_ID', 'laravel-primafarm'),
    'topic_prefix' => env('MQTT_TOPIC_PREFIX', 'kandang'),

    // Jeda minimal (detik) antar baris sensor_logs. ESP32 kirim tiap ~5 detik,
    // tanpa jeda ini tabel bisa bertambah ~17 ribu baris per hari.
    'log_interval' => (int) env('MQTT_LOG_INTERVAL', 60),
];
