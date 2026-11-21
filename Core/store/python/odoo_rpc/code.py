# odoo_rpc: Optum's own client for Odoo's JSON-RPC (in-house). Copied into generated services.
import requests


def odoo_rpc(url, db, uid, password, model, method, args, kwargs=None):
    """execute_kw: `args` is the positional list, `kwargs` the keyword arguments. Raises on an error answer."""
    body = {"jsonrpc": "2.0", "method": "call", "params": {
        "service": "object", "method": "execute_kw",
        "args": [db, uid, password, model, method, list(args), dict(kwargs or {})]}}
    out = requests.post(url, json=body, timeout=60).json()
    if out.get("error"):
        raise RuntimeError(out["error"]["data"]["message"])
    return out["result"]
