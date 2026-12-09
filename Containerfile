# Imagen base
FROM golang:1.27.4-alpine3.24 AS base

ENV DIR=/server

WORKDIR $DIR

COPY . .

RUN go build -o app .

EXPOSE 8080

CMD ["./app"]
