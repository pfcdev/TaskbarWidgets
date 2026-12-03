<?php

declare(strict_types=1);

const TWIDGET_ROOT = __DIR__ . '/..';
const TWIDGET_PACKAGE_ROOT = __DIR__ . '/packages';

function widget_package_directory(string $widgetId): string
{
    return TWIDGET_PACKAGE_ROOT . '/' . $widgetId;
}

function widget_package_path(string $widgetId, string $packageName): string
{
    return widget_package_directory($widgetId) . '/' . basename($packageName);
}

function config(?string $key = null): mixed
{
    static $config;
    $config ??= require __DIR__ . '/config.php';

    return $key === null ? $config : ($config[$key] ?? null);
}

function database(): PDO
{
    static $pdo;
    if ($pdo instanceof PDO) {
        return $pdo;
    }

    $mysql = config('mysql');
    try {
        $dsn = sprintf(
            'mysql:host=%s;dbname=%s;charset=utf8mb4',
            $mysql['host'],
            $mysql['database']
        );
        $pdo = new PDO($dsn, $mysql['username'], $mysql['password'], [
            PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
            PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
            PDO::ATTR_EMULATE_PREPARES => false,
            PDO::ATTR_TIMEOUT => 2,
        ]);
        ensure_schema($pdo, 'mysql');
        $GLOBALS['twidget_db_driver'] = 'MySQL';
    } catch (Throwable $exception) {
        $sqlitePath = __DIR__ . '/storage/widget_library.sqlite';
        $pdo = new PDO('sqlite:' . $sqlitePath, null, null, [
            PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
            PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
        ]);
        $pdo->exec('PRAGMA journal_mode = WAL');
        $pdo->exec('PRAGMA busy_timeout = 5000');
        ensure_schema($pdo, 'sqlite');
        $GLOBALS['twidget_db_driver'] = 'SQLite (MySQL baglantisi kullanilamiyor)';
        $GLOBALS['twidget_db_error'] = $exception->getMessage();
    }

    return $pdo;
}

function ensure_schema(PDO $pdo, string $driver): void
{
    if ($driver === 'mysql') {
        $pdo->exec(
            'CREATE TABLE IF NOT EXISTS widget_access_logs (
                id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
                widget_id VARCHAR(64) NOT NULL,
                ip_address VARCHAR(45) NOT NULL,
                method VARCHAR(10) NOT NULL,
                status_code SMALLINT UNSIGNED NOT NULL,
                user_agent VARCHAR(500) NOT NULL DEFAULT \'\',
                referer VARCHAR(1000) NOT NULL DEFAULT \'\',
                requested_at DATETIME NOT NULL,
                INDEX idx_widget_requested (widget_id, requested_at),
                INDEX idx_requested (requested_at)
            ) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci'
        );
        $pdo->exec(
            'CREATE TABLE IF NOT EXISTS widget_login_attempts (
                ip_address VARCHAR(45) PRIMARY KEY,
                attempt_count SMALLINT UNSIGNED NOT NULL DEFAULT 0,
                first_attempt_at DATETIME NOT NULL,
                blocked_until DATETIME NULL
            ) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci'
        );
        $pdo->exec(
            'CREATE TABLE IF NOT EXISTS widget_download_logs (
                id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
                widget_id VARCHAR(64) NOT NULL,
                package_name VARCHAR(128) NOT NULL,
                ip_address VARCHAR(45) NOT NULL,
                user_agent VARCHAR(500) NOT NULL DEFAULT \'\',
                downloaded_at DATETIME NOT NULL,
                INDEX idx_download_widget_time (widget_id, downloaded_at),
                INDEX idx_download_time (downloaded_at)
            ) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci'
        );
        return;
    }

    $pdo->exec(
        'CREATE TABLE IF NOT EXISTS widget_access_logs (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            widget_id TEXT NOT NULL,
            ip_address TEXT NOT NULL,
            method TEXT NOT NULL,
            status_code INTEGER NOT NULL,
            user_agent TEXT NOT NULL DEFAULT \'\',
            referer TEXT NOT NULL DEFAULT \'\',
            requested_at TEXT NOT NULL
        )'
    );
    $pdo->exec('CREATE INDEX IF NOT EXISTS idx_widget_requested ON widget_access_logs(widget_id, requested_at)');
    $pdo->exec('CREATE INDEX IF NOT EXISTS idx_requested ON widget_access_logs(requested_at)');
    $pdo->exec(
        'CREATE TABLE IF NOT EXISTS widget_login_attempts (
            ip_address TEXT PRIMARY KEY,
            attempt_count INTEGER NOT NULL DEFAULT 0,
            first_attempt_at TEXT NOT NULL,
            blocked_until TEXT NULL
        )'
    );
    $pdo->exec(
        'CREATE TABLE IF NOT EXISTS widget_download_logs (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            widget_id TEXT NOT NULL,
            package_name TEXT NOT NULL,
            ip_address TEXT NOT NULL,
            user_agent TEXT NOT NULL DEFAULT \'\',
            downloaded_at TEXT NOT NULL
        )'
    );
    $pdo->exec('CREATE INDEX IF NOT EXISTS idx_download_widget_time ON widget_download_logs(widget_id, downloaded_at)');
    $pdo->exec('CREATE INDEX IF NOT EXISTS idx_download_time ON widget_download_logs(downloaded_at)');
}

