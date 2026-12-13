# ADR 0003: Public YOLOX model boundary

Status: Accepted

The public detector path accepts YOLOX-Nano, YOLOX-Tiny, YOLOX-S, and compatible custom ONNX models. YOLOX-Tiny with
ONNX Runtime CPU is the default and bundled baseline. Package validation admits only explicitly selected public
payloads.

Public builds expose only the YOLOX detection models and keep optional composition paths off. When a saved scene
names a setting that public builds do not offer, the filter replaces it with the public default and logs the change.
GPU processing is an opt-in edition; see [ADR 0004](0004-opt-in-directml-edition.md).
