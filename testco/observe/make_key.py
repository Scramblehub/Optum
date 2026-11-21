#!/usr/bin/env python3
"""Make the test company's pseudonymisation key: 32 random bytes, hex, readable by its owner only.

    python3 testco/observe/make_key.py            # writes testco/keys/pseudonym.key (keeps an existing one)

At a real company the key is theirs: made and kept in their secrets manager, mounted read-only
into the recorder, never stored next to the recordings and never given to Optum's analysts.
Without it the recorder withholds personal values instead of recording them.
"""
import os
import secrets

path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "keys", "pseudonym.key")
os.makedirs(os.path.dirname(path), exist_ok=True)
if os.path.exists(path):
    print(f"{os.path.normpath(path)} exists; kept (a new key would make new tokens for the same people)")
else:
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    os.write(fd, secrets.token_hex(32).encode() + b"\n")
    os.close(fd)
    print(f"wrote {os.path.normpath(path)}")
