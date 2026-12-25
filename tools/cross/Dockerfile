# Cross compilers and QEMU user emulation for "make check-cross".
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
        make qemu-user \
        gcc-powerpc-linux-gnu libc6-dev-powerpc-cross \
        gcc-s390x-linux-gnu libc6-dev-s390x-cross \
        gcc-aarch64-linux-gnu libc6-dev-arm64-cross \
        gcc-arm-linux-gnueabihf libc6-dev-armhf-cross
