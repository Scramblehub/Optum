"""Settings shared by the company's scripts: where its tools live and how to log in.

These are the company's own scripts (the glue Optum analyses and, in stage 1, replaces); they
call the tools by their internal names, through the recording proxy.
"""
import os

SHOP = os.environ.get("SHOP_URL", "http://shop.testco.internal:8080/wp-json/wc/v3")
SHOP_AUTH = ("admin", "testcoShopApiPassword00")
ACCOUNTING = os.environ.get("ACCOUNTING_URL", "http://accounting.testco.internal:8069/jsonrpc")
ACCOUNTING_DB, ACCOUNTING_LOGIN, ACCOUNTING_PASSWORD = "testco", "admin", "admin"
PAYMENTS = os.environ.get("PAYMENTS_URL", "http://payments.testco.internal:12111")
PAYMENTS_KEY = "sk_test_123"
HOOKS = os.environ.get("HOOKS_URL", "http://hooks.testco.internal:3000")
CRM = os.environ.get("CRM_URL", "http://crm.testco.internal:8090/api/v1")
CRM_AUTH = ("admin", "testcoCrmApiPassword00")  # a fixed test credential, like the others
SHEETS = os.environ.get("SHEETS_URL", "http://sheets.testco.internal:8484/api")
FORMS = os.environ.get("FORMS_URL", "http://forms.testco.internal:8086/api/v2")


def tool_tokens():
    """The API keys the spreadsheet and forms tools issued (kept where the company keeps secrets)."""
    import json
    return json.load(open(os.environ.get("TOOL_TOKENS", "/data/tool_tokens.json")))
