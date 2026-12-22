# Image attachment study

A real Claude Code image-paste study was not feasible in this headless tmux
session: image paste requires a terminal clipboard integration (or a GUI
drag/drop), and tmux only carries text buffers. The reference behaviour used
for this change is the documented Claude Code attachment model: an image chip
in the prompt, an expandable attachment block, and a provider capability
notice when the model cannot accept images.

fdx captures (tmux, 120x40):

- `fdx-au-01-image-chip.txt` - pasting an image path produces
  `[Image #1 shot.png]` and the notice
  `Image input is not supported by the current provider; it will be sent as a text reference.`
- `fdx-au-02-image-sent.txt` - the same chip and notice after submitting; the
  prompt carries the image path/size as a text reference instead of binary.

Implementation:

- `ux_image_path` recognises pasted/dropped png/jpg/jpeg/gif/webp/bmp paths,
  including quoted paths.
- Image attachments get a distinct chip, a metadata box (path, size, provider
  limitation) and never expand binary content into the prompt.
- On submit the provider receives a short `[Image #id: path (N bytes) - not
  sent as an image...]` reference; the TUI keeps the notice visible.
