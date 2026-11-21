# Where the company's own scripts run (nightly_sync.py, vip_report.py, the business driver).
FROM python:3.12-slim
RUN pip install --no-cache-dir requests==2.32.3 "psycopg[binary]==3.2.3"
WORKDIR /company
CMD ["sleep", "infinity"]
