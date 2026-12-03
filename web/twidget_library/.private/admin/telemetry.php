<p class="lead">Otomatik raporlamaya izin veren kurulumlardan alınan raporlar.</p>
<section class="panel">
    <h2>Son 7 gün · Sürümlere göre</h2>
    <?php if ($rows === []): ?><p class="muted">Henüz rapor alınmadı.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Sürüm</th><th>Kurulum</th><th>Rapor</th><th>Çalışma süresi</th><th>Ort. RAM</th><th>Ort. CPU</th><th>Hata</th></tr></thead><tbody>
    <?php foreach ($rows as $row): ?><tr><td><?= e($row['app_version']) ?></td><td><?= (int) $row['installations'] ?></td><td><?= (int) $row['reports'] ?></td><td><?= e(hours($row['app_seconds'])) ?></td><td><?= e(metric($row['ram'], 'MiB')) ?></td><td><?= e(metric($row['cpu'], '%')) ?></td><td><?= (int) $row['errors'] ?></td></tr><?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
<section class="panel">
    <h2>Son 7 gün · Widget kullanımı</h2>
    <?php if ($usage === []): ?><p class="muted">Henüz widget kullanım kaydı alınmadı.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Widget</th><th>Açık kaldığı süre</th><th>Etkin süre</th></tr></thead><tbody>
    <?php foreach ($usage as $row): ?><tr><td><?= e($row['widget_id']) ?></td><td><?= e(hours($row['enabled'])) ?></td><td><?= e(hours($row['active'])) ?></td></tr><?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
<section class="panel">
    <h2>Son raporlar</h2>
    <?php if (!empty($filtered)): ?><p class="muted">Kurulum <code><?= e($installation) ?></code> · <a href="?view=telemetry">Filtreyi temizle</a></p><?php endif; ?>
    <?php if ($latest === []): ?><p class="muted">Rapor bulunamadı.</p><?php else: ?>
    <div class="table-wrap"><table><thead><tr><th>Alınma zamanı</th><th>Kurulum kimliği</th><th>Uygulama</th><th>Windows</th><th>Süre</th><th>RAM</th><th>CPU</th><th>Widget’lar</th><th>Hatalar</th></tr></thead><tbody>
    <?php foreach ($latest as $row): $faults = json_decode($row['errors_json'], true) ?: []; ?>
        <tr><td><?= e(local_date($row['received_at'])) ?></td><td><a href="?view=telemetry&amp;installation=<?= e($row['installation_id']) ?>"><code><?= e($row['installation_id']) ?></code></a></td><td><?= e($row['app_version']) ?></td><td><?= e($row['windows_version']) ?></td><td><?= e(hours($row['app_seconds'])) ?></td><td><?= e(metric($row['ram_mib'], 'MiB')) ?></td><td><?= e(metric($row['cpu_percent'], '%')) ?></td>
        <td><?php $enabledWidgets = $reportWidgets[$row['report_id']] ?? []; ?>
            <?php if ($enabledWidgets === []): ?>—<?php else: ?><details><summary><?= count($enabledWidgets) ?> widget</summary><ul>
                <?php foreach ($enabledWidgets as $widget): ?><li><code><?= e($widget['widget_id']) ?></code><br>Açık <?= e(hours($widget['enabled_seconds'])) ?> · Etkin <?= e(hours($widget['active_seconds'])) ?></li><?php endforeach; ?>
            </ul></details><?php endif; ?>
        </td><td>
        <?php if ($faults === []): ?>0<?php else: ?><details><summary><?= (int) $row['error_count'] ?> hata</summary><ul>
            <?php foreach ($faults as $fault): ?><li><?= e($fault['component']) ?> · <?= e($fault['kind']) ?> × <?= (int) $fault['count'] ?><?php if ($fault['callSite'] !== ''): ?><br><code><?= e($fault['callSite']) ?></code><?php endif; ?></li><?php endforeach; ?>
        </ul></details><?php endif; ?>
        </td></tr>
    <?php endforeach; ?>
    </tbody></table></div>
    <?php endif; ?>
</section>
