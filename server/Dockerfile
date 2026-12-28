# docker build -t p4cam . && docker run -d --name p4cam --restart unless-stopped -v ./p4cam.conf:/etc/p4cam.conf:ro p4cam
# Built for the CPU of this machine. For another one: --build-arg ARCH=x86-64-v3
FROM debian:13-slim AS build
ARG ARCH=native
RUN apt-get update && apt-get install -y --no-install-recommends g++ make
COPY . /src
RUN make -C /src clean p4cam ARCH=$ARCH

FROM debian:13-slim
RUN apt-get update && apt-get install -y --no-install-recommends ffmpeg && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/p4cam /usr/local/bin/p4cam
CMD ["p4cam", "/etc/p4cam.conf"]
