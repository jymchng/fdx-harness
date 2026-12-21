#!/bin/sh
# Launch a Claude Code "lab" instance for TUI observation in tmux.
# Usage: tools/launch_cc_lab.sh <tmux-session> [cols] [rows]
# The local mock Anthropic API must already be running (port 8977), e.g.
#   python3 tools/mock_anthropic_server.py
set -e
S="${1:-cc-lab}"
C="${2:-100}"
R="${3:-32}"
PATH=/data/home/fdx/bin:$PATH
export PATH
tmux kill-session -t "$S" 2>/dev/null || true
tmux new-session -d -s "$S" -x "$C" -y "$R"
tmux set-option -t "$S" history-limit 50000
tmux send-keys -t "$S" \
  "cd /data/home/fdx && ANTHROPIC_API_KEY=sk-ant-api03-testtesttest ANTHROPIC_BASE_URL=http://127.0.0.1:8977 claude --bare" Enter
echo "launched $S at ${C}x${R}"
