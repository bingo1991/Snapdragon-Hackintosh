#!/usr/bin/env python3
"""Generate clean valid CoreML .mlmodelc directories (MIL + BLOBFILE weight.bin + metadata.json + coremldata.bin)
for end-to-end CoreML MLModel + _ANEClient verification against MLComputeUnitsCPUOnly."""
from __future__ import annotations
import json
import math
import os
import struct
import sys

def pb_varint(n: int) -> bytes:
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)

def pb_len_field(fnum: int, data: bytes) -> bytes:
    return pb_varint((fnum << 3) | 2) + pb_varint(len(data)) + data

def pb_var_field(fnum: int, val: int) -> bytes:
    return pb_varint((fnum << 3) | 0) + pb_varint(val)

def encode_feature_desc(name: str, shape: list[int], dtype_code: int = 65552) -> bytes:
    # ArrayFeatureType: field 1 (repeated int64 shape), field 2 (dataType: FLOAT16=65552, FLOAT32=65568)
    arr = b"".join(pb_var_field(1, d) for d in shape) + pb_var_field(2, dtype_code)
    ftype = pb_len_field(5, arr)  # FeatureType.multiArrayType = field 5
    return pb_len_field(1, name.encode()) + pb_len_field(3, ftype)

def encode_image_feature_desc(name: str, width: int, height: int, color_space: int = 20) -> bytes:
    # ImageFeatureType: field 1 (width), field 2 (height), field 3 (colorSpace: RGB=20, BGR=30, GRAYSCALE=10)
    img = pb_var_field(1, width) + pb_var_field(2, height) + pb_var_field(3, color_space)
    ftype = pb_len_field(4, img)  # FeatureType.imageType = field 4
    return pb_len_field(1, name.encode()) + pb_len_field(3, ftype)

def build_coremldata(in_name: str, in_shape: list[int], out_name: str, out_shape: list[int],
                     dtype_code: int = 65552, in_image_wh: tuple[int, int] | None = None) -> bytes:
    if in_image_wh is not None:
        desc = pb_len_field(1, encode_image_feature_desc(in_name, in_image_wh[0], in_image_wh[1], 20))
    else:
        desc = pb_len_field(1, encode_feature_desc(in_name, in_shape, dtype_code))
    desc += pb_len_field(10, encode_feature_desc(out_name, out_shape, dtype_code))
    # Binary header matching macOS CoreML.framework MLProgram compiled coremldata.bin (83B header + desc + 16B tail)
    hdr = bytearray(83)
    struct.pack_into("<I", hdr, 0, 502)
    struct.pack_into("<I", hdr, 4, 9)
    struct.pack_into("<Q", hdr, 28, 7)
    hdr[36:43] = b"generic"
    struct.pack_into("<I", hdr, 43, 9)
    struct.pack_into("<Q", hdr, 75, len(desc))
    tail = struct.pack("<QQ", 502, 0)
    return bytes(hdr) + desc + tail

class BlobWriter:
    def __init__(self):
        # 64-byte file header: count placeholder + version 2
        self.buf = bytearray(64)
        struct.pack_into("<II", self.buf, 0, 0, 2)
        self.count = 0

    def add_raw(self, payload: bytes, dtype_tag: int = 1) -> int:
        chunk_off = len(self.buf)
        data_off = chunk_off + 64
        hdr = bytearray(64)
        struct.pack_into("<IIQQ", hdr, 0, 0xDEADBEEF, dtype_tag, len(payload), data_off)
        self.buf.extend(hdr)
        self.buf.extend(payload)
        while len(self.buf) % 64 != 0:
            self.buf.append(0)
        self.count += 1
        struct.pack_into("<I", self.buf, 0, self.count)
        return chunk_off

    def add_f16(self, vals: list[float]) -> int:
        return self.add_raw(struct.pack(f"<{len(vals)}e", *vals), 1)