function database_label(): string
{
    database();
    return (string) ($GLOBALS['twidget_db_driver'] ?? 'Bilinmiyor');
}

function now_utc(): string
{
    return gmdate('Y-m-d H:i:s');
}

function client_ip(): string
{
    $proxyIp = '';
    foreach (['HTTP_X_REAL_IP', 'REMOTE_ADDR'] as $key) {
        $value = trim((string) ($_SERVER[$key] ?? ''));
        if (filter_var($value, FILTER_VALIDATE_IP)) {
            $proxyIp = $value;
            break;
        }
    }

    // Cloudflare bu basliklari kendisi yazar. Yalnizca baglanan sunucu resmi
    // Cloudflare aglarindaysa guven; boylece origin'e dogrudan gelen sahte
    // CF-Connecting-IP basliklari kabul edilmez.
    if ($proxyIp !== '' && is_cloudflare_ip($proxyIp)) {
        foreach (['HTTP_CF_CONNECTING_IPV6', 'HTTP_CF_CONNECTING_IP'] as $key) {
            $visitorIp = trim((string) ($_SERVER[$key] ?? ''));
            if (filter_var($visitorIp, FILTER_VALIDATE_IP)) {
                return $visitorIp;
            }
        }
    }

    return $proxyIp !== '' ? $proxyIp : '0.0.0.0';
}

function is_cloudflare_ip(string $ip): bool
{
    // Kaynak: https://www.cloudflare.com/ips/ (2026-07-16 tarihinde kontrol edildi)
    static $ranges = [
        '103.21.244.0/22',
        '103.22.200.0/22',
        '103.31.4.0/22',
        '104.16.0.0/13',
        '104.24.0.0/14',
        '108.162.192.0/18',
        '131.0.72.0/22',
        '141.101.64.0/18',
        '162.158.0.0/15',
        '172.64.0.0/13',
        '173.245.48.0/20',
        '188.114.96.0/20',
        '190.93.240.0/20',
        '197.234.240.0/22',
        '198.41.128.0/17',
        '2400:cb00::/32',
        '2606:4700::/32',
        '2803:f800::/32',
        '2405:b500::/32',
        '2405:8100::/32',
        '2a06:98c0::/29',
        '2c0f:f248::/32',
    ];

    foreach ($ranges as $range) {
        if (ip_in_cidr($ip, $range)) {
            return true;
        }
    }
    return false;
}

function ip_in_cidr(string $ip, string $cidr): bool
{
    [$network, $prefixLength] = explode('/', $cidr, 2);
    $ipBytes = @inet_pton($ip);
    $networkBytes = @inet_pton($network);
    if ($ipBytes === false || $networkBytes === false || strlen($ipBytes) !== strlen($networkBytes)) {
        return false;
    }

    $prefix = (int) $prefixLength;
    $maximumBits = strlen($ipBytes) * 8;
    if ($prefix < 0 || $prefix > $maximumBits) {
        return false;
    }

    $fullBytes = intdiv($prefix, 8);
    if ($fullBytes > 0 && substr($ipBytes, 0, $fullBytes) !== substr($networkBytes, 0, $fullBytes)) {
        return false;
    }

    $remainingBits = $prefix % 8;
    if ($remainingBits === 0) {
        return true;
    }

    $mask = (0xFF << (8 - $remainingBits)) & 0xFF;
    return (ord($ipBytes[$fullBytes]) & $mask) === (ord($networkBytes[$fullBytes]) & $mask);
}

