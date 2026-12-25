# Card 385, second part: the network of the sandbox

The real program in tmux at 100 and 60 columns, with a stand-in model, a web
server on this machine and bubblewrap 0.12.0. No network was used. This machine
does not let bubblewrap mount `/proc`, so the settings have
`enableWeakerNestedSandbox`; CI runs `tests/test_sandbox.c` without it.

1. A command wants to reach a host that no setting allows.
2. After "No": the command fails, and the agent is told why.
3. A host in `deniedDomains`: refused without a question.
4. After "Yes, for this session".
5. `/status`.