def write_mlmodelc(out_dir: str, name: str, in_name: str, in_shape: list[int],
                   out_name: str, out_shape: list[int], mil_text: str, blob: BlobWriter,
                   in_image_wh: tuple[int, int] | None = None):
    os.makedirs(os.path.join(out_dir, "weights"), exist_ok=True)
    with open(os.path.join(out_dir, "model.mil"), "w") as f:
        f.write(mil_text)
    with open(os.path.join(out_dir, "weights", "weight.bin"), "wb") as f:
        f.write(blob.buf)
    with open(os.path.join(out_dir, "coremldata.bin"), "wb") as f:
        f.write(build_coremldata(in_name, in_shape, out_name, out_shape, 65552, in_image_wh=in_image_wh))
    if in_image_wh is not None:
        in_schema = {
            "name": in_name, "type": "Image", "colorSpace": "RGB",
            "width": str(in_image_wh[0]), "height": str(in_image_wh[1]),
            "hasSizeFlexibility": "0", "isOptional": "0"
        }
    else:
        in_schema = {
            "name": in_name, "type": "MultiArray", "dataType": "Float16",
            "shape": json.dumps(in_shape), "hasShapeFlexibility": "0", "isOptional": "0"
        }
    meta = [{
        "metadataOutputVersion": "3.0",
        "specificationVersion": 9,
        "modelType": {"name": "MLModelType_mlProgram"},
        "storagePrecision": "Float16",
        "computePrecision": "Float16",
        "isUpdatable": "0",
        "generatedClassName": name,
        "method": "predict",
        "inputSchema": [in_schema],
        "outputSchema": [{
            "name": out_name, "type": "MultiArray", "dataType": "Float16",
            "shape": json.dumps(out_shape), "hasShapeFlexibility": "0", "isOptional": "0"
        }],
        "modelParameters": [],
        "stateSchema": [],
    }]
    with open(os.path.join(out_dir, "metadata.json"), "w") as f:
        json.dump(meta, f, indent=2)

def det_weights(n: int, scale: float, seed: int) -> list[float]:
    return [(((i * seed + 7) % 13) - 6) * scale for i in range(n)]

