# syntax=docker/dockerfile:1
FROM golang:1.22-alpine AS build
WORKDIR /src
RUN apk add --no-cache git ca-certificates
COPY go.mod go.sum ./
RUN go mod download
COPY . .
RUN CGO_ENABLED=0 GOOS=linux go build -ldflags="-s -w" -o /out/nemo-api ./cmd/server

FROM alpine:3.20
RUN apk add --no-cache ca-certificates tzdata
WORKDIR /app
COPY --from=build /out/nemo-api /app/nemo-api
ENV HTTP_ADDR=:8080
ENV DATABASE_PATH=/data/nemo.json
EXPOSE 8080
VOLUME ["/data"]
USER nobody
ENTRYPOINT ["/app/nemo-api"]
