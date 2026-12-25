FROM alpine:3.25.1@sha256:deacde40308b959536d03736c06b3d40e090189155a25fe244ec5c606cf9dc2e AS builder

RUN apk add --no-cache build-base
WORKDIR /src
COPY anashs/ /src/
RUN gcc -O3 -Wall -Wextra -pedantic -o /src/anashs anashs.c

FROM alpine:3.25.1@sha256:deacde40308b959536d03736c06b3d40e090189155a25fe244ec5c606cf9dc2e

COPY --from=builder /src/anashs /usr/local/bin/anashs
COPY . /site

EXPOSE 80
HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
  CMD wget -q -O /dev/null http://127.0.0.1:80/ || exit 1
CMD ["anashs", "-p", "80", "-h", "*", "/site"]
