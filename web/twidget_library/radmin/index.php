<?php

declare(strict_types=1);

require dirname(__DIR__) . '/.private/library.php';

header('X-Frame-Options: DENY');
header('X-Content-Type-Options: nosniff');
header('Referrer-Policy: no-referrer');
header("Content-Security-Policy: default-src 'self'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
header('Cache-Control: no-store, no-cache, must-revalidate, max-age=0');

start_admin_session();
$error = '';
$success = '';

if ($_SERVER['REQUEST_METHOD'] === 'POST' && empty($_POST) && empty($_FILES) && (int) ($_SERVER['CONTENT_LENGTH'] ?? 0) > 0) {
    $error = 'Yukleme, sunucunun POST boyutu limitini asiyor.';
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['login'])) {
    try {
        verify_csrf();
        $ip = client_ip();
        $blockedFor = login_block_seconds($ip);
        if ($blockedFor > 0) {
            throw new RuntimeException('Cok fazla hatali deneme. ' . (int) ceil($blockedFor / 60) . ' dakika sonra tekrar deneyin.');
        }

        $userValid = hash_equals((string) config('admin_user'), trim((string) ($_POST['username'] ?? '')));
        $passwordValid = password_verify((string) ($_POST['password'] ?? ''), (string) config('admin_password_hash'));
        if (!$userValid || !$passwordValid) {
            register_failed_login($ip);
            throw new RuntimeException('Kullanici adi veya parola hatali.');
        }

        clear_failed_logins($ip);
        session_regenerate_id(true);
        $_SESSION['admin_authenticated_at'] = time();
        $_SESSION['csrf_token'] = bin2hex(random_bytes(32));
        header('Location: index.php');
        exit;
    } catch (Throwable $exception) {
        $error = $exception->getMessage();
    }
}

if ($_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['logout'])) {
    try {
        verify_csrf();
    } catch (Throwable) {
        http_response_code(403);
        exit;
    }
    $_SESSION = [];
    if (ini_get('session.use_cookies')) {
        $params = session_get_cookie_params();
        setcookie(session_name(), '', time() - 42000, $params['path'], '', $params['secure'], $params['httponly']);
    }
    session_destroy();
    header('Location: index.php');
    exit;
}

if (is_admin() && $_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['save_version'])) {
    try {
        verify_csrf();
        write_version_rule((string) ($_POST['version'] ?? ''), ($_POST['enabled'] ?? '') === '1');
        header('Location: ?view=versions&saved=1', true, 303);
        exit;
    } catch (Throwable $exception) {
        $error = $exception instanceof InvalidArgumentException ? $exception->getMessage() : 'Sürüm kuralı kaydedilemedi.';
    }
}