def build_cnn(root: str):
    bw = BlobWriter()
    w1_off = bw.add_f16(det_weights(32 * 16 * 3 * 3, 0.03, 5))
    b1_off = bw.add_f16([0.05] * 32)
    g1_off = bw.add_f16([1.0 + 0.02 * (i % 5) for i in range(32)])
    bt1_off = bw.add_f16([-0.02] * 32)
    mn1_off = bw.add_f16([0.01] * 32)
    vr1_off = bw.add_f16([0.9 + 0.05 * (i % 4) for i in range(32)])

    dw_off = bw.add_f16(det_weights(32 * 1 * 3 * 3, 0.05, 11))
    dwb_off = bw.add_f16([0.02] * 32)
    w2_off = bw.add_f16(det_weights(64 * 32 * 1 * 1, 0.04, 17))
    b2_off = bw.add_f16([0.0] * 64)
    wfc_off = bw.add_f16(det_weights(16 * 64, 0.05, 23))
    bfc_off = bw.add_f16([0.01 * (i % 4) for i in range(16)])

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, 16, 32, 32]> x) {{
        string pt_same = const()[name = string("pt_same"), val = string("same")];
        string pt_valid = const()[name = string("pt_valid"), val = string("valid")];
        tensor<int32, [2]> st1 = const()[name = string("st1"), val = tensor<int32, [2]>([1, 1])];
        tensor<int32, [2]> st2 = const()[name = string("st2"), val = tensor<int32, [2]>([2, 2])];
        tensor<int32, [4]> pad0 = const()[name = string("pad0"), val = tensor<int32, [4]>([0, 0, 0, 0])];
        tensor<int32, [4]> pad1 = const()[name = string("pad1"), val = tensor<int32, [4]>([1, 1, 1, 1])];
        string pt_cust = const()[name = string("pt_cust"), val = string("custom")];
        tensor<int32, [2]> dil1 = const()[name = string("dil1"), val = tensor<int32, [2]>([1, 1])];
        int32 g1 = const()[name = string("g1"), val = int32(1)];
        int32 g32 = const()[name = string("g32"), val = int32(32)];
        fp16 eps = const()[name = string("eps"), val = fp16(0.0001)];
        tensor<fp16, [32, 16, 3, 3]> w1 = const()[name = string("w1"), val = tensor<fp16, [32, 16, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1_off})))];
        tensor<fp16, [32]> b1 = const()[name = string("b1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1_off})))];
        tensor<fp16, [32]> gm1 = const()[name = string("gm1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({g1_off})))];
        tensor<fp16, [32]> bt1 = const()[name = string("bt1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bt1_off})))];
        tensor<fp16, [32]> mn1 = const()[name = string("mn1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({mn1_off})))];
        tensor<fp16, [32]> vr1 = const()[name = string("vr1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({vr1_off})))];
        tensor<fp16, [32, 1, 3, 3]> dw = const()[name = string("dw"), val = tensor<fp16, [32, 1, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({dw_off})))];
        tensor<fp16, [32]> dwb = const()[name = string("dwb"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({dwb_off})))];
        tensor<fp16, [64, 32, 1, 1]> w2 = const()[name = string("w2"), val = tensor<fp16, [64, 32, 1, 1]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2_off})))];
        tensor<fp16, [64]> b2 = const()[name = string("b2"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2_off})))];
        tensor<fp16, [16, 64]> wfc = const()[name = string("wfc"), val = tensor<fp16, [16, 64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({wfc_off})))];
        tensor<fp16, [16]> bfc = const()[name = string("bfc"), val = tensor<fp16, [16]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bfc_off})))];
        tensor<int32, [2]> pool_ks = const()[name = string("pool_ks"), val = tensor<int32, [2]>([16, 16])];
        bool exc_pad = const()[name = string("exc_pad"), val = bool(false)];
        bool cmode = const()[name = string("cmode"), val = bool(false)];
        tensor<int32, [2]> fc_sh = const()[name = string("fc_sh"), val = tensor<int32, [2]>([1, 64])];
        tensor<fp16, [1, 32, 32, 32]> c1 = conv(bias = b1, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_same, strides = st1, weight = w1, x = x)[name = string("c1")];
        tensor<fp16, [1, 32, 32, 32]> bn1 = batch_norm(beta = bt1, epsilon = eps, gamma = gm1, mean = mn1, variance = vr1, x = c1)[name = string("bn1")];
        tensor<fp16, [1, 32, 32, 32]> r1 = relu(x = bn1)[name = string("r1")];
        tensor<fp16, [1, 32, 16, 16]> c2 = conv(bias = dwb, dilations = dil1, groups = g32, pad = pad1, pad_type = pt_cust, strides = st2, weight = dw, x = r1)[name = string("c2")];
        tensor<fp16, [1, 32, 16, 16]> r2 = relu(x = c2)[name = string("r2")];
        tensor<fp16, [1, 64, 16, 16]> c3 = conv(bias = b2, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_valid, strides = st1, weight = w2, x = r2)[name = string("c3")];
        tensor<fp16, [1, 64, 16, 16]> r3 = relu(x = c3)[name = string("r3")];
        tensor<fp16, [1, 64, 1, 1]> gp = avg_pool(ceil_mode = cmode, exclude_padding_from_average = exc_pad, kernel_sizes = pool_ks, pad = pad0, pad_type = pt_valid, strides = st1, x = r3)[name = string("gp")];
        tensor<fp16, [1, 64]> flat = reshape(shape = fc_sh, x = gp)[name = string("flat")];
        tensor<fp16, [1, 16]> y = linear(bias = bfc, weight = wfc, x = flat)[name = string("fc")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, "cnn_e2e.mlmodelc"), "CnnE2E", "x", [1, 16, 32, 32], "y", [1, 16], mil, bw)

