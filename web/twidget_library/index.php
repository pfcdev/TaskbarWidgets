<?php

declare(strict_types=1);

require __DIR__ . '/.private/bootstrap.php';

header('Content-Type: application/json; charset=utf-8');
header('Cache-Control: no-store, max-age=0');
header('X-Content-Type-Options: nosniff');

$indexPath = __DIR__ . '/index.json';
if (!is_file($indexPath)) {
    http_response_code(503);
    echo json_encode(['error' => 'Widget indeksi kullanilamiyor.'], JSON_UNESCAPED_UNICODE);
    exit;
}

log_info_request('_catalog', 200);

readfile($indexPath);
