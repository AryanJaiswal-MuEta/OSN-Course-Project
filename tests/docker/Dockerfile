FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends build-essential python3 iproute2 procps ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /opt/osn
COPY . .
RUN make -j4 all build/counter build/job_fixture build/stream_fixture build/sha256_driver build/release_job build/release_sleep build/release_output build/release_fail build/release_limit
ENV PYTHONUNBUFFERED=1