def build_transformer(root: str):
    bw = BlobWriter()
    gm_off = bw.add_f16([1.0 + 0.01 * (i % 7) for i in range(64)])
    bt_off = bw.add_f16([0.0] * 64)
    w1_off = bw.add_f16(det_weights(128 * 64, 0.04, 7))
    b1_off = bw.add_f16([0.01] * 128)
    w2_off = bw.add_f16(det_weights(64 * 128, 0.03, 13))
    b2_off = bw.add_f16([-0.01] * 64)
    w3_off = bw.add_f16(det_weights(32 * 64, 0.04, 19))
    b3_off = bw.add_f16([0.0] * 32)

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, 32, 64]> x) {{
        tensor<int32, [1]> ax_ln = const()[name = string("ax_ln"), val = tensor<int32, [1]>([-1])];
        int32 ax_sm = const()[name = string("ax_sm"), val = int32(-1)];
        fp16 eps = const()[name = string("eps"), val = fp16(0.0001)];
        string gelu_m = const()[name = string("gelu_m"), val = string("TANH_APPROXIMATION")];
        tensor<fp16, [64]> gm = const()[name = string("gm"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({gm_off})))];
        tensor<fp16, [64]> bt = const()[name = string("bt"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bt_off})))];
        tensor<fp16, [128, 64]> w1 = const()[name = string("w1"), val = tensor<fp16, [128, 64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1_off})))];
        tensor<fp16, [128]> b1 = const()[name = string("b1"), val = tensor<fp16, [128]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1_off})))];
        tensor<fp16, [64, 128]> w2 = const()[name = string("w2"), val = tensor<fp16, [64, 128]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2_off})))];
        tensor<fp16, [64]> b2 = const()[name = string("b2"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2_off})))];
        tensor<fp16, [32, 64]> w3 = const()[name = string("w3"), val = tensor<fp16, [32, 64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w3_off})))];
        tensor<fp16, [32]> b3 = const()[name = string("b3"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b3_off})))];
        tensor<fp16, [1, 32, 64]> n1 = layer_norm(axes = ax_ln, beta = bt, epsilon = eps, gamma = gm, x = x)[name = string("n1")];
        tensor<fp16, [1, 32, 128]> h1 = linear(bias = b1, weight = w1, x = n1)[name = string("h1")];
        tensor<fp16, [1, 32, 128]> g1 = gelu(mode = gelu_m, x = h1)[name = string("g1")];
        tensor<fp16, [1, 32, 64]> h2 = linear(bias = b2, weight = w2, x = g1)[name = string("h2")];
        tensor<fp16, [1, 32, 64]> res = add(x = x, y = h2)[name = string("res")];
        tensor<fp16, [1, 32, 32]> logits = linear(bias = b3, weight = w3, x = res)[name = string("logits")];
        tensor<fp16, [1, 32, 32]> y = softmax(axis = ax_sm, x = logits)[name = string("y")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, "transformer_e2e.mlmodelc"), "TransformerE2E", "x", [1, 32, 64], "y", [1, 32, 32], mil, bw)

