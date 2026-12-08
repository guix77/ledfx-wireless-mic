FROM alpine:latest
RUN apk add --no-cache bash pulseaudio-utils socat
COPY bridge.sh /usr/local/bin/bridge
ENTRYPOINT ["/bin/bash", "/usr/local/bin/bridge"]
