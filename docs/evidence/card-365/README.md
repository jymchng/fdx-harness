# Real usage and cost (card 365)

The real binary in tmux at 100 and 60 columns, with a local stand-in model that
reports 100 input and 20 output tokens for each answer. `no-price`: the model has
no known price. `price`: `modelPricing` in the user's settings has one.

| Capture | Shows |
| --- | --- |
| `1-cost-*` | `/cost`: tokens and cost of the session by model |
| `2-json-*` | `fdx -p --output-format json`; before, both token counts were 0 |

Tests: `tests/test_print_mode.py` (`usage`, `init`; both fail before),
`tests/test_prompt_cache.c`, `tests/test_config.c`.