def build_resnet50_block(root: str):
    bw = BlobWriter()
    w1 = bw.add_f16(det_weights(64 * 64 * 1 * 1, 0.015, 3))
    b1 = bw.add_f16([0.01] * 64)
    w2 = bw.add_f16(det_weights(64 * 64 * 3 * 3, 0.008, 5))
    b2 = bw.add_f16([-0.01] * 64)
    w3 = bw.add_f16(det_weights(64 * 64 * 1 * 1, 0.015, 7))
    b3 = bw.add_f16([0.02] * 64)
    gm = bw.add_f16([1.0 + 0.01 * (i % 5) for i in range(64)])
    bt = bw.add_f16([0.0] * 64)
    mn = bw.add_f16([0.0] * 64)
    vr = bw.add_f16([1.0] * 64)
    wfc = bw.add_f16(det_weights(64 * 64, 0.02, 11))
    bfc = bw.add_f16([0.0] * 64)

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, 64, 56, 56]> x) {{
        string pt_same = const()[name = string("pt_same"), val = string("same")];
        string pt_valid = const()[name = string("pt_valid"), val = string("valid")];
        tensor<int32, [2]> st1 = const()[name = string("st1"), val = tensor<int32, [2]>([1, 1])];
        tensor<int32, [4]> pad0 = const()[name = string("pad0"), val = tensor<int32, [4]>([0, 0, 0, 0])];
        tensor<int32, [2]> dil1 = const()[name = string("dil1"), val = tensor<int32, [2]>([1, 1])];
        int32 g1 = const()[name = string("g1"), val = int32(1)];
        fp16 eps = const()[name = string("eps"), val = fp16(0.0001)];
        bool exc_pad = const()[name = string("exc_pad"), val = bool(false)];
        bool cmode = const()[name = string("cmode"), val = bool(false)];
        tensor<int32, [2]> pool_ks = const()[name = string("pool_ks"), val = tensor<int32, [2]>([56, 56])];
        tensor<int32, [2]> fc_sh = const()[name = string("fc_sh"), val = tensor<int32, [2]>([1, 64])];
        tensor<fp16, [64, 64, 1, 1]> w1 = const()[name = string("w1"), val = tensor<fp16, [64, 64, 1, 1]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1})))];
        tensor<fp16, [64]> b1 = const()[name = string("b1"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1})))];
        tensor<fp16, [64, 64, 3, 3]> w2 = const()[name = string("w2"), val = tensor<fp16, [64, 64, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2})))];
        tensor<fp16, [64]> b2 = const()[name = string("b2"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2})))];
        tensor<fp16, [64, 64, 1, 1]> w3 = const()[name = string("w3"), val = tensor<fp16, [64, 64, 1, 1]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w3})))];
        tensor<fp16, [64]> b3 = const()[name = string("b3"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b3})))];
        tensor<fp16, [64]> gm = const()[name = string("gm"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({gm})))];
        tensor<fp16, [64]> bt = const()[name = string("bt"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bt})))];
        tensor<fp16, [64]> mn = const()[name = string("mn"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({mn})))];
        tensor<fp16, [64]> vr = const()[name = string("vr"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({vr})))];
        tensor<fp16, [64, 64]> wfc = const()[name = string("wfc"), val = tensor<fp16, [64, 64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({wfc})))];
        tensor<fp16, [64]> bfc = const()[name = string("bfc"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bfc})))];

        tensor<fp16, [1, 64, 56, 56]> c1 = conv(bias = b1, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_valid, strides = st1, weight = w1, x = x)[name = string("c1")];
        tensor<fp16, [1, 64, 56, 56]> r1 = relu(x = c1)[name = string("r1")];
        tensor<fp16, [1, 64, 56, 56]> c2 = conv(bias = b2, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_same, strides = st1, weight = w2, x = r1)[name = string("c2")];
        tensor<fp16, [1, 64, 56, 56]> bn2 = batch_norm(beta = bt, epsilon = eps, gamma = gm, mean = mn, variance = vr, x = c2)[name = string("bn2")];
        tensor<fp16, [1, 64, 56, 56]> r2 = relu(x = bn2)[name = string("r2")];
        tensor<fp16, [1, 64, 56, 56]> c3 = conv(bias = b3, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_valid, strides = st1, weight = w3, x = r2)[name = string("c3")];
        tensor<fp16, [1, 64, 56, 56]> res = add(x = x, y = c3)[name = string("res")];
        tensor<fp16, [1, 64, 56, 56]> r3 = relu(x = res)[name = string("r3")];
        tensor<fp16, [1, 64, 1, 1]> gp = avg_pool(ceil_mode = cmode, exclude_padding_from_average = exc_pad, kernel_sizes = pool_ks, pad = pad0, pad_type = pt_valid, strides = st1, x = r3)[name = string("gp")];
        tensor<fp16, [1, 64]> flat = reshape(shape = fc_sh, x = gp)[name = string("flat")];
        tensor<fp16, [1, 64]> y = linear(bias = bfc, weight = wfc, x = flat)[name = string("fc")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, "bench_resnet50_block.mlmodelc"), "BenchResNet50", "x", [1, 64, 56, 56], "y", [1, 64], mil, bw)

