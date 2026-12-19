# Linux environment for the host (simulator) build. The host build links ALSA,
# so it does not build natively on macOS. See README.md next to this file.
FROM debian:bookworm

RUN apt-get update && apt-get install -y --no-install-recommends \
		build-essential git pkg-config ca-certificates python3 \
		libsdl2-dev libfreetype-dev libopusfile-dev \
		libwavpack-dev libasound2-dev \
	&& rm -rf /var/lib/apt/lists/*

WORKDIR /src/sonix-player
