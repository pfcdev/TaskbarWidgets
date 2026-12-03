<?php

declare(strict_types=1);

require __DIR__ . '/.private/bootstrap.php';

header('Content-Type: application/json; charset=utf-8');
header('Cache-Control: no-store, max-age=0');
header('X-Content-Type-Options: nosniff');

$widgetId = strtolower(trim((string) ($_GET['widget_id'] ?? '')));
if (!widget_id_is_valid($widgetId)) {
    http_response_code(404);
    echo json_encode(['error' => 'Widget bulunamadi.'], JSON_UNESCAPED_UNICODE);
    exit;
}

$path = TWIDGET_ROOT . '/' . $widgetId . '/info.json';
$statusCode = is_file($path) ? 200 : 404;
log_info_request($widgetId, $statusCode);

if ($statusCode === 404) {
    http_response_code(404);
    echo json_encode(['error' => 'Widget bulunamadi.'], JSON_UNESCAPED_UNICODE);
    exit;
}

$lastModified = filemtime($path) ?: time();
header('Last-Modified: ' . gmdate('D, d M Y H:i:s', $lastModified) . ' GMT');
readfile($path);