def build_mobilenetv3_block(root: str):
    bw = BlobWriter()
    w1 = bw.add_f16(det_weights(96 * 32 * 1 * 1, 0.02, 3))
    b1 = bw.add_f16([0.01] * 96)
    dw = bw.add_f16(det_weights(96 * 1 * 3 * 3, 0.02, 7))
    dwb = bw.add_f16([0.01] * 96)
    w2 = bw.add_f16(det_weights(32 * 96 * 1 * 1, 0.015, 11))
    b2 = bw.add_f16([0.0] * 32)
    wfc = bw.add_f16(det_weights(32 * 32, 0.02, 13))
    bfc = bw.add_f16([0.0] * 32)

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, 32, 56, 56]> x) {{
        string pt_valid = const()[name = string("pt_valid"), val = string("valid")];
        string pt_cust = const()[name = string("pt_cust"), val = string("custom")];
        tensor<int32, [2]> st1 = const()[name = string("st1"), val = tensor<int32, [2]>([1, 1])];
        tensor<int32, [4]> pad0 = const()[name = string("pad0"), val = tensor<int32, [4]>([0, 0, 0, 0])];
        tensor<int32, [4]> pad1 = const()[name = string("pad1"), val = tensor<int32, [4]>([1, 1, 1, 1])];
        tensor<int32, [2]> dil1 = const()[name = string("dil1"), val = tensor<int32, [2]>([1, 1])];
        int32 g1 = const()[name = string("g1"), val = int32(1)];
        int32 g96 = const()[name = string("g96"), val = int32(96)];
        bool exc_pad = const()[name = string("exc_pad"), val = bool(false)];
        bool cmode = const()[name = string("cmode"), val = bool(false)];
        tensor<int32, [2]> pool_ks = const()[name = string("pool_ks"), val = tensor<int32, [2]>([56, 56])];
        tensor<int32, [2]> fc_sh = const()[name = string("fc_sh"), val = tensor<int32, [2]>([1, 32])];
        tensor<fp16, [96, 32, 1, 1]> w1 = const()[name = string("w1"), val = tensor<fp16, [96, 32, 1, 1]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1})))];
        tensor<fp16, [96]> b1 = const()[name = string("b1"), val = tensor<fp16, [96]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1})))];
        tensor<fp16, [96, 1, 3, 3]> dw = const()[name = string("dw"), val = tensor<fp16, [96, 1, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({dw})))];
        tensor<fp16, [96]> dwb = const()[name = string("dwb"), val = tensor<fp16, [96]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({dwb})))];
        tensor<fp16, [32, 96, 1, 1]> w2 = const()[name = string("w2"), val = tensor<fp16, [32, 96, 1, 1]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2})))];
        tensor<fp16, [32]> b2 = const()[name = string("b2"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2})))];
        tensor<fp16, [32, 32]> wfc = const()[name = string("wfc"), val = tensor<fp16, [32, 32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({wfc})))];
        tensor<fp16, [32]> bfc = const()[name = string("bfc"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bfc})))];

        tensor<fp16, [1, 96, 56, 56]> c1 = conv(bias = b1, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_valid, strides = st1, weight = w1, x = x)[name = string("c1")];
        tensor<fp16, [1, 96, 56, 56]> a1 = silu(x = c1)[name = string("a1")];
        tensor<fp16, [1, 96, 56, 56]> c2 = conv(bias = dwb, dilations = dil1, groups = g96, pad = pad1, pad_type = pt_cust, strides = st1, weight = dw, x = a1)[name = string("c2")];
        tensor<fp16, [1, 96, 56, 56]> a2 = silu(x = c2)[name = string("a2")];
        tensor<fp16, [1, 32, 56, 56]> c3 = conv(bias = b2, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_valid, strides = st1, weight = w2, x = a2)[name = string("c3")];
        tensor<fp16, [1, 32, 56, 56]> res = add(x = x, y = c3)[name = string("res")];
        tensor<fp16, [1, 32, 1, 1]> gp = avg_pool(ceil_mode = cmode, exclude_padding_from_average = exc_pad, kernel_sizes = pool_ks, pad = pad0, pad_type = pt_valid, strides = st1, x = res)[name = string("gp")];
        tensor<fp16, [1, 32]> flat = reshape(shape = fc_sh, x = gp)[name = string("flat")];
        tensor<fp16, [1, 32]> y = linear(bias = bfc, weight = wfc, x = flat)[name = string("fc")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, "bench_mobilenetv3_block.mlmodelc"), "BenchMobileNetV3", "x", [1, 32, 56, 56], "y", [1, 32], mil, bw)

def prng_weights(n: int, scale: float, seed: int) -> list[float]:
    return [((((i * 2654435761 + seed * 1013904223) >> 16) % 19) - 9) * scale for i in range(n)]

