"""The PHP layer's framework rules for made-by: which frame is a request's handler.

PHP applications answer every request through one front controller (index.php), so the function that
handled a request is not the bottom of its stack, nor the nearest frame to a query (the database layer:
wpdb::_do_query, Espo's DefaultSqlExecutor). It is the frame a framework's router called: the one just
above (called by) the router's dispatch frame. The routers known so far, by the frame that dispatches:
"""

DISPATCHERS = {
    "WP_REST_Server::respond_to_request": "WordPress REST API (WooCommerce's /wp-json/wc/v3)",
    "Espo\\Core\\Api\\ControllerActionProcessor::process": "EspoCRM API (/api/v1)",
}


def handler(names, extra=()):
    """The handler in a stack (innermost first, each frame's name or None): the frame the dispatcher
    called, if a known dispatcher is on the stack. extra: a company's own routers' dispatch frames
    (made_by_to_trace.py --php-dispatcher Router::dispatch)."""
    for i, n in enumerate(names):
        if (n in DISPATCHERS or n in extra) and i > 0:
            for callee in reversed(names[:i]):  # nearest the dispatcher first: the routed call
                if callee:
                    return callee
    return None
