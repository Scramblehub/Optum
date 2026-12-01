<?php
// The front controller: every request comes here, and the router calls the handler. made-by's PHP
// layer names the handler as the function the router's dispatch called (--php-dispatcher
// Router::dispatch), and credits the request's queries and its response to it.
require __DIR__ . '/lib.php';

$router = new Router();
$router->add('GET', '/customers', [CustomerController::class, 'list']);
$router->add('POST', '/invoices', [InvoiceController::class, 'create']);
$router->dispatch($_SERVER['REQUEST_METHOD'], parse_url($_SERVER['REQUEST_URI'], PHP_URL_PATH));
