# rest_json: Optum's own client for a JSON REST API (in-house). Copied into generated services.
import requests


def rest_json(method, url, auth=None, body=None, params=None, headers=None):
    """One call; the JSON answer, or an error raised with the status."""
    r = requests.request(method, url, auth=auth, json=body, params=params, headers=headers, timeout=60)
    r.raise_for_status()
    return r.json() if r.content else None
