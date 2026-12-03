<p class="lead">İndirme iznini uygulama sürümüne göre yönet. Tanımlanmamış ve kapalı sürümler kataloğu görüntüleyebilir.</p>
<section class="panel">
    <h2>Sürüm kuralı ekle</h2>
    <form class="inline-form" method="post">
        <input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>">
        <label>Uygulama sürümü <input name="version" placeholder="0.5.38" pattern="[0-9]+\.[0-9]+\.[0-9]+" maxlength="17" required></label>
        <label>İndirme izni <select name="enabled"><option value="1">Açık</option><option value="0">Kapalı</option></select></label>
        <button class="primary" name="save_version" value="1">Kaydet</button>
    </form>
</section>
<section class="panel">
    <h2>Sürüm kuralları</h2>
    <?php if ($rows === []): ?><p class="muted">Sürüm kuralı bulunamadı.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Sürüm</th><th>İndirme izni</th><th>Son değişiklik</th><th>İşlem</th></tr></thead><tbody>
    <?php foreach ($rows as $row): $on = (int) $row['enabled'] === 1; ?>
        <tr><td><strong><?= e($row['app_version']) ?></strong></td><td><span class="state <?= $on ? 'on' : '' ?>"><?= $on ? 'Açık' : 'Kapalı' ?></span></td><td><?= e(local_date($row['changed_at'])) ?></td>
            <td><form method="post"><input type="hidden" name="csrf_token" value="<?= e(csrf_token()) ?>"><input type="hidden" name="version" value="<?= e($row['app_version']) ?>"><input type="hidden" name="enabled" value="<?= $on ? '0' : '1' ?>"><button name="save_version" value="1"><?= $on ? 'Kapat' : 'Aç' ?></button></form></td></tr>
    <?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