def build_transformer_bench(root: str, dir_name: str, cls_name: str, seq_len: int, d_model: int, d_ff: int):
    bw = BlobWriter()
    s_attn = 0.003 if d_model >= 512 else 0.005
    s_ff1 = 0.002 if d_model >= 512 else 0.004
    s_ff2 = 0.0012 if d_ff >= 2048 else 0.0025
    gm1 = bw.add_f16([1.0] * d_model)
    bt1 = bw.add_f16([0.0] * d_model)
    wp = bw.add_f16(prng_weights(d_model * d_model, s_attn, 5))
    bp = bw.add_f16([0.0] * d_model)
    gm2 = bw.add_f16([1.0] * d_model)
    bt2 = bw.add_f16([0.0] * d_model)
    w1 = bw.add_f16(prng_weights(d_ff * d_model, s_ff1, 7))
    b1 = bw.add_f16([0.01] * d_ff)
    w2 = bw.add_f16(prng_weights(d_model * d_ff, s_ff2, 13))
    b2 = bw.add_f16([-0.01] * d_model)

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, {seq_len}, {d_model}]> x) {{
        tensor<int32, [1]> ax_ln = const()[name = string("ax_ln"), val = tensor<int32, [1]>([-1])];
        fp16 eps = const()[name = string("eps"), val = fp16(0.0001)];
        string gelu_m = const()[name = string("gelu_m"), val = string("TANH_APPROXIMATION")];
        tensor<fp16, [{d_model}]> gm1 = const()[name = string("gm1"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({gm1})))];
        tensor<fp16, [{d_model}]> bt1 = const()[name = string("bt1"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bt1})))];
        tensor<fp16, [{d_model}, {d_model}]> wp = const()[name = string("wp"), val = tensor<fp16, [{d_model}, {d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({wp})))];
        tensor<fp16, [{d_model}]> bp = const()[name = string("bp"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bp})))];
        tensor<fp16, [{d_model}]> gm2 = const()[name = string("gm2"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({gm2})))];
        tensor<fp16, [{d_model}]> bt2 = const()[name = string("bt2"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bt2})))];
        tensor<fp16, [{d_ff}, {d_model}]> w1 = const()[name = string("w1"), val = tensor<fp16, [{d_ff}, {d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1})))];
        tensor<fp16, [{d_ff}]> b1 = const()[name = string("b1"), val = tensor<fp16, [{d_ff}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1})))];
        tensor<fp16, [{d_model}, {d_ff}]> w2 = const()[name = string("w2"), val = tensor<fp16, [{d_model}, {d_ff}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2})))];
        tensor<fp16, [{d_model}]> b2 = const()[name = string("b2"), val = tensor<fp16, [{d_model}]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2})))];

        tensor<fp16, [1, {seq_len}, {d_model}]> n1 = layer_norm(axes = ax_ln, beta = bt1, epsilon = eps, gamma = gm1, x = x)[name = string("n1")];
        tensor<fp16, [1, {seq_len}, {d_model}]> p1 = linear(bias = bp, weight = wp, x = n1)[name = string("p1")];
        tensor<fp16, [1, {seq_len}, {d_model}]> r1 = add(x = x, y = p1)[name = string("r1")];
        tensor<fp16, [1, {seq_len}, {d_model}]> n2 = layer_norm(axes = ax_ln, beta = bt2, epsilon = eps, gamma = gm2, x = r1)[name = string("n2")];
        tensor<fp16, [1, {seq_len}, {d_ff}]> h1 = linear(bias = b1, weight = w1, x = n2)[name = string("h1")];
        tensor<fp16, [1, {seq_len}, {d_ff}]> g1 = gelu(mode = gelu_m, x = h1)[name = string("g1")];
        tensor<fp16, [1, {seq_len}, {d_model}]> h2 = linear(bias = b2, weight = w2, x = g1)[name = string("h2")];
        tensor<fp16, [1, {seq_len}, {d_model}]> y = add(x = r1, y = h2)[name = string("y")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, dir_name), cls_name, "x", [1, seq_len, d_model], "y", [1, seq_len, d_model], mil, bw)

