# Building the simulator on macOS

The host build links ALSA (`-lasound`), so it only builds on Linux. This
Dockerfile gives a Debian environment with the simulator's dependencies. It
works with Docker Desktop, OrbStack or Podman, on Apple Silicon or Intel.

From the repository root:

```sh
docker build -t sonix-dev sonix-player/tools/dev
docker run --rm -v "$PWD":/src sonix-dev make host -j8
```

The binary, `sonix-player/sonix_player_host`, is a Linux binary. Run it in the
container too.

## Running it

Without a display, run it headless. This is enough to check that it starts
and to read its log:

```sh
docker run --rm -v "$PWD":/src sonix-dev sh -c '
  mkdir -p /tmp/sim/usr &&
  cp -r ../sonix-packer/assets/R1/usr/resource /tmp/sim/usr/ &&
  cp sonix_player_host /tmp/sim/ && cd /tmp/sim &&
  SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy timeout 10 ./sonix_player_host'
```

To see the window (not yet tried), install XQuartz, enable "Allow connections from network
clients" in its settings, run `xhost +localhost`, and add
`-e DISPLAY=host.docker.internal:0` to `docker run` (drop `SDL_VIDEODRIVER`).

## Unit tests

`make abs-test` (in `sonix-player/`) builds plain C tests against libc only.
It runs natively on macOS as well as in the container.
