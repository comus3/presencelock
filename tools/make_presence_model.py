#!/usr/bin/env python3
"""One-off: derive presencelock's model from OpenCV Zoo's YuNet (needs `pip install onnx`).

  make_presence_model.py face_detection_yunet_2023mar.onnx yunet_presence.onnx
  make_presence_model.py --boxes face_detection_yunet_2023mar.onnx yunet_faces.onnx

The zoo file declares a fixed 1x3x640x640 input; OpenCV ignores that and feeds the frame's own
size, onnxruntime refuses to. The weights are untouched: the input's height and width become free
dimensions, and the heads nobody reads are cut: presence only needs the face scores (cls_*, obj_*),
the reaction cam (--boxes) the boxes too (bbox_*); the landmarks go in both.
"""
import sys

import onnx
from onnx.utils import Extractor

KEEP = ["cls_8", "cls_16", "cls_32", "obj_8", "obj_16", "obj_32"]


BOXES = ["bbox_8", "bbox_16", "bbox_32"]


def main(src: str, dst: str, boxes: bool = False) -> None:
    model = onnx.load(src)
    del model.graph.value_info[:]                      # stale fixed shapes
    model = Extractor(model).extract_model(["input"], KEEP + (BOXES if boxes else []))
    del model.graph.value_info[:]
    dims = model.graph.input[0].type.tensor_type.shape.dim
    dims[2].dim_param, dims[3].dim_param = "height", "width"
    for out in model.graph.output:
        out.type.tensor_type.shape.dim[1].dim_param = "cells"
    onnx.checker.check_model(model)
    onnx.save(model, dst)


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a != "--boxes"]
    main(args[0], args[1], boxes="--boxes" in sys.argv[1:])