function clipped_header(string $key, int $maxLength): string
{
    $value = trim((string) ($_SERVER[$key] ?? ''));
    return mb_substr($value, 0, $maxLength, 'UTF-8');
}

function log_info_request(string $widgetId, int $statusCode): void
{
    try {
        $statement = database()->prepare(
            'INSERT INTO widget_access_logs
             (widget_id, ip_address, method, status_code, user_agent, referer, requested_at)
             VALUES (:widget_id, :ip_address, :method, :status_code, :user_agent, :referer, :requested_at)'
        );
        $statement->execute([
            ':widget_id' => $widgetId,
            ':ip_address' => client_ip(),
            ':method' => mb_substr((string) ($_SERVER['REQUEST_METHOD'] ?? 'GET'), 0, 10),
            ':status_code' => $statusCode,
            ':user_agent' => clipped_header('HTTP_USER_AGENT', 500),
            ':referer' => clipped_header('HTTP_REFERER', 1000),
            ':requested_at' => now_utc(),
        ]);
    } catch (Throwable $exception) {
        error_log('TWidget access log error: ' . $exception->getMessage());
    }
}

function log_widget_download(string $widgetId, string $packageName): void
{
    try {
        $statement = database()->prepare(
            'INSERT INTO widget_download_logs
             (widget_id, package_name, ip_address, user_agent, downloaded_at)
             VALUES (:widget_id, :package_name, :ip_address, :user_agent, :downloaded_at)'
        );
        $statement->execute([
            ':widget_id' => $widgetId,
            ':package_name' => mb_substr($packageName, 0, 128),
            ':ip_address' => client_ip(),
            ':user_agent' => clipped_header('HTTP_USER_AGENT', 500),
            ':downloaded_at' => now_utc(),
        ]);
    } catch (Throwable $exception) {
        error_log('TWidget download log error: ' . $exception->getMessage());
    }
}

function read_widget_ids(): array
{
    $path = TWIDGET_ROOT . '/index.json';
    $contents = is_file($path) ? file_get_contents($path) : '{}';
    $index = json_decode((string) $contents, true);
    if (!is_array($index)) {
        return [];
    }

    // Eski duz dizi formati bir gecis kolayligi olarak okunabilir.
    $ids = isset($index['widgets']) && is_array($index['widgets']) ? $index['widgets'] : $index;

    return array_values(array_filter($ids, static fn ($id): bool =>
        is_string($id) && widget_id_is_valid($id)
    ));
}

function widget_id_is_valid(string $widgetId): bool
{
    return preg_match('/^[a-z0-9][a-z0-9._-]{0,63}$/', $widgetId) === 1
        && $widgetId !== 'radmin';
}

