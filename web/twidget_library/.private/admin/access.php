<p class="lead">Eski kütüphane uçlarının günlük istekleri ve tüm sürümlerin indirmeleri. Saatler Türkiye saatiyle gösterilir.</p>
<div class="metrics">
    <div class="panel"><span>Bugün benzersiz IP</span><strong><?= (int) ($daily[0]['addresses'] ?? 0) ?></strong></div>
    <div class="panel"><span>Bugün eski API isteği</span><strong><?= (int) ($daily[0]['requests'] ?? 0) ?></strong></div>
    <div class="panel"><span>Bugün indirme</span><strong><?= (int) ($daily[0]['downloads'] ?? 0) ?></strong></div>
</div>
<section class="panel">
    <h2>Son 7 gün</h2>
    <div class="table-wrap"><table><thead><tr><th>Tarih</th><th>Benzersiz IP</th><th>İstek</th><th>İndirme</th></tr></thead><tbody>
    <?php foreach ($daily as $day): ?><tr><td><?= e($day['date']) ?></td><td><?= (int) $day['addresses'] ?></td><td><?= (int) $day['requests'] ?></td><td><?= (int) $day['downloads'] ?></td></tr><?php endforeach; ?>
    </tbody></table></div>
    <p class="muted note">Birden fazla cihaz aynı IP adresini paylaşabilir.</p>
</section>
<section class="panel">
    <h2>Son istekler</h2>
    <?php if ($latest === []): ?><p class="muted">Erişim kaydı bulunamadı.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Zaman</th><th>Kaynak</th><th>IP adresi</th><th>HTTP</th></tr></thead><tbody>
    <?php foreach ($latest as $row): ?><tr><td><?= e(local_date($row['requested_at'])) ?></td><td><?= e($row['widget_id'] === '_catalog' ? 'Katalog' : $row['widget_id']) ?></td><td><code><?= e($row['ip_address']) ?></code></td><td><?= e($row['method']) ?> <?= (int) $row['status_code'] ?></td></tr><?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
