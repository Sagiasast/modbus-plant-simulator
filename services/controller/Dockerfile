# syntax=docker/dockerfile:1
# Build context: the services directory, because the controller is built
# against the plant's register map (plant/include/panel/registers.hpp).

# ---- build and test -------------------------------------------------------
FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake ninja-build libgtest-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY plant/include/panel/registers.hpp plant/include/panel/registers.hpp
COPY controller controller
RUN cmake -S controller -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCONTROLLER_WERROR=ON \
 && cmake --build /build \
 && ctest --test-dir /build --output-on-failure

# ---- runtime --------------------------------------------------------------
FROM debian:trixie-slim AS runtime
RUN useradd --system --create-home controller
COPY --from=build /build/controller /usr/local/bin/controller
USER controller
WORKDIR /home/controller
ENTRYPOINT ["controller"]
