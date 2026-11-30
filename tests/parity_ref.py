"""parity.sh's reference: what OpenCV (as presencelock.py used it) says of each picture.

  parity_ref.py PICTURE_DIR OUT_DIR

Each picture stands in for a 640x480 camera frame: written raw (NNN.frame.bgr) for pl-probe,
and scored here into OUT_DIR/ref.txt as `NNN score mean-gray gray-deviation`; OUT_DIR/boxes.txt has
the face the reaction cam would follow (`x y w h score` or `none`). Dev tool only.
"""
import glob
import os
import sys

import cv2

cv2.setNumThreads(1)
MODEL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "face_detection_yunet_2023mar.onnx")


def main(pictures: str, out: str) -> None:
    det = cv2.FaceDetectorYN.create(MODEL, "", (320, 240), 0.01, 0.3, 5000)
    files = sorted(f for ext in ("jpg", "jpeg", "png", "JPG") for f in glob.glob(os.path.join(pictures, "**", f"*.{ext}"), recursive=True))
    n = 0
    with open(os.path.join(out, "ref.txt"), "w") as ref, open(os.path.join(out, "boxes.txt"), "w") as boxes:
        for path in files[:200]:
            img = cv2.imread(path)
            if img is None:
                continue
            frame = cv2.resize(img, (640, 480))
            small = cv2.resize(frame, (320, 240))
            det.setInputSize((320, 240))
            _, faces = det.detect(small)
            score = float(max(f[-1] for f in faces)) if faces is not None and len(faces) else 0.0
            gray = cv2.cvtColor(small, cv2.COLOR_BGR2GRAY)
            frame.tofile(os.path.join(out, f"{n:03d}.frame.bgr"))
            ref.write(f"{n:03d} {score:.6f} {gray.mean():.4f} {gray.std():.4f}\n")
            # the face the reaction cam follows: threshold 0.6, largest area x score
            det6 = cv2.FaceDetectorYN.create(MODEL, "", (320, 240), 0.6, 0.3, 5000)
            _, strong = det6.detect(small)
            if strong is None or not len(strong):
                boxes.write("none\n")
            else:
                b = max(strong, key=lambda f: float(f[2] * f[3]) * float(f[-1]))
                boxes.write(f"{b[0]:.2f} {b[1]:.2f} {b[2]:.2f} {b[3]:.2f} {b[-1]:.6f}\n")
            n += 1


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
