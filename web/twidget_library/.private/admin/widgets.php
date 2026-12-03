<section class="panel">
    <h2>Yayımdaki widget’lar</h2>
    <?php if ($rows === []): ?><p class="muted">Katalog boş.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Widget</th><th>Sürüm</th><th>Yayıncı</th><th>Paket</th></tr></thead><tbody>
    <?php foreach ($rows as $widget): ?><tr><td><strong><?= e($widget['displayName'] ?? $widget['id']) ?></strong><br><small><?= e($widget['id']) ?></small></td><td><?= e($widget['version'] ?? '') ?></td><td><?= e($widget['author']['name'] ?? '') ?></td><td><code><?= e($widget['package'] ?? '') ?></code></td></tr><?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
<section class="panel">
    <h2>ZIP paketi yayımla</h2>
    <p class="muted">Arşiv, <code>info.json</code> ile manifestte belirtilen <code>.twidget</code> dosyasını aynı klasörde içermelidir.</p>
    <form method="post" enctype="multipart/form-data" class="inline-form">
        <input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>">
        <input type="hidden" name="MAX_FILE_SIZE" value="<?= (int) config('max_upload_bytes') ?>">
        <label>ZIP dosyası <input name="zip_file" type="file" accept=".zip,application/zip" required></label>
        <button class="primary" name="upload_zip" value="1">ZIP’i yayımla</button>
    </form>
</section>
<details class="panel">
    <summary>Manifesti elle girerek yayımla</summary>
    <form method="post" enctype="multipart/form-data" class="publish-form">
        <input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>">
        <input type="hidden" name="MAX_FILE_SIZE" value="<?= (int) config('max_upload_bytes') ?>">
        <label>Widget kimliği <input name="widget_id" required maxlength="64"></label>
        <label>Görünen ad <input name="name" required maxlength="120"></label>
        <label>Sürüm <input name="version" required maxlength="40"></label>
        <label>Kategori <input name="category" value="Community" required maxlength="80"></label>
        <label>Yayıncı adı <input name="author_name" required maxlength="120"></label>
        <label>Yayıncı sitesi <input name="author_website" type="url"></label>
        <label>Sistem metrikleri <input name="system_metrics" placeholder="Virgülle ayırın"></label>
        <label>.twidget paketi <input name="widget_file" type="file" accept=".twidget" required></label>
        <label class="full">Açıklama <textarea name="description" rows="3" required maxlength="2000"></textarea></label>
        <div class="full"><button class="primary" name="upload_widget" value="1">Widget’ı yayımla</button></div>
    </form>
</details>