if (is_admin() && $_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['upload_widget'])) {
    try {
        verify_csrf();
        $widgetId = strtolower(trim((string) ($_POST['widget_id'] ?? '')));
        $name = trim((string) ($_POST['name'] ?? ''));
        $version = trim((string) ($_POST['version'] ?? ''));
        $description = trim((string) ($_POST['description'] ?? ''));
        $authorName = trim((string) ($_POST['author_name'] ?? ''));
        $authorWebsite = trim((string) ($_POST['author_website'] ?? ''));
        $category = trim((string) ($_POST['category'] ?? ''));
        $systemMetricsInput = strtolower(trim((string) ($_POST['system_metrics'] ?? '')));

        if (!widget_id_is_valid($widgetId)) {
            throw new RuntimeException('Widget kimligi yalnizca kucuk harf, rakam, nokta, tire ve alt cizgi icerebilir (en fazla 64 karakter).');
        }
        if ($name === '' || mb_strlen($name) > 120) {
            throw new RuntimeException('Widget adi zorunludur ve en fazla 120 karakter olabilir.');
        }
        if ($version === '' || mb_strlen($version) > 40) {
            throw new RuntimeException('Surum zorunludur ve en fazla 40 karakter olabilir.');
        }
        if ($authorName === '' || mb_strlen($authorName) > 120 || $category === '' || mb_strlen($category) > 80 || mb_strlen($description) > 2000) {
            throw new RuntimeException('Gelistirici, kategori veya aciklama alani gecersiz.');
        }
        if ($authorWebsite !== '' && (filter_var($authorWebsite, FILTER_VALIDATE_URL) === false || !in_array(parse_url($authorWebsite, PHP_URL_SCHEME), ['http', 'https'], true))) {
            throw new RuntimeException('Gelistirici sitesi gecerli bir http/https adresi olmali.');
        }

        $systemMetrics = $systemMetricsInput === ''
            ? []
            : array_values(array_unique(array_filter(preg_split('/[\s,]+/', $systemMetricsInput) ?: [])));
        if (count($systemMetrics) > 20) {
            throw new RuntimeException('En fazla 20 sistem metrigi tanimlanabilir.');
        }
        foreach ($systemMetrics as $metric) {
            if (preg_match('/^[a-z][a-z0-9_-]{0,39}$/', $metric) !== 1) {
                throw new RuntimeException('Sistem metrikleri kucuk harf, rakam, tire ve alt cizgi icerebilir.');
            }
        }

        $upload = $_FILES['widget_file'] ?? null;
        if (!is_array($upload) || ($upload['error'] ?? UPLOAD_ERR_NO_FILE) !== UPLOAD_ERR_OK) {
            $code = (int) ($upload['error'] ?? UPLOAD_ERR_NO_FILE);
            throw new RuntimeException($code === UPLOAD_ERR_INI_SIZE || $code === UPLOAD_ERR_FORM_SIZE
                ? 'Dosya sunucu yukleme limitini asiyor.'
                : 'Gecerli bir .twidget dosyasi secin.');
        }
        $originalName = (string) ($upload['name'] ?? '');
        $size = (int) ($upload['size'] ?? 0);
        $storedFilename = basename($originalName);
        if (preg_match('/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}\.twidget$/i', $storedFilename) !== 1) {
            throw new RuntimeException('Paket dosya adi yalnizca harf, rakam, nokta, tire ve alt cizgi iceren bir .twidget adi olmali.');
        }
        if ($size < 1 || $size > (int) config('max_upload_bytes')) {
            throw new RuntimeException('Dosya boyutu 1 bayt ile ' . format_bytes((int) config('max_upload_bytes')) . ' arasinda olmali.');
        }
        if (!is_uploaded_file((string) $upload['tmp_name'])) {
            throw new RuntimeException('Yuklenen dosya dogrulanamadi.');
        }

        $widgetDirectory = TWIDGET_ROOT . '/' . $widgetId;
        if (!is_dir($widgetDirectory) && !mkdir($widgetDirectory, 0755, true) && !is_dir($widgetDirectory)) {
            throw new RuntimeException('Widget klasoru olusturulamadi.');
        }
        $packageDirectory = widget_package_directory($widgetId);
        if (!is_dir($packageDirectory) && !mkdir($packageDirectory, 0750, true) && !is_dir($packageDirectory)) {
            throw new RuntimeException('Ozel paket klasoru olusturulamadi.');
        }

        $destination = widget_package_path($widgetId, $storedFilename);
        $temporary = $packageDirectory . '/.' . $storedFilename . '.upload-' . bin2hex(random_bytes(6));
        if (!move_uploaded_file((string) $upload['tmp_name'], $temporary)) {
            throw new RuntimeException('Widget dosyasi kaydedilemedi.');
        }
        @chmod($temporary, 0644);
        if (!rename($temporary, $destination)) {
            @unlink($temporary);
            throw new RuntimeException('Widget dosyasi etkinlestirilemedi.');
        }

        $info = [
            'schemaVersion' => 1,
            'id' => $widgetId,
            'version' => $version,
            'displayName' => $name,
            'description' => $description,
            'author' => [
                'name' => $authorName,
                'website' => $authorWebsite,
            ],
            'category' => $category,
            'package' => $storedFilename,
            'sha256' => hash_file('sha256', $destination),
            'permissions' => [
                'systemMetrics' => $systemMetrics,
            ],
        ];
        $info = validate_widget_manifest($info);
        atomic_write_json($widgetDirectory . '/info.json', $info);
        rebuild_index();
        $success = 'Widget basariyla yayinlandi: ' . $widgetId;
    } catch (Throwable $exception) {
        $error = $exception->getMessage();
    }
}

