<?php

declare(strict_types=1);

function bounded_number(mixed $value, float $maximum): bool
{
    return (is_int($value) || is_float($value)) && $value >= 0 && $value <= $maximum;
}

function valid_telemetry_id(mixed $value): bool
{
    return is_string($value) && preg_match('/^[a-z0-9][a-z0-9._-]{0,127}$/D', $value) === 1;
}

function accept_telemetry(): never
{
    $type = strtolower(trim(explode(';', $_SERVER['CONTENT_TYPE'] ?? '')[0]));
    if ($type !== 'application/json') {
        api_response(415, ['error' => 'json_required']);
    }
    $maxBytes = 65536;
    $raw = file_get_contents('php://input', false, null, 0, $maxBytes + 1);
    if ($raw === false || strlen($raw) > $maxBytes) {
        api_response(413, ['error' => 'report_too_large']);
    }
    $report = json_decode($raw, true, 12);
    $version = request_app_version();
    $reportId = $report['reportId'] ?? null;
    $installation = $report['installationId'] ?? null;
    $windows = $report['windowsVersion'] ?? null;
    $seconds = $report['appSeconds'] ?? null;
    $ram = $report['ramMiB'] ?? null;
    $cpu = $report['cpuPercent'] ?? null;
    $widgets = $report['widgets'] ?? null;
    $errors = $report['errors'] ?? null;
    if (($report['schemaVersion'] ?? null) !== 1 || $version === '' ||
        !is_string($reportId) || !preg_match('/^[a-f0-9]{32}$/D', $reportId) ||
        !is_string($installation) || !preg_match('/^[a-f0-9]{32}$/D', $installation) ||
        !is_string($windows) || !preg_match('/^[0-9]{1,6}(?:\.[0-9]{1,6}){1,3}$/D', $windows) ||
        !is_int($seconds) || $seconds < 0 || $seconds > 3600 ||
        ($ram !== null && !bounded_number($ram, 2097152)) || ($cpu !== null && !bounded_number($cpu, 100)) ||
        !is_array($widgets) || !array_is_list($widgets) || count($widgets) > 200 ||
        !is_array($errors) || !array_is_list($errors) || count($errors) > 40) {
        api_response(400, ['error' => 'invalid_report']);
    }
    $usage = [];
    foreach ($widgets as $widget) {
        $id = $widget['widgetId'] ?? null;
        $enabled = $widget['enabledSeconds'] ?? null;
        $active = $widget['activeSeconds'] ?? null;
        if (!valid_telemetry_id($id) || isset($usage[$id]) || !is_int($enabled) ||
            !is_int($active) || $active < 0 || $active > $enabled || $enabled > $seconds) {
            api_response(400, ['error' => 'invalid_widget_usage']);
        }
        $usage[$id] = [$enabled, $active];
    }
    $faults = [];
    $errorCount = 0;
    foreach ($errors as $error) {
        $component = $error['component'] ?? null;
        $kind = $error['kind'] ?? null;
        $callSite = $error['callSite'] ?? null;
        $count = $error['count'] ?? null;
        if (!valid_telemetry_id($component) ||
            !is_string($kind) || !preg_match('/^[a-zA-Z0-9_.+`-]{1,100}$/D', $kind) ||
            !is_string($callSite) || !preg_match('/^[a-zA-Z0-9_.+`<>-]{0,180}$/D', $callSite) ||
            !is_int($count) || $count < 1 || $count > 10000) {
            api_response(400, ['error' => 'invalid_error']);
        }
        $faults[] = compact('component', 'kind', 'callSite', 'count');
        $errorCount += $count;
    }
    $pdo = library_database();
    $firstInsert = $pdo->getAttribute(PDO::ATTR_DRIVER_NAME) === 'mysql' ? 'INSERT IGNORE' : 'INSERT OR IGNORE';
    $pdo->beginTransaction();
    try {
        $insert = $pdo->prepare($firstInsert . ' INTO widget_telemetry_reports
            (report_id, installation_id, app_version, windows_version, app_seconds, ram_mib,
             cpu_percent, error_count, errors_json, received_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)');
        $insert->execute([$reportId, $installation, $version, $windows, $seconds, $ram, $cpu,
            $errorCount, json_encode($faults, JSON_THROW_ON_ERROR), now_utc()]);
        if ($insert->rowCount() === 1) {
            $entry = $pdo->prepare('INSERT INTO widget_telemetry_usage VALUES (?, ?, ?, ?)');
            foreach ($usage as $id => [$enabled, $active]) {
                $entry->execute([$reportId, $id, $enabled, $active]);
            }
        }
        $pdo->commit();
    } catch (Throwable $error) {
        $pdo->rollBack();
        throw $error;
    }
    api_response(200, ['accepted' => true]);
}
