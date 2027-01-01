# syntax=docker/dockerfile:1
# Build context: the services directory, because the image serves the
# dashboard too (dashboard/), and the two share one sample as their contract
# (dashboard/tests/sample.json).

# ---- the dashboard: test and build -----------------------------------------
FROM node:24-alpine AS dashboard
WORKDIR /src/dashboard
# The compiler is the only thing downloaded, at the versions of the lock file.
COPY dashboard/package.json dashboard/package-lock.json ./
RUN npm ci
COPY dashboard ./
RUN npm test && npm run build

# ---- the gateway: test and build -------------------------------------------
FROM golang:1.27 AS build
WORKDIR /src
COPY gateway gateway
COPY dashboard/tests/sample.json dashboard/tests/sample.json
WORKDIR /src/gateway
# No dependencies outside the standard library, so nothing is downloaded.
RUN test -z "$(gofmt -l .)" \
 && go vet ./... \
 && go test ./... \
 && CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o /gateway ./cmd/gateway

# ---- runtime --------------------------------------------------------------
# One static binary and the files of the page, and nothing else.
FROM scratch AS runtime
COPY --from=build /gateway /gateway
COPY --from=dashboard /src/dashboard/dist /web
USER 65534:65534
# The dashboard, REST and WebSocket, and the proxy the controller connects through.
EXPOSE 8080 1503
ENTRYPOINT ["/gateway", "-web", "/web"]
