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

## Provider image capability

`config_supports_images` decides whether an image attachment is sent as real
image content: the mock provider does not, while Anthropic and OpenAI-compatible
HTTP dialects do (auto-dialect HTTP providers are assumed capable). When
capable, the app reads the file, base64-encodes it and sends an attachment with
`kind: image`; the session turns it into an internal
`\x01FDXIMG:<media>:<base64>\x01` marker that never enters the visible
conversation or storage. `provider_http` converts the marker into Anthropic
`image` blocks or OpenAI `image_url` parts. Unsupported providers keep the
text-reference notice.
