# ADR 0004: Opt-in DirectML edition

Status: Accepted

GPU processing ships as a separate DirectML edition, next to the CPU edition. Both editions use ONNX Runtime 1.24.4
and YOLOX-Tiny, and new filters start on CPU processing in both. The DirectML edition adds GPU (experimental) to the
Processing choice; the CPU edition shows it as unavailable.

GPU processing must never be required for correct behavior. Session creation and inference stay on the detection
worker, never on the OBS render thread. If DirectML cannot start, or inference keeps failing after one rebuild, the
filter falls back to CPU processing and says why. GPU selection follows the OBS render adapter, preferring a discrete
GPU when OBS renders on an integrated one.

Keeping DirectML in its own edition keeps the default package small and limits the DirectML runtime and its licence to
users who choose it. The licence carries an additional permission for combining the plugin with ONNX Runtime and
DirectML. Installers switch between editions and remove the other edition's files only when setup created them and
they are unchanged.
