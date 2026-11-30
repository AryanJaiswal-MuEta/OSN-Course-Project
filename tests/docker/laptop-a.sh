#!/bin/sh
set -eu
./build/scheduler 8080 PRIORITY > /tmp/scheduler.log 2>&1 &
scheduler=$!
./build/worker -cores 1 -ram 512 > /tmp/worker-a.log 2>&1 &
worker=$!
trap 'kill -TERM "$worker" "$scheduler" 2>/dev/null || true; wait; exit' TERM INT
wait "$scheduler"