function validate_widget_manifest(array $manifest): array
{
    if (($manifest['schemaVersion'] ?? null) !== 1) {
        throw new RuntimeException('info.json schemaVersion degeri 1 olmali.');
    }

    $id = $manifest['id'] ?? null;
    $version = $manifest['version'] ?? null;
    $displayName = $manifest['displayName'] ?? null;
    $description = $manifest['description'] ?? null;
    $author = $manifest['author'] ?? null;
    $category = $manifest['category'] ?? null;
    $package = $manifest['package'] ?? null;
    $sha256 = $manifest['sha256'] ?? null;
    $permissions = $manifest['permissions'] ?? null;

    if (!is_string($id) || !widget_id_is_valid($id)) {
        throw new RuntimeException('info.json icindeki widget kimligi gecersiz.');
    }
    if (!is_string($version) || trim($version) === '' || mb_strlen($version) > 40) {
        throw new RuntimeException('info.json icindeki surum gecersiz.');
    }
    if (!is_string($displayName) || trim($displayName) === '' || mb_strlen($displayName) > 120) {
        throw new RuntimeException('info.json icindeki displayName gecersiz.');
    }
    if (!is_string($description) || mb_strlen($description) > 2000) {
        throw new RuntimeException('info.json icindeki aciklama gecersiz.');
    }
    if (!is_array($author) || !is_string($author['name'] ?? null) || trim($author['name']) === '' || mb_strlen($author['name']) > 120) {
        throw new RuntimeException('info.json icindeki gelistirici bilgisi gecersiz.');
    }
    $website = $author['website'] ?? '';
    if (!is_string($website) || ($website !== '' && (filter_var($website, FILTER_VALIDATE_URL) === false || !in_array(parse_url($website, PHP_URL_SCHEME), ['http', 'https'], true)))) {
        throw new RuntimeException('info.json icindeki gelistirici sitesi gecersiz.');
    }
    if (!is_string($category) || trim($category) === '' || mb_strlen($category) > 80) {
        throw new RuntimeException('info.json icindeki kategori gecersiz.');
    }
    if (!is_string($package) || preg_match('/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}\.twidget$/i', $package) !== 1) {
        throw new RuntimeException('info.json icindeki package alani gecerli bir .twidget dosya adi olmali.');
    }
    if (!is_string($sha256) || preg_match('/^[a-fA-F0-9]{64}$/', $sha256) !== 1) {
        throw new RuntimeException('info.json icindeki sha256 degeri gecersiz.');
    }
    if (!is_array($permissions)) {
        throw new RuntimeException('info.json icindeki permissions alani bir nesne olmali.');
    }
    $systemMetricsValue = $permissions['systemMetrics'] ?? [];
    if (is_string($systemMetricsValue)) {
        // Tek elemanli diziler bazi ZIP/JSON ureticilerinde metne indirgenebiliyor.
        $systemMetrics = preg_split('/[\s,]+/', trim($systemMetricsValue)) ?: [];
    } elseif (is_array($systemMetricsValue)) {
        $systemMetrics = array_values($systemMetricsValue);
    } else {
        throw new RuntimeException('info.json icindeki systemMetrics alani gecersiz.');
    }

    $systemMetrics = array_values(array_unique(array_filter(array_map(
        static fn ($metric): mixed => is_string($metric) ? strtolower(trim($metric)) : $metric,
        $systemMetrics
    ), static fn ($metric): bool => $metric !== '')));
    if (count($systemMetrics) > 20) {
        throw new RuntimeException('info.json icinde en fazla 20 systemMetrics degeri olabilir.');
    }
    foreach ($systemMetrics as $metric) {
        if (!is_string($metric) || preg_match('/^[a-z][a-z0-9_-]{0,39}$/', $metric) !== 1) {
            throw new RuntimeException('info.json icindeki bir sistem metrigi gecersiz.');
        }
    }

    // Diskte ve API yanitinda her zaman tek, kanonik info.json semasi kullan.
    // ZIP icindeki bilinmeyen alanlar burada bilerek tasinmaz.
    return [
        'schemaVersion' => 1,
        'id' => $id,
        'version' => $version,
        'displayName' => $displayName,
        'description' => $description,
        'author' => [
            'name' => $author['name'],
            'website' => $website,
        ],
        'category' => $category,
        'package' => $package,
        'sha256' => strtolower($sha256),
        'permissions' => [
            'systemMetrics' => array_values(array_unique($systemMetrics)),
        ],
    ];
}

function zip_entry_name_is_safe(string $name): bool
{
    if ($name === '' || str_contains($name, "\0") || str_contains($name, '\\') || str_starts_with($name, '/') || preg_match('/^[A-Za-z]:/', $name)) {
        return false;
    }

    foreach (explode('/', rtrim($name, '/')) as $segment) {
        if ($segment === '' || $segment === '.' || $segment === '..') {
            return false;
        }
    }
    return true;
}

function atomic_write_json(string $path, mixed $data): void
{
    $json = json_encode($data, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE | JSON_THROW_ON_ERROR) . "\n";
    $temporary = $path . '.tmp-' . bin2hex(random_bytes(6));
    if (file_put_contents($temporary, $json, LOCK_EX) === false) {
        throw new RuntimeException('JSON gecici dosyasi yazilamadi.');
    }
    @chmod($temporary, 0644);
    if (!rename($temporary, $path)) {
        @unlink($temporary);
        throw new RuntimeException('JSON dosyasi etkinlestirilemedi.');
    }
}

