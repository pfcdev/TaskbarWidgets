<?php

declare(strict_types=1);

require __DIR__ . '/.private/library.php';

$method = $_SERVER['REQUEST_METHOD'] ?? 'GET';
$action = $_GET['action'] ?? '';
try {
    if ($action === 'library' && $method === 'GET') {
        header('Vary: X-TaskbarWidgets-Version');
        $widgets = [];
        foreach (array_unique(read_widget_ids()) as $id) {
            $manifest = json_decode((string) @file_get_contents(TWIDGET_ROOT . '/' . $id . '/info.json'), true);
            if (is_array($manifest) && ($manifest['id'] ?? '') === $id) {
                $widgets[] = $manifest;
            }
        }
        api_response(200, [
            'downloadAllowed' => version_supported(request_app_version()),
            'widgets' => $widgets,
        ]);
    }
    if ($action === 'telemetry' && $method === 'POST') {
        require __DIR__ . '/.private/telemetry.php';
        accept_telemetry();
    }
    if (in_array($action, ['library', 'telemetry'], true)) {
        header('Allow: ' . ($action === 'library' ? 'GET' : 'POST'));
        api_response(405, ['error' => 'method_not_allowed']);
    }
    api_response(404, ['error' => 'not_found']);
} catch (Throwable $exception) {
    error_log('TWidget API error: ' . $exception->getMessage());
    api_response(503, ['error' => 'library_unavailable']);
}
