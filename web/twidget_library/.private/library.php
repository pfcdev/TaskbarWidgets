<?php

declare(strict_types=1);

require_once __DIR__ . '/bootstrap.php';

const TASKBAR_WIDGETS_RELEASES = 'https://github.com/pfcdev/TaskbarWidgets/releases/latest';

function valid_app_version(mixed $version): bool
{
    return is_string($version) && preg_match('/^(?:0|[1-9][0-9]{0,4})\.(?:0|[1-9][0-9]{0,4})\.(?:0|[1-9][0-9]{0,4})$/D', $version) === 1;
}

function request_app_version(): string
{
    $version = $_SERVER['HTTP_X_TASKBARWIDGETS_VERSION'] ?? '';
    return valid_app_version($version) ? $version : '';
}

function library_database(): PDO
{
    $pdo = database();
    if ($pdo->getAttribute(PDO::ATTR_DRIVER_NAME) !== 'mysql' && config('library_allow_sqlite') !== true) {
        throw new RuntimeException('Kütüphane veritabanı kullanılamıyor.');
    }
    return $pdo;
}

function initialize_library_schema(PDO $pdo): void
{
    $driver = $pdo->getAttribute(PDO::ATTR_DRIVER_NAME);
    $engine = $driver === 'mysql' ? ' ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci' : '';
    $reportIndexes = $driver === 'mysql' ? ', INDEX idx_report_time (received_at),
        INDEX idx_installation_time (installation_id, received_at)' : '';
    $pdo->exec('CREATE TABLE IF NOT EXISTS widget_library_versions (
        app_version VARCHAR(20) PRIMARY KEY,
        enabled INT NOT NULL,
        changed_at VARCHAR(19) NOT NULL
    )' . $engine);
    $pdo->exec('CREATE TABLE IF NOT EXISTS widget_telemetry_reports (
        report_id CHAR(32) PRIMARY KEY,
        installation_id CHAR(32) NOT NULL,
        app_version VARCHAR(20) NOT NULL,
        windows_version VARCHAR(40) NOT NULL,
        app_seconds INT NOT NULL,
        ram_mib DOUBLE NULL,
        cpu_percent DOUBLE NULL,
        error_count INT NOT NULL,
        errors_json TEXT NOT NULL,
        received_at VARCHAR(19) NOT NULL ' . $reportIndexes . '
    )' . $engine);
    $pdo->exec('CREATE TABLE IF NOT EXISTS widget_telemetry_usage (
        report_id CHAR(32) NOT NULL,
        widget_id VARCHAR(128) NOT NULL,
        enabled_seconds INT NOT NULL,
        active_seconds INT NOT NULL,
        PRIMARY KEY (report_id, widget_id),
        FOREIGN KEY (report_id) REFERENCES widget_telemetry_reports (report_id)
    )' . $engine);
    if ($driver === 'mysql') {
        $width = $pdo->query("SELECT character_maximum_length FROM information_schema.columns
            WHERE table_schema = DATABASE() AND table_name = 'widget_telemetry_usage' AND column_name = 'widget_id'")->fetchColumn();
        if ($width !== false && (int) $width < 128) {
            $pdo->exec('ALTER TABLE widget_telemetry_usage MODIFY widget_id VARCHAR(128) NOT NULL');
        }
    }
    // A first-run default is inserted once. An administrator can disable it afterwards.
    $initial = $driver === 'mysql' ? 'INSERT IGNORE' : 'INSERT OR IGNORE';
    $stmt = $pdo->prepare($initial . ' INTO widget_library_versions VALUES (?, 1, ?)');
    $stmt->execute(['0.5.38', now_utc()]);
}

function version_supported(string $version): bool
{
    if (!valid_app_version($version)) {
        return false;
    }
    $query = library_database()->prepare('SELECT enabled FROM widget_library_versions WHERE app_version = ?');
    $query->execute([$version]);
    return (int) $query->fetchColumn() === 1;
}

function write_version_rule(string $version, bool $enabled): void
{
    if (!valid_app_version($version)) {
        throw new InvalidArgumentException('Sürümü 0.5.38 biçiminde girin.');
    }
    $pdo = library_database();
    $suffix = $pdo->getAttribute(PDO::ATTR_DRIVER_NAME) === 'mysql'
        ? ' ON DUPLICATE KEY UPDATE enabled = VALUES(enabled), changed_at = VALUES(changed_at)'
        : ' ON CONFLICT (app_version) DO UPDATE SET enabled = excluded.enabled, changed_at = excluded.changed_at';
    $statement = $pdo->prepare('INSERT INTO widget_library_versions VALUES (?, ?, ?)' . $suffix);
    $statement->execute([$version, (int) $enabled, now_utc()]);
}

function api_response(int $status, array $result): never
{
    http_response_code($status);
    header('Content-Type: application/json; charset=utf-8');
    header('Cache-Control: private, no-store, max-age=0');
    header('X-Content-Type-Options: nosniff');
    if (($_SERVER['REQUEST_METHOD'] ?? '') !== 'HEAD') {
        echo json_encode($result, JSON_UNESCAPED_SLASHES | JSON_INVALID_UTF8_SUBSTITUTE | JSON_THROW_ON_ERROR);
    }
    exit;
}

function package_access_required(): void
{
    header('Vary: X-TaskbarWidgets-Version');
    try {
        if (version_supported(request_app_version())) {
            return;
        }
    } catch (Throwable $exception) {
        error_log('TWidget version check failed: ' . $exception->getMessage());
        api_response(503, ['error' => 'library_unavailable']);
    }
    api_response(403, ['error' => 'unsupported_app_version', 'updateUrl' => TASKBAR_WIDGETS_RELEASES]);
}
