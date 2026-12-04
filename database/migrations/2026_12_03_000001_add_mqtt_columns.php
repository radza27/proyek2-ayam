<?php

use Illuminate\Database\Migrations\Migration;
use Illuminate\Database\Schema\Blueprint;
use Illuminate\Support\Facades\DB;
use Illuminate\Support\Facades\Schema;

return new class extends Migration {
    public function up(): void
    {
        Schema::table('sensor_logs', function (Blueprint $table) {
            $table->float('kelembapan')->nullable()->after('amonia');
        });

        Schema::table('alats', function (Blueprint $table) {
            $table->timestamp('last_seen_at')->nullable()->after('status');
        });

        // kunci = pengenal aktuator di MQTT: fan | lamp | roof
        Schema::table('aktuators', function (Blueprint $table) {
            $table->string('kunci', 10)->nullable()->after('nama');
        });

        DB::table('aktuators')->where('nama', 'like', '%Kipas%')->update(['kunci' => 'fan']);
        DB::table('aktuators')->where('nama', 'like', '%Lampu%')->update(['kunci' => 'lamp']);
        DB::table('aktuators')->where('nama', 'like', '%Atap%')->update(['kunci' => 'roof']);
    }

    public function down(): void
    {
        Schema::table('aktuators', fn (Blueprint $t) => $t->dropColumn('kunci'));
        Schema::table('alats', fn (Blueprint $t) => $t->dropColumn('last_seen_at'));
        Schema::table('sensor_logs', fn (Blueprint $t) => $t->dropColumn('kelembapan'));
    }
};
