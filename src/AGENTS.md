# Source guidance

- Preserve C++17 and follow the repository `.clang-format`.
- Keep OBS callbacks thin and portable logic in `obs-auto-framing-core`.
- Keep scheduling bounded; never create ONNX Runtime sessions or run inference in render callbacks.
- Keep the DirectML fallback to CPU processing, and keep CPU the default Processing choice.
- Bounds-check tensor and frame access and reject non-finite detections, settings and geometry.
- Add focused tests for state transitions, scheduling, tracking, and geometry.
- Update `docs/architecture.md` when shared-state ownership, locking, or pipeline generations change, and
  `docs/obs_websocket_api.md` when the runtime status response changes.
