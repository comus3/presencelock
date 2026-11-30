#!/bin/bash
# parity: presencelock's C pixel + detector path against OpenCV (cv2.FaceDetectorYN, what
# presencelock.py used) on your own photos. Not part of `make check`: it needs a Python with
# OpenCV (PARITY_PYTHON; e.g. `uv venv`, `uv pip install
# opencv-python-headless`) and pictures with faces, and no photo lives in this repository.
#   tests/parity.sh [PICTURE_DIR]      default ~/Pictures
# Passes when no picture changes verdict (face / no face), scores differ by < 0.001, and the face the
# reaction cam follows is the same box within a pixel.
set -euo pipefail
here="$(dirname "$(readlink -f "$0")")"
py="${PARITY_PYTHON:-$HOME/.local/state/presencelock/venv/bin/python}"
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
nice make -s -C "$here/.." BUILD="$work/build" "$work/build/pl-probe"
nice "$py" "$here/parity_ref.py" "${1:-$HOME/Pictures}" "$work" 2>/dev/null
"$work/build/pl-probe" "$here/../yunet_presence.onnx" 640 480 "$work"/*.frame.bgr | paste - "$work/ref.txt" | awk '
    { d = $1 - $5; if (d < 0) d = -d
      if ($5 >= 0.01 && d > worst) worst = d            # (OpenCV reports nothing under 0.01)
      if (($1 >= 0.6) != ($5 >= 0.6)) flips++
      if ($5 >= 0.6) faces++ }
    END { printf "%d pictures (%d with a face): worst score difference %.6f, %d verdict change(s)\n", NR, faces, worst, flips
          exit !(NR > 0 && flips == 0 && worst < 0.001) }'
# the reaction cam's pick: same face, box within a pixel
"$work/build/pl-probe" --faces "$here/../yunet_faces.onnx" 640 480 "$work"/*.frame.bgr | paste - "$work/boxes.txt" | awk '
    { if (($1 == "none") != ($(NF == 2 ? 2 : 6) == "none")) { differ++; next }
      if ($1 == "none") next
      faces++
      for (i = 1; i <= 4; i++) { d = $i - $(i + 5); if (d < 0) d = -d; if (d > worst) worst = d } }
    END { printf "%d faces to follow: worst box difference %.2f px, %d picture(s) where only one side found a face\n", faces, worst, differ
          exit !(differ == 0 && worst < 1.0) }'
