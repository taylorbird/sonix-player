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

## Device build

```sh
sonix-player/tools/dev/build-target.sh
```

This builds `sonix_player` for the players and copies it, with
`sonix_launch`, to `sonix-player/build_test/`. It builds on a Docker volume,
because the toolchain's glibc build needs a case-sensitive filesystem and the
macOS default is not one. The first run builds the MIPS toolchain and takes a
long time. Later runs copy the tracked and new files across and rebuild what
changed.

To try the binary on a player without flashing, use **Run dev build from
microSD** (see the main README): copy `build_test/sonix_player` to the root of
the card and reboot.

## Unit tests

`make abs-test` (in `sonix-player/`) builds plain C tests against libc only.
It runs natively on macOS as well as in the container.
