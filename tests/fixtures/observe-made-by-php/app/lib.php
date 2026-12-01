<?php
function db(): mysqli
{
    static $db = null;
    return $db ??= new mysqli('fixture-db', 'fixture', 'fixturePassword00', 'fixture');  // a throwaway test database
}

class Router
{
    private array $routes = [];

    public function add(string $method, string $path, array $handler): void
    {
        $this->routes["$method $path"] = $handler;
    }

    public function dispatch(string $method, string $path): void
    {
        $handler = $this->routes["$method $path"] ?? null;
        if (!$handler) {
            http_response_code(404);
            return;
        }
        echo json_encode(call_user_func([new $handler[0](), $handler[1]]));
    }
}

class CustomerController
{
    public function list(): array
    {
        return Store::all('SELECT id, name FROM customers ORDER BY id');
    }
}

class InvoiceController
{
    public function create(): array
    {
        $customer = Store::all('SELECT id FROM customers ORDER BY id LIMIT 1')[0]['id'];
        $st = db()->prepare('INSERT INTO invoices (customer_id, total) VALUES (?, ?)');  // a prepared statement
        $total = 12.5;
        $st->bind_param('id', $customer, $total);
        $st->execute();
        return ['id' => db()->insert_id];
    }
}

class Store
{
    // The database layer: the nearest PHP frame to every query, which the handler rule looks past.
    public static function all(string $sql): array
    {
        return db()->query($sql)->fetch_all(MYSQLI_ASSOC);
    }
}
