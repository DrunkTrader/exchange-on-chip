# The relay for a Linux server, x64 or arm64. The first build takes a while because it compiles OpenSSL.
# Debian 13, because the libraries need CMake 3.30 and Ubuntu 24.04 has 3.28.
FROM debian:trixie AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates cmake curl g++ git linux-libc-dev make ninja-build perl pkg-config tar unzip zip
# The same commit as "builtin-baseline" in vcpkg.json, so every build gets the same libraries.
ENV VCPKG_FORCE_SYSTEM_BINARIES=1 VCPKG_ROOT=/vcpkg
RUN git clone -q https://github.com/microsoft/vcpkg /vcpkg \
    && git -C /vcpkg checkout -q c941d5e450738629213a60ab8911fd26efca7c6e \
    && /vcpkg/bootstrap-vcpkg.sh -disableMetrics
WORKDIR /src
COPY vcpkg.json .
RUN --mount=type=cache,target=/root/.cache/vcpkg /vcpkg/vcpkg install --x-install-root=/libraries
COPY . .
RUN cmake -S . -B build -G Ninja -DEXCHANGE_RELAY=ON -DVCPKG_MANIFEST_INSTALL=OFF \
        -DVCPKG_INSTALLED_DIR=/libraries -DCMAKE_TOOLCHAIN_FILE=/vcpkg/scripts/buildsystems/vcpkg.cmake \
    && cmake --build build \
    && build/engine_test 200000 && build/protocol_test

FROM debian:trixie-slim
WORKDIR /app
COPY --from=build /src/build/relay ./
COPY web web
COPY docs/system-design.html docs/
ENTRYPOINT ["/app/relay"]
