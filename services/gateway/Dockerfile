# syntax=docker/dockerfile:1

# ---- build and test -------------------------------------------------------
FROM golang:1.27 AS build
WORKDIR /src
COPY . .
# No dependencies outside the standard library, so nothing is downloaded.
RUN test -z "$(gofmt -l .)" \
 && go vet ./... \
 && go test ./... \
 && CGO_ENABLED=0 go build -trimpath -ldflags="-s -w" -o /gateway ./cmd/gateway

# ---- runtime --------------------------------------------------------------
# One static binary and nothing else.
FROM scratch AS runtime
COPY --from=build /gateway /gateway
USER 65534:65534
# REST and WebSocket, and the proxy the controller connects through.
EXPOSE 8080 1503
ENTRYPOINT ["/gateway"]
