.PHONY: build test lint

# Compile QuickJS to machine code for amd64, arm64 and arm. Needs Zig 0.17.1, other versions create
# other files.
build:
		sh csrc/build.sh .

test:
	./test.sh

lint:
	golangci-lint run
