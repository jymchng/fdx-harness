# Card 385: the sandbox for commands

The real program in tmux at 100 and 60 columns, with a stand-in model and
bubblewrap 0.12.0. This machine does not let bubblewrap mount `/proc`, so the
settings have `enableWeakerNestedSandbox`; CI runs `tests/test_sandbox.c`
without it. The key file is not a real key.

1. `/sandbox`: the choice.
2. After "Sandbox, regular permissions": what is in force and where it is saved.
3. A command that tries to read `~/.ssh/id_ed25519` and to write into the home
   folder, both refused by the system, and writes a file of the project.
4. The question when the agent asks to leave the sandbox.
5. `/status`.
6. `sandbox.enabled` without bubblewrap: said at the start.