def build_image_cnn(root: str):
    bw = BlobWriter()
    w1_off = bw.add_f16(det_weights(32 * 3 * 3 * 3, 0.04, 5))
    b1_off = bw.add_f16([0.02] * 32)
    w2_off = bw.add_f16(det_weights(64 * 32 * 3 * 3, 0.03, 11))
    b2_off = bw.add_f16([0.01] * 64)
    wfc_off = bw.add_f16(det_weights(8 * 64, 0.05, 19))
    bfc_off = bw.add_f16([0.01 * (i % 4) for i in range(8)])

    mil = f"""program(1.3)
[buildInfo = dict<string, string>({{{{"coremlc-component-MIL", "3600.16.1"}}}})]
{{
    func main<ios18>(tensor<fp16, [1, 3, 224, 224]> image) {{
        string pt_same = const()[name = string("pt_same"), val = string("same")];
        string pt_valid = const()[name = string("pt_valid"), val = string("valid")];
        tensor<int32, [2]> st1 = const()[name = string("st1"), val = tensor<int32, [2]>([1, 1])];
        tensor<int32, [2]> st2 = const()[name = string("st2"), val = tensor<int32, [2]>([2, 2])];
        tensor<int32, [4]> pad0 = const()[name = string("pad0"), val = tensor<int32, [4]>([0, 0, 0, 0])];
        tensor<int32, [2]> dil1 = const()[name = string("dil1"), val = tensor<int32, [2]>([1, 1])];
        int32 g1 = const()[name = string("g1"), val = int32(1)];
        tensor<int32, [2]> pool_ks = const()[name = string("pool_ks"), val = tensor<int32, [2]>([56, 56])];
        bool exc_pad = const()[name = string("exc_pad"), val = bool(false)];
        bool cmode = const()[name = string("cmode"), val = bool(false)];
        tensor<int32, [2]> fc_sh = const()[name = string("fc_sh"), val = tensor<int32, [2]>([1, 64])];
        tensor<fp16, [32, 3, 3, 3]> w1 = const()[name = string("w1"), val = tensor<fp16, [32, 3, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w1_off})))];
        tensor<fp16, [32]> b1 = const()[name = string("b1"), val = tensor<fp16, [32]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b1_off})))];
        tensor<fp16, [64, 32, 3, 3]> w2 = const()[name = string("w2"), val = tensor<fp16, [64, 32, 3, 3]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({w2_off})))];
        tensor<fp16, [64]> b2 = const()[name = string("b2"), val = tensor<fp16, [64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({b2_off})))];
        tensor<fp16, [8, 64]> wfc = const()[name = string("wfc"), val = tensor<fp16, [8, 64]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({wfc_off})))];
        tensor<fp16, [8]> bfc = const()[name = string("bfc"), val = tensor<fp16, [8]>(BLOBFILE(path = string("@model_path/weights/weight.bin"), offset = uint64({bfc_off})))];
        tensor<fp16, [1, 32, 112, 112]> c1 = conv(bias = b1, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_same, strides = st2, weight = w1, x = image)[name = string("c1")];
        tensor<fp16, [1, 32, 112, 112]> r1 = relu(x = c1)[name = string("r1")];
        tensor<fp16, [1, 64, 56, 56]> c2 = conv(bias = b2, dilations = dil1, groups = g1, pad = pad0, pad_type = pt_same, strides = st2, weight = w2, x = r1)[name = string("c2")];
        tensor<fp16, [1, 64, 56, 56]> r2 = relu(x = c2)[name = string("r2")];
        tensor<fp16, [1, 64, 1, 1]> gp = avg_pool(ceil_mode = cmode, exclude_padding_from_average = exc_pad, kernel_sizes = pool_ks, pad = pad0, pad_type = pt_valid, strides = st1, x = r2)[name = string("gp")];
        tensor<fp16, [1, 64]> flat = reshape(shape = fc_sh, x = gp)[name = string("flat")];
        tensor<fp16, [1, 8]> y = linear(bias = bfc, weight = wfc, x = flat)[name = string("fc")];
    }} -> (y);
}}
"""
    write_mlmodelc(os.path.join(root, "img_cnn_e2e.mlmodelc"), "ImgCnnE2E", "image", [1, 3, 224, 224], "y", [1, 8], mil, bw, in_image_wh=(224, 224))

if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "/tmp/x1e_coreml_models"
    os.makedirs(out, exist_ok=True)
    build_cnn(out)
    build_transformer(out)
    build_resnet50_block(out)
    build_mobilenetv3_block(out)
    build_transformer_bench(out, "bench_vit_b16_block.mlmodelc", "BenchViTB16", 196, 768, 3072)
    build_transformer_bench(out, "bench_bert_base_layer.mlmodelc", "BenchBertBase", 128, 768, 3072)
    build_transformer_bench(out, "bench_whisper_tiny_enc.mlmodelc", "BenchWhisperTiny", 256, 384, 1536)
    build_image_cnn(out)
    print("Generated models in", out)
