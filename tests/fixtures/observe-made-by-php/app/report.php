<?php
// A script no router dispatches: its query is credited to the nearest PHP function, report().
require __DIR__ . '/lib.php';

function report(): int
{
    return (int) db()->query('SELECT COUNT(*) AS n FROM invoices')->fetch_assoc()['n'];
}

echo report();
