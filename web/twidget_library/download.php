<?php

declare(strict_types=1);

require __DIR__ . '/.private/library.php';

header('X-Content-Type-Options: nosniff');
header('Cache-Control: private, no-store, max-age=0');

$widgetId = strtolower(trim((string) ($_GET['widget_id'] ?? '')));
$requestedFile = basename((string) ($_GET['file'] ?? ''));
if (!widget_id_is_valid($widgetId) || preg_match('/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}\.twidget$/i', $requestedFile) !== 1) {
    http_response_code(404);
    exit('Paket bulunamadi.');
}

$manifestPath = TWIDGET_ROOT . '/' . $widgetId . '/info.json';
$manifest = json_decode((string) @file_get_contents($manifestPath), true);
$packageName = is_array($manifest) ? basename((string) ($manifest['package'] ?? '')) : '';
if ($packageName === '' || !hash_equals($packageName, $requestedFile)) {
    http_response_code(404);
    exit('Paket bulunamadi.');
}

$packagePath = widget_package_path($widgetId, $packageName);
if (!is_file($packagePath) || !is_readable($packagePath)) {
    http_response_code(404);
    exit('Paket bulunamadi.');
}

$fileSize = filesize($packagePath);
if (!is_int($fileSize) || $fileSize < 1) {
    http_response_code(500);
    exit('Paket okunamadi.');
}

$method = strtoupper((string) ($_SERVER['REQUEST_METHOD'] ?? 'GET'));
if (!in_array($method, ['GET', 'HEAD'], true)) {
    header('Allow: GET, HEAD');
    http_response_code(405);
    exit;
}

package_access_required();

$start = 0;
$end = $fileSize - 1;
$rangeHeader = trim((string) ($_SERVER['HTTP_RANGE'] ?? ''));
if ($rangeHeader !== '') {
    if (preg_match('/^bytes=(\d*)-(\d*)$/', $rangeHeader, $matches) !== 1 || ($matches[1] === '' && $matches[2] === '')) {
        header('Content-Range: bytes */' . $fileSize);
        http_response_code(416);
        exit;
    }

    if ($matches[1] === '') {
        $suffixLength = min((int) $matches[2], $fileSize);
        $start = $fileSize - $suffixLength;
    } else {
        $start = (int) $matches[1];
        $end = $matches[2] === '' ? $end : min((int) $matches[2], $end);
    }
    if ($start > $end || $start >= $fileSize) {
        header('Content-Range: bytes */' . $fileSize);
        http_response_code(416);
        exit;
    }
    http_response_code(206);
    header(sprintf('Content-Range: bytes %d-%d/%d', $start, $end, $fileSize));
}

header('Content-Type: application/octet-stream');
header('Content-Disposition: attachment; filename="' . addcslashes($packageName, '"\\') . '"');
header('Accept-Ranges: bytes');
header('Content-Length: ' . (($end - $start) + 1));
header('Last-Modified: ' . gmdate('D, d M Y H:i:s', filemtime($packagePath) ?: time()) . ' GMT');

if ($method === 'HEAD') {
    exit;
}

// Tam indirme veya dosyanin basindan baslayan ilk parcayi bir indirme say.
if ($start === 0) {
    log_widget_download($widgetId, $packageName);
}

$stream = fopen($packagePath, 'rb');
if (!is_resource($stream)) {
    http_response_code(500);
    exit;
}
fseek($stream, $start);
$remaining = ($end - $start) + 1;
while ($remaining > 0 && !feof($stream)) {
    $chunk = fread($stream, min(1048576, $remaining));
    if ($chunk === false) {
        break;
    }
    echo $chunk;
    $remaining -= strlen($chunk);
    if (connection_aborted()) {
        break;
    }
}
fclose($stream);
