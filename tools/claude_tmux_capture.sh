#!/bin/bash
# Launch claude in tmux at given size and capture the pane.
# usage: capture.sh <session> <cols> <rows> <cmd...>
export TERMINFO=/home/z/.local/share/terminfo
export TERM=xterm-256color
TMUX=/home/z/.local/bin/tmux
SESS=$1; shift
COLS=$1; shift
ROWS=$1; shift
$TMUX kill-session -t "$SESS" 2>/dev/null
$TMUX new-session -d -s "$SESS" -x "$COLS" -y "$ROWS"
$TMUX send-keys -t "$SESS" "$*" Enter
sleep 6
$TMUX capture-pane -t "$SESS" -p
