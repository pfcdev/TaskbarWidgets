<?php

declare(strict_types=1);

if (PHP_SAPI !== 'cli') {
    http_response_code(404);
    exit;
}

require __DIR__ . '/library.php';

try {
    initialize_library_schema(library_database());
    echo "Library schema ready (" . database_label() . ").\n";
} catch (Throwable $error) {
    fwrite(STDERR, "Library schema initialization failed.\n");
    exit(1);
}
