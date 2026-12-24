# Settings that restrict (card 388)

The real binary in tmux at 100 and 60 columns, with a local stand-in model and
a temporary home. The user's settings had `sandbox.enabled`, `availableModels`,
`disableAutoMode` and `defaultMode: "auto"`.

| Capture | Shows |
| --- | --- |
| `0-start` | the hub says that two restricting settings have no effect |
| `1-named` | a session names them with the file; it is in manual mode, not auto |
| `2-doctor` | `/doctor` names them too |
| `3-no-auto` | `/permissions mode auto` is refused |
| `4-sandbox` | with `sandbox.failIfUnavailable` fdx does not start |