if (is_admin() && $_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['upload_zip'])) {
    $zip = null;
    $temporaryPackage = null;
    try {
        verify_csrf();
        if (!class_exists(ZipArchive::class)) {
            throw new RuntimeException('Sunucuda ZIP destegi etkin degil.');
        }

        $upload = $_FILES['zip_file'] ?? null;
        if (!is_array($upload) || ($upload['error'] ?? UPLOAD_ERR_NO_FILE) !== UPLOAD_ERR_OK) {
            $code = (int) ($upload['error'] ?? UPLOAD_ERR_NO_FILE);
            throw new RuntimeException($code === UPLOAD_ERR_INI_SIZE || $code === UPLOAD_ERR_FORM_SIZE
                ? 'ZIP dosyasi sunucu yukleme limitini asiyor.'
                : 'Gecerli bir ZIP dosyasi secin.');
        }
        $zipName = (string) ($upload['name'] ?? '');
        $zipSize = (int) ($upload['size'] ?? 0);
        if (strtolower(pathinfo($zipName, PATHINFO_EXTENSION)) !== 'zip') {
            throw new RuntimeException('Yalnizca .zip uzantili arsivler yuklenebilir.');
        }
        if ($zipSize < 1 || $zipSize > (int) config('max_upload_bytes')) {
            throw new RuntimeException('ZIP boyutu 1 bayt ile ' . format_bytes((int) config('max_upload_bytes')) . ' arasinda olmali.');
        }
        if (!is_uploaded_file((string) $upload['tmp_name'])) {
            throw new RuntimeException('Yuklenen ZIP dosyasi dogrulanamadi.');
        }

        $zip = new ZipArchive();
        $openResult = $zip->open((string) $upload['tmp_name'], ZipArchive::RDONLY);
        if ($openResult !== true) {
            throw new RuntimeException('ZIP arsivi acilamadi veya bozuk.');
        }
        if ($zip->numFiles < 2 || $zip->numFiles > 200) {
            throw new RuntimeException('ZIP arsivi 2 ile 200 arasinda dosya girdisi icermeli.');
        }

        $manifestIndexes = [];
        $entryIndexes = [];
        $totalExpandedBytes = 0;
        $maxExpandedBytes = ((int) config('max_upload_bytes') * 2) + 262144;
        for ($index = 0; $index < $zip->numFiles; $index++) {
            $stat = $zip->statIndex($index, ZipArchive::FL_UNCHANGED);
            if (!is_array($stat) || !isset($stat['name'], $stat['size'])) {
                throw new RuntimeException('ZIP icindeki bir dosya okunamadi.');
            }
            $entryName = (string) $stat['name'];
            if (!zip_entry_name_is_safe($entryName)) {
                throw new RuntimeException('ZIP guvenli olmayan bir dosya yolu iceriyor.');
            }
            if (isset($entryIndexes[$entryName])) {
                throw new RuntimeException('ZIP ayni dosya yolunu birden fazla kez iceriyor.');
            }
            $entryIndexes[$entryName] = $index;
            $totalExpandedBytes += (int) $stat['size'];
            if ($totalExpandedBytes > $maxExpandedBytes) {
                throw new RuntimeException('ZIP acildiginda izin verilen toplam boyutu asiyor.');
            }
            if (!str_ends_with($entryName, '/') && basename($entryName) === 'info.json') {
                $manifestIndexes[] = $index;
            }
        }
        if (count($manifestIndexes) !== 1) {
            throw new RuntimeException('ZIP tam olarak bir adet info.json icermeli.');
        }

        $manifestIndex = $manifestIndexes[0];
        $manifestStat = $zip->statIndex($manifestIndex, ZipArchive::FL_UNCHANGED);
        if (!is_array($manifestStat) || (int) $manifestStat['size'] < 2 || (int) $manifestStat['size'] > 262144) {
            throw new RuntimeException('info.json boyutu gecersiz.');
        }
        $manifestJson = $zip->getFromIndex($manifestIndex, 262145, ZipArchive::FL_UNCHANGED);
        if (!is_string($manifestJson)) {
            throw new RuntimeException('ZIP icindeki info.json okunamadi.');
        }
        try {
            $decodedManifest = json_decode($manifestJson, true, 32, JSON_THROW_ON_ERROR);
        } catch (JsonException $exception) {
            throw new RuntimeException('ZIP icindeki info.json gecerli JSON degil.');
        }
        if (!is_array($decodedManifest)) {
            throw new RuntimeException('ZIP icindeki info.json bir JSON nesnesi olmali.');
        }
        $manifest = validate_widget_manifest($decodedManifest);

        $manifestName = (string) $manifestStat['name'];
        $manifestDirectory = dirname($manifestName);
        $packageEntry = ($manifestDirectory === '.' ? '' : $manifestDirectory . '/') . $manifest['package'];
        if (!isset($entryIndexes[$packageEntry])) {
            throw new RuntimeException('info.json package alaninda belirtilen .twidget dosyasi ZIP icinde bulunamadi.');
        }
        $packageIndex = $entryIndexes[$packageEntry];
        $packageStat = $zip->statIndex($packageIndex, ZipArchive::FL_UNCHANGED);
        $packageSize = is_array($packageStat) ? (int) ($packageStat['size'] ?? 0) : 0;
        if ($packageSize < 1 || $packageSize > (int) config('max_upload_bytes')) {
            throw new RuntimeException('ZIP icindeki .twidget paketinin boyutu gecersiz.');
        }

        $widgetDirectory = TWIDGET_ROOT . '/' . $manifest['id'];
        if (!is_dir($widgetDirectory) && !mkdir($widgetDirectory, 0755, true) && !is_dir($widgetDirectory)) {
            throw new RuntimeException('Widget klasoru olusturulamadi.');
        }
        $packageDirectory = widget_package_directory($manifest['id']);
        if (!is_dir($packageDirectory) && !mkdir($packageDirectory, 0750, true) && !is_dir($packageDirectory)) {
            throw new RuntimeException('Ozel paket klasoru olusturulamadi.');
        }
        $temporaryPackage = $packageDirectory . '/.' . $manifest['package'] . '.zip-' . bin2hex(random_bytes(6));
        $input = $zip->getStream($packageEntry);
        $output = fopen($temporaryPackage, 'x+b');
        if (!is_resource($input) || !is_resource($output)) {
            if (is_resource($input)) {
                fclose($input);
            }
            if (is_resource($output)) {
                fclose($output);
            }
            throw new RuntimeException('ZIP icindeki .twidget paketi acilamadi.');
        }
        $copiedBytes = stream_copy_to_stream($input, $output, (int) config('max_upload_bytes') + 1);
        fclose($input);
        fclose($output);
        if ($copiedBytes !== $packageSize) {
            throw new RuntimeException('ZIP icindeki .twidget paketi eksik veya limitten buyuk.');
        }
        $actualSha256 = hash_file('sha256', $temporaryPackage);
        if (!is_string($actualSha256) || !hash_equals($manifest['sha256'], $actualSha256)) {
            throw new RuntimeException('info.json sha256 degeri .twidget paketiyle eslesmiyor.');
        }

        @chmod($temporaryPackage, 0644);
        $destination = widget_package_path($manifest['id'], $manifest['package']);
        if (!rename($temporaryPackage, $destination)) {
            throw new RuntimeException('ZIP icindeki widget paketi etkinlestirilemedi.');
        }
        $temporaryPackage = null;
        atomic_write_json($widgetDirectory . '/info.json', $manifest);
        rebuild_index();
        $success = 'ZIP paketi basariyla yayinlandi: ' . $manifest['id'];
    } catch (Throwable $exception) {
        $error = $exception->getMessage();
    } finally {
        if ($zip instanceof ZipArchive) {
            $zip->close();
        }
        if (is_string($temporaryPackage) && is_file($temporaryPackage)) {
            @unlink($temporaryPackage);
        }
    }
}

