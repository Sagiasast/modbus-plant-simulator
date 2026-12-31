# syntax=docker/dockerfile:1

# ---- build and test -------------------------------------------------------
FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake ninja-build libgtest-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPLANT_WERROR=ON \
 && cmake --build /build \
 && ctest --test-dir /build --output-on-failure

# ---- runtime --------------------------------------------------------------
FROM debian:trixie-slim AS runtime
RUN useradd --system --create-home plant
COPY --from=build /build/plant_server /build/plant_headless /usr/local/bin/
USER plant
WORKDIR /home/plant
# Modbus TCP. The standard port 502 would need root.
EXPOSE 1502
ENTRYPOINT ["plant_server"]
