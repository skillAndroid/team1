all: worker stub_server
worker: src/worker.c
	gcc -Wall -o worker src/worker.c
stub_server: src/stub_server.c
	gcc -Wall -o stub_server src/stub_server.c
clean:
	rm -f worker stub_server