$views = ['access' => 'Erişim', 'versions' => 'Sürümler', 'telemetry' => 'Telemetri', 'widgets' => 'Widget’lar'];
$view = $_GET['view'] ?? 'access';
if (!is_string($view) || !isset($views[$view])) {
    $view = 'access';
}
if (isset($_POST['upload_zip']) || isset($_POST['upload_widget'])) {
    $view = 'widgets';
}
if (isset($_POST['save_version'])) {
    $view = 'versions';
}
$rows = $daily = $latest = $usage = $reportWidgets = [];
$today = new DateTimeImmutable('today', new DateTimeZone('Europe/Istanbul'));
$utc = new DateTimeZone('UTC');
if (is_admin()) {
    try {
        if ($view === 'access') {
            $pdo = database();
            $access = $pdo->prepare('SELECT COUNT(*) AS requests, COUNT(DISTINCT ip_address) AS addresses
                FROM widget_access_logs WHERE requested_at >= ? AND requested_at < ?');
            $downloads = $pdo->prepare('SELECT COUNT(*) FROM widget_download_logs WHERE downloaded_at >= ? AND downloaded_at < ?');
            for ($offset = 0; $offset < 7; $offset++) {
                $day = $today->modify("-{$offset} days");
                $interval = [$day->setTimezone($utc)->format('Y-m-d H:i:s'),
                    $day->modify('+1 day')->setTimezone($utc)->format('Y-m-d H:i:s')];
                $access->execute($interval);
                $downloads->execute($interval);
                $daily[] = ['date' => $day->format('d.m.Y'), 'downloads' => $downloads->fetchColumn()] + $access->fetch();
            }
            $latest = $pdo->query('SELECT widget_id, ip_address, method, status_code, requested_at
                FROM widget_access_logs ORDER BY id DESC LIMIT 100')->fetchAll();
        } elseif ($view === 'versions') {
            $rows = library_database()->query('SELECT * FROM widget_library_versions ORDER BY changed_at DESC, app_version DESC')->fetchAll();
        } elseif ($view === 'telemetry') {
            $pdo = library_database();
            $since = $today->modify('-6 days')->setTimezone($utc)->format('Y-m-d H:i:s');
            $query = $pdo->prepare('SELECT app_version, COUNT(*) AS reports, COUNT(DISTINCT installation_id) AS installations,
                SUM(app_seconds) AS app_seconds, AVG(ram_mib) AS ram, AVG(cpu_percent) AS cpu, SUM(error_count) AS errors
                FROM widget_telemetry_reports WHERE received_at >= ? GROUP BY app_version ORDER BY app_version DESC');
            $query->execute([$since]);
            $rows = $query->fetchAll();
            $query = $pdo->prepare('SELECT u.widget_id, SUM(u.enabled_seconds) AS enabled, SUM(u.active_seconds) AS active
                FROM widget_telemetry_usage u JOIN widget_telemetry_reports r ON r.report_id = u.report_id
                WHERE r.received_at >= ? GROUP BY u.widget_id ORDER BY active DESC LIMIT 200');
            $query->execute([$since]);
            $usage = $query->fetchAll();
            $installation = $_GET['installation'] ?? '';
            $filtered = is_string($installation) && preg_match('/^[a-f0-9]{32}$/D', $installation);
            $query = $pdo->prepare('SELECT * FROM widget_telemetry_reports ' . ($filtered ? 'WHERE installation_id = ? ' : '') .
                'ORDER BY received_at DESC, report_id DESC LIMIT 100');
            $query->execute($filtered ? [$installation] : []);
            $latest = $query->fetchAll();
            if ($latest !== []) {
                $ids = array_column($latest, 'report_id');
                $marks = implode(',', array_fill(0, count($ids), '?'));
                $query = $pdo->prepare('SELECT * FROM widget_telemetry_usage WHERE report_id IN (' . $marks . ')
                    ORDER BY active_seconds DESC, widget_id');
                $query->execute($ids);
                foreach ($query as $widget) {
                    $reportWidgets[$widget['report_id']][] = $widget;
                }
            }
        } else {
            foreach (read_widget_ids() as $id) {
                $info = json_decode((string) @file_get_contents(TWIDGET_ROOT . '/' . $id . '/info.json'), true);
                if (is_array($info)) {
                    $rows[] = $info;
                }
            }
        }
    } catch (Throwable $exception) {
        error_log('TWidget admin data error: ' . $exception->getMessage());
        $error = $error ?: 'Panel verileri okunamadı.';
    }
}

function local_date(string $date): string
{
    return (new DateTimeImmutable($date, new DateTimeZone('UTC')))
        ->setTimezone(new DateTimeZone('Europe/Istanbul'))->format('d.m.Y H:i');
}

function hours(mixed $seconds): string
{
    return number_format((float) $seconds / 3600, 2, ',', '.') . ' sa';
}

function metric(mixed $value, string $unit): string
{
    return $value === null ? '—' : number_format((float) $value, 1, ',', '.') . ' ' . $unit;
}
?>
<!doctype html>
<html lang="tr">
<head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <title>Taskbar Widgets · Kütüphane yönetimi</title>
    <link rel="stylesheet" href="panel.css">
</head>
<body>
<?php if (!is_admin()): ?>
    <main class="login panel">
        <h1>Kütüphane yönetimi</h1>
        <?php if ($error !== ''): ?><p class="message error" role="alert"><?= e($error) ?></p><?php endif; ?>
        <form method="post" class="stack">
            <input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>">
            <label>Kullanıcı adı <input name="username" required autocomplete="username" autofocus></label>
            <label>Parola <input name="password" type="password" required autocomplete="current-password"></label>
            <button class="primary" name="login" value="1">Giriş yap</button>
        </form>
    </main>
<?php else: ?>
    <header class="top"><div class="frame top-inner"><strong>Taskbar Widgets / Yönetim</strong>
        <form method="post"><input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>"><button name="logout" value="1">Çıkış yap</button></form>
    </div></header>
    <main class="frame workspace">
        <nav aria-label="Yönetim bölümleri">
            <?php foreach ($views as $key => $title): ?>
                <a href="?view=<?= e($key) ?>" <?= $view === $key ? 'aria-current="page"' : '' ?>><?= e($title) ?></a>
            <?php endforeach; ?>
        </nav>
        <div class="content">
            <h1><?= e($views[$view]) ?></h1>
            <?php if ($error !== ''): ?><p class="message error" role="alert"><?= e($error) ?></p><?php endif; ?>
            <?php if ($success !== '' || ($view === 'versions' && ($_GET['saved'] ?? '') === '1')): ?>
                <p class="message" role="status"><?= e($success ?: 'Sürüm kuralı kaydedildi.') ?></p>
            <?php endif; ?>
            <?php require dirname(__DIR__) . '/.private/admin/' . $view . '.php'; ?>
        </div>
    </main>
<?php endif; ?>
</body>
</html>
