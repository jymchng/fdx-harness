# The settings of the screen

The real program in tmux at 100 and 60 columns, with a home and a project made
for it and a stand-in for the model. `.txt` is the screen, `.ansi` the same with
colours. The project is shown as `/tmp/demo`. The settings are
`askUserQuestionTimeout` 60s, `timeFormat` 12-hour, `maxProseWidth` 50 and
`showClearContextOnPlanAccept`.

| File | Shows |
| --- | --- |
| `config` | the new rows in `/config` |
| `question` | a question that nobody answers: the last 20 seconds are counted down |
| `question-over` | the time is over, the agent goes on without an answer |
| `plan` | a plan with "Yes, clear context and accept edits" as its first choice |
| `plan-cleared` | after that choice: a new conversation that has only the plan |

The plan is called "revision 2 of 2" because the question before it is counted
as a revision, too: a fault that is older than these settings and still open.