function rebuild_index(): array
{
    $ids = [];
    $entries = scandir(TWIDGET_ROOT);
    if ($entries === false) {
        throw new RuntimeException('Kutuphane klasoru okunamadi.');
    }

    foreach ($entries as $entry) {
        if (!widget_id_is_valid($entry)) {
            continue;
        }
        $directory = TWIDGET_ROOT . '/' . $entry;
        if (is_dir($directory) && is_file($directory . '/info.json')) {
            $ids[] = $entry;
        }
    }
    sort($ids, SORT_STRING);
    atomic_write_json(TWIDGET_ROOT . '/index.json', [
        'schemaVersion' => 1,
        'widgets' => $ids,
    ]);

    return $ids;
}

function start_admin_session(): void
{
    if (session_status() === PHP_SESSION_ACTIVE) {
        return;
    }
    session_name('twidget_radmin');
    session_set_cookie_params([
        'lifetime' => 0,
        'path' => '/twidget_library/radmin/',
        'secure' => !empty($_SERVER['HTTPS']) || (($_SERVER['HTTP_X_FORWARDED_PROTO'] ?? '') === 'https'),
        'httponly' => true,
        'samesite' => 'Strict',
    ]);
    session_start();
}

function is_admin(): bool
{
    start_admin_session();
    return isset($_SESSION['admin_authenticated_at']);
}

function csrf_token(): string
{
    start_admin_session();
    if (empty($_SESSION['csrf_token'])) {
        $_SESSION['csrf_token'] = bin2hex(random_bytes(32));
    }
    return $_SESSION['csrf_token'];
}

function verify_csrf(): void
{
    $given = (string) ($_POST['csrf_token'] ?? '');
    if ($given === '' || !hash_equals(csrf_token(), $given)) {
        throw new RuntimeException('Oturum dogrulamasi basarisiz. Sayfayi yenileyip tekrar deneyin.');
    }
}

function login_block_seconds(string $ip): int
{
    $statement = database()->prepare('SELECT attempt_count, first_attempt_at, blocked_until FROM widget_login_attempts WHERE ip_address = :ip');
    $statement->execute([':ip' => $ip]);
    $row = $statement->fetch();
    if (!$row) {
        return 0;
    }
    if (!empty($row['blocked_until'])) {
        return max(0, strtotime($row['blocked_until'] . ' UTC') - time());
    }
    return 0;
}

function register_failed_login(string $ip): void
{
    $pdo = database();
    $statement = $pdo->prepare('SELECT attempt_count, first_attempt_at FROM widget_login_attempts WHERE ip_address = :ip');
    $statement->execute([':ip' => $ip]);
    $row = $statement->fetch();
    $now = time();
    $count = 1;
    $first = now_utc();
    if ($row && strtotime($row['first_attempt_at'] . ' UTC') >= $now - 900) {
        $count = (int) $row['attempt_count'] + 1;
        $first = $row['first_attempt_at'];
    }
    $blockedUntil = $count >= 5 ? gmdate('Y-m-d H:i:s', $now + 900) : null;

    if ($row) {
        $update = $pdo->prepare(
            'UPDATE widget_login_attempts SET attempt_count = :count, first_attempt_at = :first, blocked_until = :blocked WHERE ip_address = :ip'
        );
        $update->execute([':count' => $count, ':first' => $first, ':blocked' => $blockedUntil, ':ip' => $ip]);
    } else {
        $insert = $pdo->prepare(
            'INSERT INTO widget_login_attempts (ip_address, attempt_count, first_attempt_at, blocked_until)
             VALUES (:ip, :count, :first, :blocked)'
        );
        $insert->execute([':ip' => $ip, ':count' => $count, ':first' => $first, ':blocked' => $blockedUntil]);
    }
}

function clear_failed_logins(string $ip): void
{
    $statement = database()->prepare('DELETE FROM widget_login_attempts WHERE ip_address = :ip');
    $statement->execute([':ip' => $ip]);
}

function e(mixed $value): string
{
    return htmlspecialchars((string) $value, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8');
}

function format_bytes(int $bytes): string
{
    if ($bytes >= 1048576) {
        return number_format($bytes / 1048576, 2, ',', '.') . ' MB';
    }
    if ($bytes >= 1024) {
        return number_format($bytes / 1024, 1, ',', '.') . ' KB';
    }
    return $bytes . ' B';
}
