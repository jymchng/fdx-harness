# Markdown rendering study

Real Claude Code 2.1.336 (`claude-ag-01-markdown.txt`) and fdx
(`fdx-ag-01-markdown.txt`) in tmux at 120x40, same markdown showcase prompt
(headings, nested bullets, ordered list, table, python fence, inline code,
link, blockquote, horizontal rule, long wrapping paragraph).

Claude Code renders nested bullets two columns deeper per level. fdx was
using three columns per level, so a second-level bullet sat one column too
far right and the nesting looked disconnected from its parent list.

Fixed: list nesting now uses the reference's 2-column step. New visual
golden `44-markdown-nested-list` pins top/nested/deeper rows.
