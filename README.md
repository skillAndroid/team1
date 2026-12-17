# Term Project, Team 1

**Team number:** 1
**Team leader:** RISKALIEV KOBILBEK (U2210190)

I work alone. With the professor's permission I built one part of the project: the **worker**.

## Declared components and owners

| Component | Owner | Status |
|---|---|---|
| Protocol and client | RISKALIEV KOBILBEK | not built |
| Scheduler and policy | RISKALIEV KOBILBEK | not built |
| Worker and limits | RISKALIEV KOBILBEK | built and tested on two machines |
| Durability and recovery | RISKALIEV KOBILBEK | not built |
| Operations and report | RISKALIEV KOBILBEK | Makefile, repository, report.pdf |

## Files

- `src/worker.c` - the worker: fork, setpgid, exec `/bin/sh -c`, one pipe for stdout and stderr, timeout kill of the whole process group, cancel, no zombies, clean SIGTERM
- `src/stub_server.c` - a fake server that sends typed lines to one worker and prints its replies (used only for testing the worker)
- `tests/test_worker.sh` - runs the worker against the stub on one machine
- `report.pdf` - the report

## Build

    make

## Run on two machines

Machine 1 (stub server, example address 192.168.0.107):

    ./stub_server 5000

Machine 2 (worker, started with the server's address, not 127.0.0.1):

    ./worker 192.168.0.107 5000 1

Then type protocol lines into the stub terminal, for example:

    JOB T1-1 10 echo hello
    JOB T1-2 60 sleep 30
    CANCEL T1-2

Tested on two Ubuntu virtual machines with bridged networking.
