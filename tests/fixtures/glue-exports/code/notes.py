import requests


def add_note(text):
    requests.post("https://crm.example.com/api/notes", json={"text": text})
