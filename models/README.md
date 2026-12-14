# MediaPipe ONNX Models Directory

Place the two OpenCV Zoo (Apache-2.0) MediaPipe ONNX models here to enable 21-point DirectML GPU hand tracking:

- `palm_detection_mediapipe_2023feb.onnx`
- `handpose_estimation_mediapipe_2023feb.onnx`

You can download both automatically from PowerShell at the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\Download-Models.ps1
```

If these `.onnx` files are not present, **Theremin Studio** automatically runs using its built-in zero-dependency C++ computer-vision tracker (and Mouse Practice mode).
