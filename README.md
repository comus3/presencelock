# presencelock

Locks your session when nobody is at the desk, by looking through the webcam only when you
stop typing.

- While you use the keyboard or mouse, the camera stays **off** (no LED).
- After a few seconds without input, the camera turns on and looks for a face.
  - Face seen: camera off again, another look every few seconds while you stay idle.
  - Nobody: the camera stays on until a face shows up, input comes back, or the absence
    limit passes; then the session is locked.
- It never locks while another program uses the camera or records from a microphone (a call),
  when the lens is covered, when the camera cannot be opened, or (optionally) while a
  fullscreen video plays.

Nothing is recorded: frames live in memory for one look. Face detection is YuNet
(OpenCV Zoo) run with onnxruntime, on one thread. The daemon is one thread and about 15-45 MB.

Wayland only: input idleness comes from the compositor (`ext-idle-notify-v1`, input-only
notifications where the compositor has version 2, so idle inhibitors such as a playing
browser tab do not blind it).

Also built: `reactcam-face`, a helper that writes square, mirrored, face-following camera
frames to stdout (see the top of `src/reactcam-face.c` for the protocol).

## Build

Needs gcc, make, wayland + wayland-protocols, libpulse, systemd (libsystemd), onnxruntime.

    make check                                   # unit tests under ASan + UBSan
    make install-flat DEST=~/.local/lib/presencelock   # one directory in your home
    sudo make install PREFIX=/usr/local            # or system-wide (links in bin/)

The build is strict on purpose (`strict.mk`): every warning is an error, the static analyzer
runs, the binaries are hardened.

## Run

    ~/.local/lib/presencelock/presencelock           # the daemon
    ~/.local/lib/presencelock/presencelock --check   # one look, printed; nothing is locked

`examples/presencelock.service` is a systemd user unit. Settings are environment variables,
all optional (see the top of `src/main.c`): `PRESENCE_IDLE`, `PRESENCE_ABSENT`,
`PRESENCE_RECHECK`, `PRESENCE_DEVICE`, `PRESENCE_LOCK_CMD` (default `loginctl lock-session`),
`PRESENCE_LOCKERS`, `PRESENCE_FULLSCREEN_CMD`, `PRESENCE_WAYBAR_SIGNAL`, `PRESENCE_EVENT_SOCKET`.
`SIGUSR1` pauses and resumes.

## Models

`yunet_presence.onnx` and `yunet_faces.onnx` are YuNet's weights
(`face_detection_yunet_2023mar.onnx`, from [OpenCV Zoo](https://github.com/opencv/opencv_zoo),
MIT licence) with a free input size and the unused heads cut; `tools/make_presence_model.py`
makes them again. `tests/parity.sh` compares this program's scores and boxes with OpenCV's on
your own pictures.

## Packaging

`packaging/PKGBUILD` builds the tagged release for Arch Linux (`makepkg -si` in that folder).

## Licence

Copyright (C) 2026 Côme Plantin-Carrenard

GPL-3.0-or-later (see `LICENSE`). The YuNet model files keep their MIT licence.

I use it every day and keep it maintained. No guarantees, patches welcome.
