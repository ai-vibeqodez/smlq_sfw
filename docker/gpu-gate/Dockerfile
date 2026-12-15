# Dev-only render lease gate; it speaks HTTP to llama-swap and never controls Docker.
FROM python:3.12-slim@sha256:4a68d3169325c47e1bafbb86425220f03fbdff6f079a419e8d39407183288217
WORKDIR /app
COPY gate.py /app/gate.py
USER 10001:10001
EXPOSE 8080
ENTRYPOINT ["python3", "/app/gate.py"]
