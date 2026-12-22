# Model artifacts

The supplied project archive contains three PyTorch checkpoints and two training plots. The checkpoints are retained because the inference scripts load them directly.

| File | Use in supplied code | Metadata stored in checkpoint |
|---|---|---|
| `best_go_cnn.pth` | Offline `inference.py` | Validation accuracy: 95.56%; selected at epoch 14 |
| `final_go_cnn.pth` | Final 15-epoch training snapshot | Epoch: 15 |
| `adapted_go_cnn.pth` | Live `detect_go.py` | Personal accuracy: 92.50%; public accuracy: 93.66%; epoch 3 |
| `accuracy_curve.png` | Training-curve artifact | Supplied plot |
| `loss_curve.png` | Training-curve artifact | Supplied plot |

The percentages above are values embedded in the supplied checkpoint metadata. They have not been independently reproduced during repository packaging. The original dataset, split manifests, and a machine-readable run log were not included, so the evaluation protocol and results cannot be independently audited from this bundle alone. Do not present these checkpoint metadata values as guaranteed real-world microphone accuracy.
