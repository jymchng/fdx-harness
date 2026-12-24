# Card #336: what install.sh says

`install.sh` in tmux at 100 and 60 columns. A fake `curl` serves a local folder
and a fake `uname` names the platform, so nothing came from the network.
The files are the same stand-ins as in `tests/install_check.sh` (`make install-check`).

- `install-100.txt`, `install-60.txt`: checksum right, checksum wrong, no
  SHA256SUMS, the latest release without a file for this Mac, unknown processor.
- `.ansi`: the same with colours.

In the 100-column files the temporary home was replaced by `/home/me/.local`
afterwards; nothing else was changed.
