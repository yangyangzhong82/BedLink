FROM golang:1.24-alpine AS build
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download
COPY cmd ./cmd
COPY internal ./internal
RUN CGO_ENABLED=0 go build -o /bedlink-server ./cmd/bedlink-server

FROM scratch
COPY --from=build /bedlink-server /bedlink-server
USER 65532:65532
ENTRYPOINT ["/bedlink-server", "-config", "/etc/bedlink/bedlink-server.json"]
