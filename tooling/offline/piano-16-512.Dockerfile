# Debian runtime only. Use stdin so neither private nor repository files enter the build context.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends python3 mtools && \
    rm -rf /var/lib/apt/lists/*
ENV PYTHONDONTWRITEBYTECODE=1 LC_ALL=C.UTF-8
WORKDIR /kit
ENTRYPOINT ["python3", "-B", "/kit/tools/piano-update-16-512"]
