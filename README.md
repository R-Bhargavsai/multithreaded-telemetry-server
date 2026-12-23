# Multithreaded Telemetry Server (C++17)

A TCP telemetry ingestion prototype for simulated marine/robotic vehicles. Multiple vehicle clients stream newline-delimited CSV telemetry records. The server accepts concurrent TCP connections, hands parsed records to a worker thread pool, appends records to a CSV log, and reports throughput and queue latency.

## Architecture

`Vehicle simulator threads -> TCP sockets -> server client handlers -> thread-safe work queue -> worker pool -> telemetry.csv + metrics`

- **Networking:** TCP sockets; one client-reader thread per connected simulator.
- **Concurrency:** configurable worker pool processes records concurrently.
- **Protocol:** one CSV record per line: `vehicle,sequence,speed,battery,latitude,longitude,sent_at_ms`.
- **Logging:** synchronized append to `telemetry.csv`.
- **Metrics:** processed messages, invalid records, average throughput (messages/sec), average queue latency and maximum queue latency. Queue latency is measured from server receipt to worker processing start; it is not network round-trip latency.

## Build (Windows / Visual Studio 2022)

Install CMake and Visual Studio Build Tools with the Desktop development with C++ workload.

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Executables are normally under `build\Release\` for Visual Studio generators.

## Run

Open two PowerShell terminals in the project directory.

Terminal 1 — start server (port 9000, 4 workers):

```powershell
.\build\Release\telemetry_server.exe 9000 4
```

Terminal 2 — simulate 25 vehicles, 2,000 messages each, unlimited send rate:

```powershell
.\build\Release\vehicle_simulator.exe 25 2000 0
```

Arguments: `vehicle_simulator <vehicle_count> <messages_per_vehicle> <messages_per_second_per_vehicle; 0=unlimited> <host> <port>`.

Stop the server with Ctrl+C. Final metrics are printed and records are appended to `telemetry.csv`.

## Benchmark methodology

Run a baseline with one worker, then repeat with 2, 4, and 8 workers using the same simulator load. Record the server's final **average throughput**, **average queue latency**, **maximum queue latency**, and invalid-record count. Repeat each configuration at least three times and report the median throughput and latency. Keep the vehicle count, messages per vehicle, machine, build configuration, and network path constant. Do not put unmeasured performance claims on a resume.

Suggested test matrix:

| Run | Vehicles | Messages/vehicle | Workers |
|---|---:|---:|---:|
| A | 10 | 1,000 | 1 |
| B | 10 | 1,000 | 2 |
| C | 10 | 1,000 | 4 |
| D | 25 | 2,000 | 4 |
| E | 50 | 2,000 | 8 |

## Current limitations / next improvements

This is an educational prototype, not production marine telemetry software. It currently uses one reader thread per client, a single synchronized CSV writer, an unbounded task queue, and a simple CSV protocol. Production hardening would add bounded backpressure, robust framing and validation, per-worker batching or a dedicated logging queue, authentication/TLS, reconnect handling, structured metrics (p50/p95/p99), and graceful shutdown of active clients.
