# soap_xml: Optum's own client for a SOAP service (in-house). Copied into generated services.
import xml.etree.ElementTree as ET

import requests

SOAP_ENV = "http://schemas.xmlsoap.org/soap/envelope/"


class SoapFault(Exception):
    """The service answered with a SOAP Fault."""


def _element(parent, name, value, ns):
    tag = f"{{{ns}}}{name}" if ns else name
    if isinstance(value, list):
        for v in value:
            _element(parent, name, v, ns)
        return
    el = ET.SubElement(parent, tag)
    if isinstance(value, dict):
        for k, v in value.items():
            _element(el, k, v, ns)
    elif value is not None:
        el.text = str(value)


def _value(el):
    kids = list(el)
    if not kids:
        text = (el.text or "").strip()
        try:
            return float(text) if "." in text else int(text)
        except ValueError:
            return text
    out = {}
    for k in kids:
        name = k.tag.split("}")[-1]
        v = _value(k)
        if name in out:
            out[name] = out[name] if isinstance(out[name], list) else [out[name]]
            out[name].append(v)
        else:
            out[name] = v
    return out


def soap_xml(url, operation, fields, namespace="", action=None, auth=None, headers=None):
    """One operation: its fields (a dict, as infer and plan read SOAP) in an envelope's Body under the
    operation's element; the answer's element read back the same way ({"OrderId": ..., ...}), or
    SoapFault."""
    env = ET.Element(f"{{{SOAP_ENV}}}Envelope")
    body = ET.SubElement(env, f"{{{SOAP_ENV}}}Body")
    _element(body, operation, fields or {}, namespace)
    h = {"Content-Type": "text/xml; charset=utf-8", "SOAPAction": action or operation, **(headers or {})}
    r = requests.post(url, data=ET.tostring(env, encoding="utf-8"), auth=auth, headers=h, timeout=60)
    root = ET.fromstring(r.content) if r.content else None
    b = root.find(f"{{{SOAP_ENV}}}Body") if root is not None else None
    first = list(b)[0] if b is not None and len(b) else None
    if first is not None and first.tag.split("}")[-1] == "Fault":
        raise SoapFault(ET.tostring(first, encoding="unicode"))
    r.raise_for_status()
    return _value(first) if first is not None else None
